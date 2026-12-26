#!/usr/bin/env bash
# From a tagged checkout, install exactly what a new Homebrew user gets.
set -euo pipefail
unset DAWBOX_PLUGINS DAWBOX_LOADED DAWBOX_UI_DIR DAWBOX_SELFTEST

tag=${1:?release tag, e.g. v0.2.0}
name=yungibly/tap/dawbox
prefix=$(brew --prefix)
rack="$(brew --cellar)/dawbox"
opt="$prefix/opt/dawbox"
export PATH="$prefix/bin:$PATH"

check_absent() {
  for path in "$prefix/bin/dawbox" "$opt" "$rack"; do
    if [[ -e "$path" || -L "$path" ]]; then
      echo "Expected a clean Homebrew installation. Found $path" >&2
      exit 1
    fi
  done
}

check_absent
brew install "$name"
url="https://github.com/yungibly/dawbox/releases/download/$tag/dawbox-$(uname -s)-$(uname -m).tar.gz"
brew info --json=v2 --formula "$name" | python3 -c '
import json, sys
formula, = json.load(sys.stdin)["formulae"]
assert formula["versions"]["stable"] == sys.argv[1], formula["versions"]
assert formula["urls"]["stable"]["url"] == sys.argv[2], formula["urls"]
assert formula["license"] == "AGPL-3.0-only", formula["license"]
' "${tag#v}" "$url"
cmp LICENSE "$opt/share/doc/dawbox/LICENSE"
if [[ "$(uname -s)" == Darwin ]]; then
  codesign --verify --strict "$opt/libexec/dawbox"
  codesign --verify --strict "$opt/libexec/dawbox.app"
fi
brew test "$name"  # Includes version, private library, render and sample comparison.

python3 - <<'PY'
import json, os, subprocess, sys
display = ["xvfb-run", "-a"] if sys.platform == "linux" else []
result = subprocess.run(display + ["dawbox", "gui"], env=dict(os.environ, DAWBOX_SELFTEST="1"),
                        stdout=subprocess.PIPE, text=True, check=True, timeout=45)
print(result.stdout)
report = json.loads(next(s[11:] for s in result.stdout.splitlines() if s.startswith("[selftest] {")))
assert report["native"] and report["available"] == 0 and not report["errors"], report
PY

brew uninstall dawbox
check_absent
