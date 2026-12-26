#!/usr/bin/env bash
set -euo pipefail

# Only a matching tag on main can produce a public release.
git merge-base --is-ancestor "$GITHUB_SHA" origin/main
version=$(sed -nE 's/^project\(dawbox VERSION ([0-9.]+) .*/\1/p' CMakeLists.txt)
test "v$version" = "$GITHUB_REF_NAME"
grep -q 'GNU AFFERO GENERAL PUBLIC LICENSE' LICENSE

bash packaging/source.sh
python3 packaging/formula.py dist "$version" > dawbox.rb
ruby -c dawbox.rb
(cd dist && sha256sum dawbox-*.tar.gz > SHA256SUMS && sha256sum -c SHA256SUMS)
gh release create "$GITHUB_REF_NAME" dist/dawbox-*.tar.gz dist/SHA256SUMS \
  --title "dawbox $version" --verify-tag --generate-notes \
  --notes 'Install with `brew install yungibly/tap/dawbox` or upgrade with `brew upgrade dawbox`. Run `dawbox gui` to open the window. Native builds cover Apple Silicon and Intel Macs, and Arm64 and x86-64 Linux.

On Ubuntu 24.04, install the desktop runtime with `sudo apt install libwebkit2gtk-4.1-0 libasound2t64`. The CLI also works headlessly.

Dawbox is licensed under GNU AGPLv3 only. Download **dawbox-source.tar.gz** below for the complete corresponding source, including JUCE and the build scripts. GitHub’s automatic source downloads omit the JUCE submodule. **SHA256SUMS** covers all five archives.'
