#!/usr/bin/env bash
# Include the pinned framework itself. An automatically generated GitHub
# source download contains only its submodule pointer.
set -euo pipefail
test "$(git rev-parse HEAD:external/JUCE)" = "$(git -C external/JUCE rev-parse HEAD)"
mkdir -p dist
git archive --format=tar --prefix=dawbox/ HEAD > dist/source.tar
git -C external/JUCE archive --format=tar --prefix=dawbox/external/JUCE/ HEAD > dist/juce.tar
tar --concatenate --file=dist/source.tar dist/juce.tar
gzip -nc dist/source.tar > dist/dawbox-source.tar.gz
tar -tzf dist/dawbox-source.tar.gz > dist/sources.txt
grep -Fx dawbox/external/JUCE/CMakeLists.txt dist/sources.txt
grep -Fx dawbox/CMakeLists.txt dist/sources.txt
grep -Fx dawbox/cmake/PrivateWebView.cmake dist/sources.txt
grep -Fx dawbox/packaging/notices.py dist/sources.txt
tar -xOzf dist/dawbox-source.tar.gz dawbox/LICENSE | cmp LICENSE -
