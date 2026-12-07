"""Open a file the backend stores in the computer's own viewer (the default app for its type)."""

import os
import subprocess
import sys
from pathlib import Path


class OpenError(RuntimeError):
    """The file could not be handed to the system; the message is safe to show."""


def open_with_system(path: Path) -> None:
    if not path.is_file():
        raise OpenError("The original file is missing.")
    try:
        if sys.platform.startswith("win"):
            os.startfile(str(path))  # type: ignore[attr-defined]
            return
        command = ["open", str(path)] if sys.platform == "darwin" else ["xdg-open", str(path)]
        subprocess.Popen(
            command,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            start_new_session=True,
        )
    except OSError as error:
        raise OpenError("No app on this computer could open the file.") from error
