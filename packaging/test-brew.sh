#!/usr/bin/env bash
# Run only in CI's disposable Homebrew, using the local archive.
set -euo pipefail
unset DAWBOX_PLUGINS DAWBOX_LOADED DAWBOX_UI_DIR DAWBOX_SELFTEST HOMEBREW_NO_INSTALL_CLEANUP

build=${1:?build directory}
tap="$(brew --repository)/Library/Taps/yungibly/homebrew-release-test"
formula="$tap/Formula/dawbox.rb"
name=yungibly/release-test/dawbox
version=$("$build/dawbox" --version | awk '{print $2}')
probe=$(find "$build/tests/ProbeA_artefacts" -name 'Probe.vst3' -type d -print -quit)
test -d "$probe"
tool="$(brew --prefix)/bin/dawbox"
test ! -e "$tool" && test ! -L "$tool" || exit 1
test ! -e "$(brew --cellar)/dawbox"
test ! -e "$tap"
mkdir -p "$tap/Formula"
git -C "$tap" init -q

# Exercise Homebrew's candidate-to-stable upgrade with a populated library.
python3 packaging/formula.py dist "${version}-rc1" --local > "$formula"
brew install "$name"
export PATH="$(brew --prefix)/bin:$PATH"
library=$(dawbox --json plugins | python3 -c 'import json, sys; print(json.load(sys.stdin)["folder"])')
test "$library" = "$(brew --prefix)/opt/dawbox/libexec/Plugins"
"$tool" install "$probe" --as candidate
test -d "$library/candidate/Probe.vst3"

python3 packaging/formula.py dist "$version" --local > "$formula"
brew upgrade "$name"
test "$(brew list --versions dawbox | awk '{print $NF}')" = "$version"
cmp LICENSE "$(brew --prefix dawbox)/share/doc/dawbox/LICENSE"
test -s "$(brew --prefix dawbox)/share/doc/dawbox/docs/THIRD-PARTY.txt"
brew test "$name"
"$tool" --json plugins --check | python3 -c '
import json, sys
plugin, = json.load(sys.stdin)["plugins"]
assert plugin["label"] == "candidate" and plugin["managed"] and plugin["status"] == "ready", plugin
'
"$tool" remove Probe --as candidate
"$tool" install "$probe"
python3 - "$library" <<'PY'
import json, sys
from pathlib import Path
Path("dist/installed.json").write_text(json.dumps({"tracks":[{"plugins":[{"path":sys.argv[1]+"/Probe.vst3"}]}]}))
PY
export DAWBOX_SELFTEST=1
if [[ "$(uname -s)" == Linux ]]; then
  profile=$(mktemp -d "$PWD/dist/profile.XXXXXX")
  export XDG_CACHE_HOME="$profile/cache" XDG_DATA_HOME="$profile/share" XDG_CONFIG_HOME="$profile/config"
  xvfb-run -a dawbox gui dist/installed.json > dist/gui.log
  test -z "$(find "$profile" -iname '*dawbox*' -print -quit)"
else
  dawbox gui dist/installed.json > dist/gui.log
fi
cat dist/gui.log
python3 - "$library" <<'PY'
import json, sys
from pathlib import Path
line = next(line for line in Path("dist/gui.log").read_text().splitlines() if line.startswith("[selftest] {"))
report = json.loads(line[11:])
assert report["native"] and report["available"] == report["plugins"] == 1 and not report["errors"], report
copies = list(Path(sys.argv[1]).parent.rglob("Probe.vst3"))
assert copies == [Path(sys.argv[1])/"Probe.vst3"], copies
PY

brew uninstall dawbox
test ! -e "$tool"
test ! -L "$tool"
test ! -e "$library"
test ! -e "$(brew --cellar)/dawbox"
test -d "$probe"
