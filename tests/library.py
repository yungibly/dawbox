"""Exercise the real CLI and probe bundles in a disposable private library."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


dawbox, probe_a, probe_b, synth = (Path(arg).resolve() for arg in sys.argv[1:])


def run(*args, code=0, folder=None):
    result = subprocess.run(
        [dawbox, "--json", *args],
        env=dict(os.environ, HOME=str(base), DAWBOX_PLUGINS=str(folder or library)),
        capture_output=True,
        text=True,
        timeout=60,
    )
    assert result.returncode == code, (args, result.returncode, result.stdout, result.stderr)
    report = json.loads(result.stdout)
    if code == 1:
        assert report["error"], (args, report)
    return report


with tempfile.TemporaryDirectory(prefix="dawbox library ") as directory:
    base = Path(directory).resolve()
    library = base / "Plugins"
    everyday = library / "Probe.vst3"
    other = library / "no sidechain" / "Probe.vst3"

    # Listing is read-only and doesn't create an empty library.
    assert run("plugins") == {"folder": str(library), "plugins": []}
    assert not library.exists()
    if sys.platform == "linux":
        run("plugins", folder=base / ".vst3", code=1)

    # A stable Homebrew opt path may have a symlink in its parent.
    keg, opt = base / "keg", base / "opt"
    keg.mkdir()
    opt.symlink_to(keg, target_is_directory=True)
    installed = run("install", probe_a, folder=opt / "Plugins")
    assert Path(installed["path"]) == opt / "Plugins" / "Probe.vst3"
    run("remove", "Probe", folder=opt / "Plugins")
    assert not list((keg / "Plugins").iterdir())

    first = run("install", probe_a)
    assert Path(first["path"]) == everyday and first["managed"]
    assert first["kind"] == "effect" and first["version"] and first["build"]
    assert first["status"] == "present"

    run("install", probe_b, "--as", "no sidechain")
    run("install", synth)
    entries = run("plugins", "--check")
    assert entries["failed"] == 0
    a, b, instrument = entries["plugins"]
    assert a["sidechainInput"] and not b["sidechainInput"]
    assert b["label"] == "no sidechain" and Path(b["path"]) == other
    assert instrument["kind"] == "instrument" and instrument["takesMidi"]
    assert all(p["status"] == "ready" and p["parameterCount"] > 0 for p in entries["plugins"])

    # A bad copy, the installed file itself or an escaping label must leave
    # both working builds intact.
    broken = base / "broken" / "Probe.vst3"
    broken.mkdir(parents=True)
    assert str(broken) in run("install", broken, code=1)["error"]
    run("install", broken, "--as", "broken", code=1)
    assert not (library / "broken").exists()
    run("install", everyday, code=1)
    for label in ("", " ", ".", "..", "../other", "a/b", "~", "Probe.vst3"):
        run("install", probe_a, "--as", label, code=1)
    assert run("plugins")["plugins"][0] == first
    assert run("params", everyday)["sidechainInput"]
    assert not any(p.name.startswith(".dawbox") for p in library.iterdir())

    # A manually copied VST3 must never be removed or overwritten by name.
    manual = library / "manual"
    shutil.copytree(everyday, manual / "Probe.vst3")
    assert not next(p for p in run("plugins")["plugins"] if p["label"] == "manual")["managed"]
    run("install", probe_b, "--as", "manual", code=1)
    run("remove", "Probe", "--as", "manual", code=1)
    assert run("params", manual / "Probe.vst3")["sidechainInput"]

    run("install", probe_b)
    assert not run("params", everyday)["sidechainInput"]
    run("remove", "../Probe", code=1)
    run("remove", str(everyday), code=1)
    run("remove", "Probe", "--as", "", code=1)
    assert everyday.is_dir() and other.is_dir()

    # No recursing through bundles, linked directories or staging folders.
    (library / "linked").symlink_to(probe_a.parent, target_is_directory=True)
    (library / "Alias.vst3").symlink_to(probe_a, target_is_directory=True)
    (library / ".dawbox-hidden" / "Hidden.vst3").mkdir(parents=True)
    (manual / "Probe.vst3" / "Nested.vst3").mkdir()
    run("install", probe_b, "--as", "linked", code=1)
    run("remove", "Alias", code=1)
    run("plugins", folder=library / "linked", code=1)
    assert len(run("plugins")["plugins"]) == 4
    assert run("params", probe_a)["sidechainInput"]

    # A build can disappear on disk while the other builds are still useful.
    shutil.rmtree(other / "Contents")
    if sys.platform == "linux":
        wrong = other / "Contents" / "other-linux"
        wrong.mkdir(parents=True)
        (wrong / "Probe.so").write_bytes(b"unrelated")
        native = other / "Contents" / (os.uname().machine + "-linux")
        native.mkdir()
        (native / "README").write_text("No binary")
    assert next(p for p in run("plugins")["plugins"] if p["label"] == "no sidechain")["status"] == "missingBinary"
    checked = run("plugins", "--check", code=2)
    assert checked["failed"] == 1
    failed, = (p for p in checked["plugins"] if p["status"] == "failed")
    assert failed["label"] == "no sidechain" and failed["error"]

    result = run("remove", "Probe", "--as", "no sidechain")
    assert Path(result["removed"]) == other and not other.parent.exists()
    assert everyday.is_dir()
    run("remove", "Probe")
    run("remove", "ProbeSynth")
    run("remove", "Probe", code=1)
    assert not everyday.exists() and (manual / "Probe.vst3").is_dir()
