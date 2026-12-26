#!/usr/bin/env bash
set -euo pipefail

# Only a matching tag on main can produce a public release.
git merge-base --is-ancestor "$GITHUB_SHA" origin/main
version=$(sed -nE 's/^project\(dawbox VERSION ([0-9.]+) .*/\1/p' CMakeLists.txt)
test "v$version" = "$GITHUB_REF_NAME"
test -s LICENSE || { echo "Public releases need a project LICENSE." >&2; exit 1; }

bash packaging/source.sh
python3 packaging/formula.py dist "$version" > dawbox.rb
ruby -c dawbox.rb
(cd dist && sha256sum dawbox-*.tar.gz > SHA256SUMS && sha256sum -c SHA256SUMS)
gh release create "$GITHUB_REF_NAME" dist/dawbox-*.tar.gz dist/SHA256SUMS \
  --title "dawbox $version" --verify-tag --generate-notes \
  --notes 'Install on macOS or Linux with `brew install yungibly/tap/dawbox`. Open the window with `dawbox gui`. The source archive includes the pinned JUCE framework.'
