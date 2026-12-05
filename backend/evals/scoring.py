"""Scores a model's output for one eval example against its expected answer.

Every scorer returns a dict with a boolean ``passed`` plus the counts the report aggregates.
They are pure functions so they can be unit-tested without a model.
"""

import re
import unicodedata
from typing import Any

from backend.services.project_settings import SETTING_OPTIONS


# ---------------------------------------------------------------- helpers


def _norm(text: Any) -> str:
    text = unicodedata.normalize("NFKC", str(text or "")).lower()
    return re.sub(r"\s+", " ", text).strip()


def _tokens(text: Any) -> list[str]:
    return re.findall(r"\w+", _norm(text))


def token_f1(predicted: Any, expected: Any) -> float:
    pred, gold = _tokens(predicted), _tokens(expected)
    if not pred or not gold:
        return 0.0
    remaining = list(gold)
    common = 0
    for token in pred:
        if token in remaining:
            remaining.remove(token)
            common += 1
    if not common:
        return 0.0
    precision, recall = common / len(pred), common / len(gold)
    return 2 * precision * recall / (precision + recall)


def _span(draft: str, quote: str) -> tuple[int, int] | None:
    start = draft.find(quote)
    return (start, start + len(quote)) if start >= 0 else None


def _overlaps(a: tuple[int, int], b: tuple[int, int]) -> bool:
    return a[0] < b[1] and b[0] < a[1]


# ---------------------------------------------------------------- proofreading


def score_proofreading(example: dict[str, Any], output: dict[str, Any]) -> dict[str, Any]:
    """Match found issues to expected ones by overlapping text spans in the draft.

    An expected issue counts as found when any reported issue overlaps its quote; the type is
    scored separately so a correctly located but mislabelled issue is still a hit.
    """
    draft = example["input"]["draft"]
    expected = example["expected"]
    gold = [
        (issue, span)
        for issue in expected.get("issues", [])
        if (span := _span(draft, issue["quote"])) is not None
    ]
    found = [
        (issue, (issue["start"], issue["end"]))
        for issue in output.get("issues", [])
        if isinstance(issue.get("start"), int) and isinstance(issue.get("end"), int)
    ]

    matched_gold: set[int] = set()
    matched_found: set[int] = set()
    type_correct = 0
    for g_index, (g_issue, g_span) in enumerate(gold):
        for f_index, (f_issue, f_span) in enumerate(found):
            if f_index in matched_found or not _overlaps(g_span, f_span):
                continue
            matched_gold.add(g_index)
            matched_found.add(f_index)
            type_correct += f_issue.get("type") == g_issue["type"]
            break

    by_type: dict[str, dict[str, int]] = {}
    for g_index, (g_issue, _) in enumerate(gold):
        counts = by_type.setdefault(g_issue["type"], {"expected": 0, "found": 0})
        counts["expected"] += 1
        counts["found"] += g_index in matched_gold

    expected_topic = (expected.get("topic") or {}).get("on_topic")
    topic = output.get("topic")
    topic_correct = None
    if expected_topic is not None and topic is not None:
        topic_correct = topic.get("on_topic") == expected_topic

    true_positives = len(matched_gold)
    false_positives = len(found) - len(matched_found)
    false_negatives = len(gold) - true_positives
    return {
        "passed": false_negatives == 0 and false_positives == 0 and topic_correct is not False,
        "true_positives": true_positives,
        "false_positives": false_positives,
        "false_negatives": false_negatives,
        "type_correct": type_correct,
        "by_type": by_type,
        "topic_correct": topic_correct,
        "topic_missing": expected_topic is not None and topic is None,
        "clean_draft": not gold,
    }


# ---------------------------------------------------------------- autofill


def score_autofill(example: dict[str, Any], output: dict[str, Any]) -> dict[str, Any]:
    """Each setting counts when it equals the expected value or one of the acceptable ones."""
    expected = example["expected"]
    acceptable = expected.get("acceptable") or {}
    fields: dict[str, bool] = {}
    for key in SETTING_OPTIONS:
        gold = expected.get(key)
        if gold is None:  # not scored (e.g. Spanish, which isn't a language option)
            continue
        allowed = {gold, *acceptable.get(key, [])}
        fields[key] = output.get(key) in allowed
    title = output.get("title")
    title_similarity = round(token_f1(title, expected.get("title")), 3) if title else 0.0
    correct = sum(fields.values())
    return {
        "passed": bool(fields) and all(fields.values()) and bool(title),
        "fields": fields,
        "fields_correct": correct,
        "fields_scored": len(fields),
        "title_present": bool(title),
        "title_similarity": title_similarity,
    }


