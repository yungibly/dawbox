"""Open the real packaged window on disposable builds without opening audio."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import wave


def check(mode, scenario):
    result = subprocess.run(
        [tool, "gui", scenario],
        env=dict(os.environ, DAWBOX_SELFTEST=mode, DAWBOX_PLUGINS=str(base / "Plugins"),
                 DAWBOX_LOADED=str(base / "Loaded"), DAWBOX_UI_DIR=""),
        capture_output=True, text=True, timeout=32,
    )
    print(result.stdout, result.stderr, flush=True)
    assert result.returncode == 0, (mode, result.returncode)
    report = json.loads(next(line[11:] for line in result.stdout.splitlines() if line.startswith("[selftest] {")))
    assert report["native"] and not report["errors"], report
    assert report["tracks"] == 1 and report["clips"] == 1 and report["plugins"] == 1, report
    if mode == "notes":
        assert report["notes"] == 2, report
    if mode == "editor":
        assert "plays, stops" in result.stdout
    if mode == "reload":
        assert "new build 1 time" in result.stdout


tool, effect, synth = map(Path, sys.argv[1:])
with tempfile.TemporaryDirectory(prefix="dawbox window ") as work:
    base = Path(work).resolve()
    # Only touch the modification date on the test's own private copy.
    shutil.copytree(effect, base / effect.name, symlinks=True)
    with wave.open(str(base / "input.wav"), "wb") as audio:
        audio.setparams((2, 2, 48000, 0, "NONE", ""))
        audio.writeframes(bytes(48000))

    scenario = base / "test scenario.json"
    scenario.write_text(json.dumps({"tracks": [{
        "clips": [{"file": "input.wav"}], "plugins": [{"path": effect.name}]
    }]}))
    for test in ("1", "editor", "reload"):
        check(test, scenario)
    scenario.write_text(json.dumps({"tracks": [{
        "clips": [{"notes": [{"note": 60}]}], "plugins": [{"path": str(synth)}]
    }]}))
    check("notes", scenario)
