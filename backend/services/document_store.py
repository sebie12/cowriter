"""On-disk storage for documents the user uploads to a project.

Files are kept raw under `<root>/<project_id>/<uuid><ext>`, with the extracted Markdown text
beside them as `<uuid>.extracted.md`; the client's filename is only ever stored in the
database, never used as a path.
"""

import hashlib
import os
import shutil
import tempfile
import uuid
from dataclasses import dataclass
from pathlib import Path, PurePath

# Extension -> (content type, required leading bytes or None for plain text).
ALLOWED_TYPES = {
    ".pdf": ("application/pdf", b"%PDF-"),
    ".docx": (
        "application/vnd.openxmlformats-officedocument.wordprocessingml.document",
        b"PK\x03\x04",
    ),
    ".tex": ("application/x-tex", None),
    ".txt": ("text/plain", None),
    ".md": ("text/markdown", None),
}
MAX_FILENAME_LENGTH = 255
# Uploads can be .md themselves, so the extracted text gets a suffix of its own.
EXTRACTED_SUFFIX = ".extracted.md"
CHUNK_SIZE = 1024 * 1024


class DocumentError(ValueError):
    """An upload was rejected; the message is safe to show to the user."""


@dataclass(frozen=True)
class StoredFile:
    stored_name: str
    filename: str
    extension: str
    content_type: str
    size_bytes: int
    sha256: str


def display_filename(raw_name):
    """The client's filename reduced to a plain base name for display."""
    name = PurePath(str(raw_name or "").replace("\\", "/")).name
    name = "".join(character for character in name if character.isprintable()).strip()
    if len(name) > MAX_FILENAME_LENGTH:
        stem, suffix = os.path.splitext(name)
        name = stem[: MAX_FILENAME_LENGTH - len(suffix)] + suffix
    return name


class DocumentStore:
    def __init__(self, root):
        self.root = Path(root)

    def project_dir(self, project_id):
        return self.root / str(int(project_id))

    def path_for(self, project_id, stored_name):
        if PurePath(stored_name).name != stored_name:
            raise ValueError("Invalid stored document name.")
        return self.project_dir(project_id) / stored_name

    def save(self, project_id, stream, raw_filename):
        """Validate and write an uploaded stream; returns its StoredFile metadata."""
        filename = display_filename(raw_filename)
        if not filename:
            raise DocumentError("The uploaded file has no name.")
        extension = os.path.splitext(filename)[1].lower()
        if extension not in ALLOWED_TYPES:
            allowed = ", ".join(sorted(ALLOWED_TYPES))
            raise DocumentError(f"Unsupported file type. Allowed types: {allowed}.")
        content_type, signature = ALLOWED_TYPES[extension]

        directory = self.project_dir(project_id)
        directory.mkdir(parents=True, exist_ok=True)
        stored_name = f"{uuid.uuid4().hex}{extension}"
        digest = hashlib.sha256()
        size = 0
        handle, temp_path = tempfile.mkstemp(dir=directory, prefix=".upload-")
        try:
            with os.fdopen(handle, "wb") as output:
                while chunk := stream.read(CHUNK_SIZE):
                    if size == 0 and signature and not chunk.startswith(signature):
                        raise DocumentError(f"The file is not a valid {extension} document.")
                    digest.update(chunk)
                    output.write(chunk)
                    size += len(chunk)
            if size == 0:
                raise DocumentError("The uploaded file is empty.")
            os.replace(temp_path, directory / stored_name)
        except BaseException:
            Path(temp_path).unlink(missing_ok=True)
            raise

        return StoredFile(
            stored_name=stored_name,
            filename=filename,
            extension=extension.lstrip("."),
            content_type=content_type,
            size_bytes=size,
            sha256=digest.hexdigest(),
        )

    def text_path_for(self, project_id, stored_name):
        """Where a document's extracted Markdown text is kept, next to the original."""
        original = self.path_for(project_id, stored_name)
        return original.with_name(f"{PurePath(stored_name).stem}{EXTRACTED_SUFFIX}")

    def write_text(self, project_id, stored_name, text):
        path = self.text_path_for(project_id, stored_name)
        temp_path = path.with_name(f".{path.name}.tmp")
        temp_path.write_text(text, encoding="utf-8")
        os.replace(temp_path, path)

    def read_text(self, project_id, stored_name):
        return self.text_path_for(project_id, stored_name).read_text(encoding="utf-8")

    def delete(self, project_id, stored_name):
        self.path_for(project_id, stored_name).unlink(missing_ok=True)
        self.text_path_for(project_id, stored_name).unlink(missing_ok=True)

    def delete_project(self, project_id):
        shutil.rmtree(self.project_dir(project_id), ignore_errors=True)
