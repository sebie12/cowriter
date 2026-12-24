"""Cowriter eval datasets: generated examples plus the validations a person made of them.

Generated examples live in ``data/generated/<dataset>.jsonl`` (one JSON record per line). The
validator writes a person's verdict to ``data/validations/<dataset>.json`` keyed by example id:

    {"status": "validated" | "rejected", "expected": {...}, "notes": "...",
     "validated_at": "...", "generated_hash": "..."}

``load_dataset`` merges the two. A validated example's ``expected`` replaces the generated one,
rejected examples are dropped, unvalidated ones are kept, and validated examples come first.

    python -m backend.evals.datasets check     # check every record
    python -m backend.evals.datasets stats     # counts per dataset, language and status
"""

import hashlib
import json
import os
import re
import sys
import tempfile
from collections import Counter
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Callable, Iterable

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from backend.evals.prepare_projects import TEXT_DIR
from backend.services.memory_service import MAX_CONTENT_LENGTH, MAX_TOPIC_LENGTH
from backend.services.project_settings import MAX_TITLE_LENGTH, SETTING_OPTIONS


DATA_DIR = Path(__file__).resolve().parent / "data"
DATASETS = ("proofreading", "autofill", "file_qa", "tool_loop")
DESCRIPTIONS = {
    "proofreading": "Drafts with planted spelling, grammar, claim and style issues, plus clean and off-topic drafts.",
    "autofill": "A project's essay and/or brief, with the expected title and writing settings.",
    "file_qa": "Questions about a project's files, with the answer and verbatim evidence.",
    "tool_loop": "Chat turns with the tool calls (or no call) the model should make.",
}
LANGUAGES = {"en", "es", "pt"}
ISSUE_TYPES = ("spelling", "grammar", "claim", "style")
TOOLS = ("read_file", "list_files", "update_project_settings", "save_memory")
VALIDATED, REJECTED, UNVALIDATED = "validated", "rejected", "unvalidated"
REVIEW_STATUSES = (VALIDATED, REJECTED)

ProjectText = Callable[[str], str | None]


# ---------------------------------------------------------------- files


def generated_path(name: str, data_dir: Path = DATA_DIR) -> Path:
    return data_dir / "generated" / f"{name}.jsonl"


def validations_path(name: str, data_dir: Path = DATA_DIR) -> Path:
    return data_dir / "validations" / f"{name}.json"


def check_name(name: str) -> str:
    if name not in DATASETS:
        raise KeyError(f"Unknown dataset: {name}")
    return name


def load_generated(name: str, data_dir: Path = DATA_DIR) -> list[dict[str, Any]]:
    path = generated_path(check_name(name), data_dir)
    if not path.exists():
        return []
    records = []
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip():
            continue
        try:
            records.append(json.loads(line))
        except ValueError as error:
            raise ValueError(f"{path.name}:{number}: invalid JSON ({error})") from error
    return records


def load_validations(name: str, data_dir: Path = DATA_DIR) -> dict[str, dict[str, Any]]:
    path = validations_path(check_name(name), data_dir)
    if not path.exists():
        return {}
    return json.loads(path.read_text(encoding="utf-8"))


def save_validations(name: str, validations: dict[str, dict[str, Any]], data_dir: Path = DATA_DIR) -> None:
    """Write the overlay atomically so a crash never leaves half a file."""
    path = validations_path(check_name(name), data_dir)
    path.parent.mkdir(parents=True, exist_ok=True)
    payload = json.dumps(dict(sorted(validations.items())), indent=2, ensure_ascii=False) + "\n"
    handle, temporary = tempfile.mkstemp(dir=path.parent, prefix=f".{name}.", suffix=".tmp")
    try:
        with os.fdopen(handle, "w", encoding="utf-8") as file:
            file.write(payload)
        os.replace(temporary, path)
    except BaseException:
        Path(temporary).unlink(missing_ok=True)
        raise


def record_hash(record: dict[str, Any]) -> str:
    """Fingerprint of what the person reviewed: the generated input and expected answer."""
    canonical = json.dumps(
        {"input": record.get("input"), "expected": record.get("expected")},
        sort_keys=True,
        ensure_ascii=False,
    )
    return hashlib.sha256(canonical.encode("utf-8")).hexdigest()[:16]


# ---------------------------------------------------------------- merging


def merge(record: dict[str, Any], validation: dict[str, Any] | None) -> dict[str, Any]:
    """The example as evals should use it: a person's validated answer wins over the generated one."""
    merged = {**record, "validation_status": UNVALIDATED, "stale": False, "review_notes": ""}
    if not validation:
        return merged
    merged["validation_status"] = validation.get("status", UNVALIDATED)
    merged["review_notes"] = validation.get("notes", "")
    merged["stale"] = validation.get("generated_hash") not in (None, record_hash(record))
    if merged["validation_status"] == VALIDATED and validation.get("expected") is not None:
        merged["expected"] = validation["expected"]
    return merged


