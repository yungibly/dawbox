"""Exercise the installed CLI contract through a real VST3, without a display."""

import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import wave


binary, probe = (Path(arg).resolve() for arg in sys.argv[1:])


def run(*args, source=None, status=0, machine=True):
    process = subprocess.run(
        [binary, *(["--json"] if machine else []), *args],
        input=json.dumps(source) if source is not None else "",
        cwd=root, text=True, capture_output=True, timeout=30,
    )
    assert process.returncode == status, (args, process.returncode, process.stdout, process.stderr)
    if machine:
        assert len(process.stdout.splitlines()) == 1, (args, process.stdout, process.stderr)
    elif status:
        assert process.stderr and not process.stdout, (args, process.stderr, process.stdout)
        return process.stderr
    return json.loads(process.stdout)


with tempfile.TemporaryDirectory(prefix="dawbox cli ") as directory:
    root = Path(directory).resolve()
    assert run("--version")["version"]
    assert "test" in run("--help")["usage"]
    assert run("unknown", status=1)["command"] == "unknown"
    assert "missing" in run("validate", "missing.json", machine=False, status=1)
    assert "tracks[0].pan" in run("validate", "-", source={"tracks": [{"pan": 2}]}, status=1)["error"]
    assert "render.beats" in run("validate", "-", source={"loop": [0, 4]}, status=1)["error"]

    params = run("params", probe)
    controls = {p["name"]: p for p in params["params"]}
    assert controls["Gain"]["id"] and controls["Gain"]["automatable"]
    assert "build" in controls["Report"]["choices"]
    assert "choices" not in controls["Delay"]

    # Uneven blocks and latency longer than a block expose alignment mistakes.
    with wave.open(str(root / "audio.wav"), "wb") as wav:
        wav.setparams((2, 2, 48000, 0, "NONE", "NONE"))
        wav.writeframes(b"".join(
            struct.pack("<hh", 16384 if i == 130 else 0, -8192 if i == 87 else 0)
            for i in range(377)
        ))

    slot = {"path": str(probe), "params": {"delay": "101"}}
    track = {"clips": [{"file": "audio.wav"}], "plugins": [slot]}
    scenario = {"blockSize": 73, "tracks": [track], "render": {"tail": 0.01}}
    filename = root / "test.json"
    filename.write_text(json.dumps(scenario))
    plan = run("validate", filename)
    assert "channels" not in plan and "output" not in plan
    assert plan["samples"] == 857 and plan["latencySamples"] == 101
    assert plan["plugins"][0]["params"]["delay"] == "101"
    assert plan == run("validate", "-", source=scenario)

    rendered = run("render", filename, "ref.wav", machine=False)
    assert rendered["output"] == str(root / "ref.wav")
    left, right = rendered["channels"]
    assert left["peakSample"] == 130 and left["peakDb"] == -6.02
    assert right["peakSample"] == 87 and right["peakDb"] == -12.04
    assert left["tailPeakDb"] == -200 and left["nanOrInf"] == 0

    before = set(root.iterdir())
    reference = ["--reference", "ref.wav"]
    exact = run("test", filename, *reference, "--min-peak-db", "-7", "--max-peak-db", "0")
    assert exact["passed"] and not exact["failures"]
    assert exact["reference"]["exact"] and exact["reference"]["mismatches"] == 0
    assert exact["channels"] == rendered["channels"]
    assert run("test", filename, "--min-peak-db", "-6.02", status=2)["failures"]
    assert run("test", filename, "--max-peak-db", "-7", status=2)["failures"]

    slot["params"]["gain"] = 0.5
    changed = run("test", "-", *reference, source=scenario, status=2)
    assert changed["reference"]["mismatches"] == 1
    assert changed["reference"]["firstMismatch"] == 130
    assert changed["reference"]["peakErrorDb"] == -12.04
    assert run("test", "-", *reference, "--tolerance-db", "-12", source=scenario)["passed"]
    assert not run("test", "-", *reference, "--tolerance-db", "-13", source=scenario, status=2)["passed"]
    assert set(root.iterdir()) == before

    track["gain"] = 20
    loud = run("test", "-", "--max-peak-db", "0", source=scenario, status=2)
    assert loud["channels"][1]["firstOverFullScale"] == 87
    del track["gain"]
    (root / "broken.state").write_bytes(struct.pack("=f", float("nan")))
    slot["state"] = "broken.state"
    broken = run("test", "-", source=scenario, status=2)
    assert broken["channels"][0]["nanOrInf"] > 0
    run("render", "-", "broken.wav", source=scenario)
    bad_reference = run("test", filename, "--reference", "broken.wav", status=2)
    assert bad_reference["reference"]["nanOrInf"] > 0
    del slot["state"]

    # No implicit resampling or padding to make a comparison pass.
    short = run("test", filename, "--reference", "audio.wav", status=2)
    assert short["reference"]["samples"] == 377 and short["failures"]
    converted = run("test", "-", "--fail-on-warning", source={**scenario, "sampleRate": 44100}, status=2)
    assert converted["warnings"] and not converted["passed"]

    for args in [
        ["--min-peak-db"], ["--min-peak-db", "quiet"], ["--max-peak-db", "NaN"],
        ["--min-peak-db", "0", "--max-peak-db", "-1"], ["--tolerance-db", "-50"],
        ["--reference", "missing.wav"], ["--reference", filename], ["--typo"],
        ["--fail-on-warning", "--fail-on-warning"],
    ]:
        assert run("test", filename, *args, status=1)["error"]

    # A bad render cannot erase a previous render or overwrite a session input.
    previous = (root / "ref.wav").read_bytes()
    assert "missing" in run("render", "missing.json", "ref.wav", status=1)["error"]
    assert (root / "ref.wav").read_bytes() == previous
    alias = root / "alias"
    alias.symlink_to(root, target_is_directory=True)
    for path in [filename, root / "audio.wav", alias / "audio.wav"]:
        previous = path.read_bytes()
        assert "overwrite" in run("render", filename, path, status=1)["error"]
        assert path.read_bytes() == previous
