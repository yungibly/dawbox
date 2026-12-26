#!/usr/bin/env bash
# Run only in CI's disposable Homebrew, using the local archive.
set -euo pipefail

build=${1:?build directory}
tap="$(brew --repository)/Library/Taps/yungibly/homebrew-release-test"
formula="$tap/Formula/dawbox.rb"
name=yungibly/release-test/dawbox
version=$("$build/dawbox" --version | awk '{print $2}')
probe=$(find "$build/tests/ProbeA_artefacts" -name 'Probe.vst3' -type d -print -quit)
test -d "$probe"
test ! -e "$(brew --prefix)/bin/dawbox"
test ! -e "$tap"
mkdir -p "$tap/Formula"
git -C "$tap" init -q

# Use the previous version number to exercise an upgrade with a live library.
python3 packaging/formula.py dist 0.0.1 --local > "$formula"
brew install "$name"
tool="$(brew --prefix)/bin/dawbox"
"$tool" install "$probe" --as candidate
library=$("$tool" --json plugins | python3 -c 'import json, sys; print(json.load(sys.stdin)["folder"])')
test "$library" = "$(brew --prefix)/opt/dawbox/libexec/Plugins"
test -d "$library/candidate/Probe.vst3"

python3 packaging/formula.py dist "$version" --local > "$formula"
brew upgrade "$name"
brew test "$name"
"$tool" --json plugins --check | python3 -c '
import json, sys
plugin, = json.load(sys.stdin)["plugins"]
assert plugin["label"] == "candidate" and plugin["managed"] and plugin["status"] == "ready", plugin
'
"$tool" remove Probe --as candidate
"$tool" install "$probe"
export DAWBOX_SELFTEST=1
if [[ "$(uname -s)" == Linux ]]; then
  xvfb-run -a "$tool" gui
else
  "$tool" gui
fi

brew uninstall "$name"
test ! -e "$tool"
test ! -L "$tool"
test ! -e "$library"
test ! -e "$(brew --cellar)/dawbox"
test -d "$probe"