def load_dataset(
    name: str,
    statuses: Iterable[str] = (VALIDATED, UNVALIDATED),
    data_dir: Path = DATA_DIR,
) -> list[dict[str, Any]]:
    """Examples ready for eval, validated first; rejected ones are left out by default."""
    wanted = set(statuses)
    validations = load_validations(name, data_dir)
    examples = [
        merged
        for merged in (merge(record, validations.get(record["id"])) for record in load_generated(name, data_dir))
        if merged["validation_status"] in wanted
    ]
    # Stable sort: validated first, otherwise generated order.
    return sorted(examples, key=lambda example: example["validation_status"] != VALIDATED)


def set_validation(
    name: str,
    example_id: str,
    *,
    status: str,
    expected: dict[str, Any] | None,
    notes: str = "",
    data_dir: Path = DATA_DIR,
    project_text: ProjectText | None = None,
) -> dict[str, Any]:
    """Record a person's verdict on one example; raises ValueError if the answer is malformed."""
    records = {record["id"]: record for record in load_generated(name, data_dir)}
    record = records.get(example_id)
    if record is None:
        raise KeyError(f"Unknown example: {example_id}")
    if status not in REVIEW_STATUSES:
        raise ValueError(f"status must be one of {', '.join(REVIEW_STATUSES)}")
    if not isinstance(notes, str):
        raise ValueError("notes must be a string")
    if status == VALIDATED:
        if not isinstance(expected, dict):
            raise ValueError("expected must be an object")
        errors = check_expected(name, record["input"], expected, project_text or load_project_text)
        if errors:
            raise ValueError("; ".join(errors))
    validations = load_validations(name, data_dir)
    validations[example_id] = {
        "status": status,
        "expected": expected if status == VALIDATED else None,
        "notes": notes.strip(),
        "validated_at": datetime.now(timezone.utc).isoformat(timespec="seconds"),
        "generated_hash": record_hash(record),
    }
    save_validations(name, validations, data_dir)
    return merge(record, validations[example_id])


def clear_validation(name: str, example_id: str, data_dir: Path = DATA_DIR) -> dict[str, Any]:
    """Forget a verdict, putting the example back to its generated, unvalidated state."""
    records = {record["id"]: record for record in load_generated(name, data_dir)}
    if example_id not in records:
        raise KeyError(f"Unknown example: {example_id}")
    validations = load_validations(name, data_dir)
    if validations.pop(example_id, None) is not None:
        save_validations(name, validations, data_dir)
    return merge(records[example_id], None)


# ---------------------------------------------------------------- checks


def load_project_text(project: str) -> str | None:
    path = TEXT_DIR / f"{project}.txt"
    return path.read_text(encoding="utf-8") if path.exists() else None


def normalize(text: str) -> str:
    return re.sub(r"\s+", " ", text).strip().lower()


def _string(value: Any, field: str, errors: list[str], *, required: bool = True, max_length: int | None = None) -> None:
    if value is None and not required:
        return
    if not isinstance(value, str) or not value.strip():
        errors.append(f"{field} must be a non-empty string")
    elif max_length is not None and len(value) > max_length:
        errors.append(f"{field} is longer than {max_length} characters")


def _settings(values: Any, field: str, errors: list[str], *, allow_null: bool = False) -> None:
    if not isinstance(values, dict):
        errors.append(f"{field} must be an object")
        return
    for key, value in values.items():
        if key == "title":
            _string(value, f"{field}.title", errors, max_length=MAX_TITLE_LENGTH)
        elif key == "additional_instructions":
            if value is not None and not isinstance(value, str):
                errors.append(f"{field}.additional_instructions must be a string")
        elif key in SETTING_OPTIONS:
            if value is None and allow_null:
                continue
            if value not in SETTING_OPTIONS[key]:
                errors.append(f"{field}.{key} must be one of {', '.join(SETTING_OPTIONS[key])}")
        else:
            errors.append(f"{field}.{key} is not a setting")


