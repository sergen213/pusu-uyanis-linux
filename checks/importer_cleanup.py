"""A failed real-media check must unwind its private installation tree."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


with tempfile.TemporaryDirectory() as root:
    directory = Path(root)
    missing = directory / "missing.cue"
    result = subprocess.run(
        [sys.argv[1], missing, directory],
        env={**os.environ, "TMPDIR": root},
        capture_output=True,
    )
    if result.returncode != 1 or os.fsencode(missing) not in result.stderr:
        raise SystemExit(f"Expected a missing-media error, got {result.returncode}: {result.stderr!r}")
    if any(directory.iterdir()):
        raise SystemExit(f"Failed import left temporary files: {list(directory.iterdir())}")