# ---------------------------------------------------------------- tool loop


def _arguments_match(expected: dict[str, Any], actual: dict[str, Any]) -> bool:
    """Every expected argument must appear with the same value (case- and space-insensitive)."""
    if not isinstance(actual, dict):
        return False
    for key, value in expected.items():
        if key not in actual:
            return False
        if isinstance(value, str):
            if _norm(actual[key]).strip("./") != _norm(value).strip("./"):
                return False
        elif actual[key] != value:
            return False
    return True


def score_tool_loop(
    example: dict[str, Any],
    output: dict[str, Any],
) -> dict[str, Any]:
    """Required calls must be made (name + argument subset); a no-tool case must make none.

    ``output`` holds ``tool_calls`` ([{name, arguments, status}]) and the project's ``final_state``
    ({settings, memories}) read back from the database after the turn.
    """
    expected = example["expected"]
    calls = output.get("tool_calls") or []
    expected_calls = expected.get("tool_calls") or []

    used: set[int] = set()
    missing: list[str] = []
    for spec in expected_calls:
        index = next(
            (
                i for i, call in enumerate(calls)
                if i not in used and call.get("name") == spec["name"]
                and _arguments_match(spec.get("arguments") or {}, call.get("arguments") or {})
            ),
            None,
        )
        if index is None:
            if not spec.get("optional"):
                missing.append(spec["name"])
            continue
        used.add(index)
    expected_names = {spec["name"] for spec in expected_calls}
    # Extra calls of an expected tool (e.g. paging read_file) are fine; unrelated tools are not.
    unexpected = [call.get("name") for i, call in enumerate(calls) if i not in used and call.get("name") not in expected_names]

    state_errors: list[str] = []
    final_state = expected.get("final_state") or {}
    actual_state = output.get("final_state") or {}
    for key, value in (final_state.get("settings") or {}).items():
        actual = (actual_state.get("settings") or {}).get(key)
        if _norm(actual) != _norm(value):
            state_errors.append(f"settings.{key} is {actual!r}, expected {value!r}")
    if final_state.get("memories") is not None:
        initial_topics = {_norm(m["topic"]) for m in example["input"].get("memories", [])}
        new_expected = [m for m in final_state["memories"] if _norm(m["topic"]) not in initial_topics]
        expected_count = len(initial_topics) + len(new_expected)
        actual_count = len(actual_state.get("memories") or [])
        if actual_count != expected_count:
            state_errors.append(f"{actual_count} memories, expected {expected_count}")

    no_tool_ok = not calls if expected.get("no_tool") else True
    model_error = output.get("error")  # e.g. the model kept calling tools until the round limit
    return {
        "passed": not missing and not unexpected and no_tool_ok and not state_errors and not model_error,
        "model_error": model_error,
        "missing_calls": missing,
        "unexpected_calls": unexpected,
        "no_tool_expected": bool(expected.get("no_tool")),
        "no_tool_ok": no_tool_ok,
        "state_errors": state_errors,
        "calls_made": len(calls),
        "failed_calls": sum(call.get("status") == "failed" for call in calls),
    }


# ---------------------------------------------------------------- file QA


def score_file_qa(
    example: dict[str, Any],
    output: dict[str, Any],
    judgement: dict[str, Any] | None = None,
) -> dict[str, Any]:
    """With a judge, its verdict decides; without one, a token-overlap score is reported only."""
    expected = example["expected"]
    answer = output.get("answer") or ""
    numbers = set(re.findall(r"\d+(?:[.,]\d+)?", expected["answer"]))
    found_numbers = sum(number in answer for number in numbers)
    result = {
        "token_f1": round(token_f1(answer, expected["answer"]), 3),
        "numbers_found": found_numbers,
        "numbers_expected": len(numbers),
        "read_files": [c.get("arguments", {}).get("path") for c in output.get("tool_calls", []) if c.get("name") == "read_file"],
        "answerable": expected["answerable"],
    }
    if judgement is not None:
        result["verdict"] = judgement.get("verdict")
        result["judge_reason"] = judgement.get("reason")
        result["passed"] = judgement.get("verdict") == "correct"
    else:
        result["verdict"] = None
        result["passed"] = None  # unjudged: excluded from pass rates
    return result


SCORERS = {
    "proofreading": score_proofreading,
    "autofill": score_autofill,
    "tool_loop": score_tool_loop,
    "file_qa": score_file_qa,
}