def _check_proofreading(input_: dict, expected: dict, project_text: ProjectText) -> list[str]:
    errors: list[str] = []
    draft = input_.get("draft")
    topic = expected.get("topic")
    if not isinstance(topic, dict) or not isinstance(topic.get("on_topic"), bool):
        errors.append("expected.topic.on_topic must be true or false")
    issues = expected.get("issues")
    if not isinstance(issues, list):
        return errors + ["expected.issues must be a list"]
    for index, issue in enumerate(issues):
        field = f"expected.issues[{index}]"
        if not isinstance(issue, dict):
            errors.append(f"{field} must be an object")
            continue
        if issue.get("type") not in ISSUE_TYPES:
            errors.append(f"{field}.type must be one of {', '.join(ISSUE_TYPES)}")
        _string(issue.get("quote"), f"{field}.quote", errors)
        _string(issue.get("explanation"), f"{field}.explanation", errors)
        if issue.get("suggestion") is not None and not isinstance(issue.get("suggestion"), str):
            errors.append(f"{field}.suggestion must be a string or null")
        quote = issue.get("quote")
        if isinstance(quote, str) and isinstance(draft, str) and quote and quote not in draft:
            errors.append(f"{field}.quote does not appear verbatim in the draft")
    return errors


def _check_autofill(input_: dict, expected: dict, project_text: ProjectText) -> list[str]:
    errors: list[str] = []
    _string(expected.get("title"), "expected.title", errors, max_length=MAX_TITLE_LENGTH)
    for key in SETTING_OPTIONS:
        if key not in expected:
            errors.append(f"expected.{key} is missing")
    _settings({key: expected.get(key) for key in SETTING_OPTIONS if key in expected}, "expected", errors, allow_null=True)
    acceptable = expected.get("acceptable", {})
    if not isinstance(acceptable, dict):
        errors.append("expected.acceptable must be an object")
    else:
        for key, values in acceptable.items():
            if key not in SETTING_OPTIONS:
                errors.append(f"expected.acceptable.{key} is not a setting")
            elif not isinstance(values, list) or any(value not in SETTING_OPTIONS[key] for value in values):
                errors.append(f"expected.acceptable.{key} must list values from {', '.join(SETTING_OPTIONS[key])}")
    return errors


def _check_file_qa(input_: dict, expected: dict, project_text: ProjectText) -> list[str]:
    errors: list[str] = []
    answerable = expected.get("answerable")
    if not isinstance(answerable, bool):
        errors.append("expected.answerable must be true or false")
    _string(expected.get("answer"), "expected.answer", errors)
    evidence = expected.get("evidence")
    if not isinstance(evidence, list) or any(not isinstance(quote, str) or not quote.strip() for quote in evidence):
        return errors + ["expected.evidence must be a list of quotes"]
    if answerable is True and not evidence:
        errors.append("an answerable question needs at least one evidence quote")
    text = project_text(input_.get("project", ""))
    if text is not None:
        haystack = normalize(text)
        for index, quote in enumerate(evidence):
            if normalize(quote) not in haystack:
                errors.append(f"expected.evidence[{index}] does not appear in the project text")
    return errors


def _check_tool_loop(input_: dict, expected: dict, project_text: ProjectText) -> list[str]:
    errors: list[str] = []
    calls = expected.get("tool_calls")
    no_tool = expected.get("no_tool")
    if not isinstance(no_tool, bool):
        errors.append("expected.no_tool must be true or false")
    if not isinstance(calls, list):
        return errors + ["expected.tool_calls must be a list"]
    if no_tool is True and calls:
        errors.append("expected.tool_calls must be empty when no_tool is true")
    if no_tool is False and not calls:
        errors.append("expected.tool_calls needs at least one call when no_tool is false")
    for index, call in enumerate(calls):
        field = f"expected.tool_calls[{index}]"
        if not isinstance(call, dict) or call.get("name") not in TOOLS:
            errors.append(f"{field}.name must be one of {', '.join(TOOLS)}")
            continue
        arguments = call.get("arguments", {})
        if not isinstance(arguments, dict):
            errors.append(f"{field}.arguments must be an object")
        elif call["name"] == "update_project_settings":
            _settings(arguments, f"{field}.arguments", errors)
        elif call["name"] == "save_memory":
            for key in arguments:
                if key not in ("topic", "content"):
                    errors.append(f"{field}.arguments.{key} is not a save_memory argument")
            if "topic" in arguments:
                _string(arguments["topic"], f"{field}.arguments.topic", errors, max_length=MAX_TOPIC_LENGTH)
    final_state = expected.get("final_state", {})
    if not isinstance(final_state, dict):
        errors.append("expected.final_state must be an object")
    else:
        if "settings" in final_state:
            _settings(final_state["settings"], "expected.final_state.settings", errors)
        memories = final_state.get("memories")
        if memories is not None and (
            not isinstance(memories, list)
            or any(not isinstance(memory, dict) or "topic" not in memory for memory in memories)
        ):
            errors.append("expected.final_state.memories must be a list of {topic, content}")
    return errors


