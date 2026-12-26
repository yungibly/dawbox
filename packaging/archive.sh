#!/usr/bin/env bash
# Build one native, relocatable package. No plugin, preference or link is
# installed on the machine producing the archive.
set -euo pipefail

build=${1:?pass a CMake build directory}
target="$(uname -s)-$(uname -m)"
output="$PWD/dist/dawbox-$target"
mkdir -p "$output"
cp "$build/dawbox" "$output/"
case "$(uname -s)" in
  Darwin)
    ditto "$build/app.noindex/dawbox.app" "$output/dawbox.app"
    strip -x "$output/dawbox" "$output/dawbox.app/Contents/MacOS/dawbox"
    codesign --force --sign - "$output/dawbox"
    codesign --force --sign - "$output/dawbox.app"
    codesign --verify --strict "$output/dawbox.app"
    ;;
  Linux)
    cp "$build/app.noindex/dawbox" "$output/dawbox-gui"
    strip --strip-unneeded "$output/dawbox" "$output/dawbox-gui"
    ;;
  *) exit 1 ;;
esac

mkdir -p "$output/docs"
cp README.md LICENSE "$output/"
cp docs/automation.md docs/plugins.md docs/releasing.md "$output/docs/"
cp external/JUCE/LICENSE.md "$output/docs/JUCE.md"
cp external/JUCE/JUCE.spdx.json "$output/docs/"
python3 packaging/notices.py > "$output/docs/THIRD-PARTY.txt"

if [[ ${2:-} == --stage-only ]]; then exit 0; fi
COPYFILE_DISABLE=1 tar -C dist -czf "$output.tar.gz" "dawbox-$target"
