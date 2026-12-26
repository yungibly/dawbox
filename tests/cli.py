"""Exercise the installed CLI contract through a real VST3, without a display."""

import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import wave


binary, probe, *instruments = (Path(arg).resolve() for arg in sys.argv[1:])


def run(*args, source=None, status=0, machine=True):
    if source is not None and not isinstance(source, str):
        source = json.dumps(source)
    process = subprocess.run(
        [binary, *(["--json"] if machine else []), *args],
        input=source or "",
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
    assert "GNU AGPL version 3" in run("--help")["usage"]
    assert run("unknown", status=1)["command"] == "unknown"
    assert "missing" in run("validate", "missing.json", machine=False, status=1)
    assert "tracks[0].pan" in run("validate", "-", source={"tracks": [{"pan": 2}]}, status=1)["error"]
    assert "render.beats" in run("validate", "-", source={"loop": [0, 4]}, status=1)["error"]
    assert "sampleRate" in run("validate", "-", source={"sampleRate": 48000.75}, status=1)["error"]

    # A pipe or file must hold exactly one scenario, even with braces in a name.
    one = json.dumps({"render": {"beats": 1}, "tracks": [{"name": 'Voice "}" \\'}]})
    assert run("validate", "-", source=one + " \t\n")["samples"] == 24000
    for extra in (" trailing", "\n" + one, " ]"):
        (root / "extra.json").write_text(one + extra)
        assert "one JSON" in run("validate", "extra.json", status=1)["error"]
        assert "one JSON" in run("validate", "-", source=one + extra, status=1)["error"]
    assert "JSON" in run("validate", "-", source=one + "\0tail", status=1)["error"]
    quiet = run("test", "-", "--min-peak-db", "-200", source=one, status=2)
    assert quiet["channels"][0]["peakDb"] == -200 and quiet["failures"]

    params = run("params", probe)
    controls = {p["name"]: p for p in params["params"]}
    assert controls["Gain"]["id"] and controls["Gain"]["automatable"]
    assert "build" in controls["Report"]["choices"]
    assert "choices" not in controls["Delay"]

    # Different spellings of the same VST3 control cannot fight each other.
    gain_id = controls["Gain"]["id"]
    effect = {"path": str(probe)}
    case = {"render": {"from": 1, "beats": 0.01}, "tracks": [{"plugins": [effect]}]}
    for section, settings in [
        ("params", {"gain": 0.25, "Gain": 0.5}),
        ("automation", {gain_id: [[0, 0.5]], "Gain": [[0, 0.75]]}),
    ]:
        effect[section] = settings
        error = run("validate", "-", source=case, status=1)["error"]
        assert "tracks[0].plugins[0]." + section in error and all(key in error for key in settings), error
        del effect[section]

    # The starting value follows automation even when its key is an alias.
    # Probe writes the gain to the right channel, so compare against the audio.
    effect["params"] = {"gain": 0.25, "report": "gain"}
    effect["automation"] = {gain_id: [[0, 0.5], [1, 0.75]]}
    result = run("test", "-", "--fail-on-warning", source=case)
    plugin = result["plugins"][0]
    assert plugin["automated"] == ["gain"] and set(plugin["params"]) == {"gain", "report"}
    assert float(plugin["params"]["gain"]) == result["channels"][1]["dcOffset"] == 0.75
    assert run("validate", "-", source=case)["plugins"] == [plugin]
    del effect["params"]["gain"]
    only_lane = run("validate", "-", source=case)["plugins"][0]
    assert only_lane["automated"] == [gain_id] and float(only_lane["params"][gain_id]) == 0.75

    # A menu typo must not let the plugin silently test its default choice.
    for section, value in [("params", "typo"), ("automation", [[0, "typo"]])]:
        case["tracks"][0]["plugins"] = [{"path": str(probe), section: {"report": value}}]
        failed = run("test", "-", "--fail-on-warning", source=case, status=2)
        warning, = failed["warnings"]
        assert section + ".report" in warning and "typo" in warning and "input" in warning, warning

    # Bypassing an effect before the first instrument creates no audio for
    # the instrument to replace, so a warning would fail a valid test.
    for synth in instruments:
        notes = {"clips": [{"notes": [{"note": 60}]}], "plugins": [{"path": str(synth)}]}
        expected = run("test", "-", "--fail-on-warning", source={"tracks": [notes]})
        notes["plugins"].insert(0, {"path": str(probe), "bypass": True})
        dry = run("test", "-", "--fail-on-warning", source={"tracks": [notes]})
        assert dry["channels"] == expected["channels"] and not dry["warnings"]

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

    # New files have no file identifier. Follow parent links before rendering
    # so that even an empty output path cannot modify an input plugin bundle.
    (root / "Local.vst3").mkdir()
    inside = alias / "Local.vst3" / "new" / "result.wav"
    plugin = {"master": {"plugins": [{"path": "Local.vst3"}]}, "render": {"beats": 1}}
    assert "overwrite" in run("render", "-", inside, source=plugin, status=1)["error"]
    assert not inside.parent.exists()