def _check_tool_loop_input(input_: dict) -> list[str]:
    errors: list[str] = []
    _string(input_.get("user_message"), "input.user_message", errors)
    if "settings" in input_:
        _settings(input_["settings"], "input.settings", errors)
    for index, memory in enumerate(input_.get("memories", [])):
        if not isinstance(memory, dict):
            errors.append(f"input.memories[{index}] must be an object")
            continue
        _string(memory.get("topic"), f"input.memories[{index}].topic", errors, max_length=MAX_TOPIC_LENGTH)
        _string(memory.get("content"), f"input.memories[{index}].content", errors, max_length=MAX_CONTENT_LENGTH)
    for index, message in enumerate(input_.get("history", [])):
        if not isinstance(message, dict) or message.get("role") not in ("user", "assistant", "tool"):
            errors.append(f"input.history[{index}] must have a user, assistant or tool role")
        elif message["role"] == "tool" and (
            message.get("name") not in TOOLS or not isinstance(message.get("arguments"), dict)
        ):
            # A seeded call without its arguments teaches the model to repeat a broken call.
            errors.append(f"input.history[{index}] tool entries need a tool name and their arguments")
    return errors


_EXPECTED_CHECKS = {
    "proofreading": _check_proofreading,
    "autofill": _check_autofill,
    "file_qa": _check_file_qa,
    "tool_loop": _check_tool_loop,
}


def check_expected(name: str, input_: dict, expected: dict, project_text: ProjectText = load_project_text) -> list[str]:
    if not isinstance(expected, dict):
        return ["expected must be an object"]
    return _EXPECTED_CHECKS[check_name(name)](input_ if isinstance(input_, dict) else {}, expected, project_text)


def check_record(name: str, record: Any, project_text: ProjectText = load_project_text) -> list[str]:
    if not isinstance(record, dict):
        return ["record must be an object"]
    errors: list[str] = []
    for key in ("id", "project", "notes"):
        _string(record.get(key), key, errors)
    if record.get("dataset") != name:
        errors.append(f"dataset must be {name!r}")
    if isinstance(record.get("id"), str) and not record["id"].startswith(f"{name}/"):
        errors.append(f"id must start with {name}/")
    if record.get("language") not in LANGUAGES:
        errors.append(f"language must be one of {', '.join(sorted(LANGUAGES))}")
    # Optional labels for slicing results, e.g. "table" for questions answered by a table.
    tags = record.get("tags")
    if tags is not None and (
        not isinstance(tags, list) or any(not isinstance(tag, str) or not tag.strip() for tag in tags)
    ):
        errors.append("tags must be a list of strings")
    input_ = record.get("input")
    if not isinstance(input_, dict):
        return errors + ["input must be an object"]
    project = record.get("project")
    if isinstance(project, str) and project_text(project) is None:
        errors.append(f"project {project} has no prepared text; run prepare_projects")
    if name == "proofreading":
        _string(input_.get("draft"), "input.draft", errors)
        _string(input_.get("essay_project"), "input.essay_project", errors)
    elif name == "autofill":
        if not isinstance(input_.get("use_essay"), bool):
            errors.append("input.use_essay must be true or false")
        _string(input_.get("brief"), "input.brief", errors, required=not input_.get("use_essay"))
    elif name == "file_qa":
        _string(input_.get("question"), "input.question", errors)
    elif name == "tool_loop":
        errors += _check_tool_loop_input(input_)
    return errors + check_expected(name, input_, record.get("expected"), project_text)


def check_all(data_dir: Path = DATA_DIR, project_text: ProjectText = load_project_text) -> list[str]:
    problems: list[str] = []
    for name in DATASETS:
        try:
            records = load_generated(name, data_dir)
        except ValueError as error:
            problems.append(str(error))
            continue
        seen: set[str] = set()
        for record in records:
            label = record.get("id", "?") if isinstance(record, dict) else "?"
            if label in seen:
                problems.append(f"{label}: duplicate id")
            seen.add(label)
            problems += [f"{label}: {error}" for error in check_record(name, record, project_text)]
        known = set(seen)
        for example_id in load_validations(name, data_dir):
            if example_id not in known:
                problems.append(f"{name}: validation for unknown example {example_id}")
    return problems


def main(argv: list[str]) -> int:
    command = argv[0] if argv else "check"
    if command == "check":
        problems = check_all()
        for problem in problems:
            print(problem)
        total = sum(len(load_generated(name)) for name in DATASETS)
        print(f"{total} examples, {len(problems)} problems")
        return 1 if problems else 0
    if command == "stats":
        for name in DATASETS:
            examples = load_dataset(name, statuses=(VALIDATED, UNVALIDATED, REJECTED))
            statuses = Counter(example["validation_status"] for example in examples)
            languages = Counter(example["language"] for example in examples)
            print(f"{name:>13}: {len(examples):>3}  {dict(languages)}  {dict(statuses)}")
        return 0
    print(f"Unknown command {command!r}; use check or stats", file=sys.stderr)
    return 2


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
