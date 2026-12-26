# Homebrew releases

The build runs natively on Intel and Arm Macs, and on x86-64 and AArch64
Ubuntu runners. Pull requests exercise optimized builds. Merges to main run
the debug tests with JUCE assertions enabled.

## Verify the package

In a disposable Homebrew environment with the [build tools](../README.md#setting-up-on-a-new-machine)
installed, run the following from the project root.

```sh
cmake --preset release -DDAWBOX_TEST_WINDOW=ON
cmake --build --preset release --parallel 3
ctest --preset release
bash packaging/archive.sh build/release
bash packaging/test-brew.sh build/release
```

On headless Linux, prefix the CTest command with `xvfb-run -a`. The Homebrew
check uses a temporary test tap and refuses to replace an existing Dawbox.
It installs a local archive and a labelled VST3, upgrades the package, checks
that the build is still loadable and removable, opens the window silently,
then uninstalls. The original VST3 stays in the build tree.

## Source installs

Until the project has approved binary distribution terms the tap can point
directly at the two existing public source archives. Use a tested commit
that has already been pushed. From that checkout run
`python3 packaging/formula.py dist 0.2.0 --source > ../homebrew-tap/Formula/dawbox.rb`.
Review the pinned revisions and checksums in the tap PR. Homebrew builds
only the tool and window locally, using the same package layout. The
formula version is `0.2.0-rc1` so a later binary release upgrades normally.

## Publish binaries

1. Set the project version in `CMakeLists.txt`. Include the project's approved
   distribution terms in `LICENSE` and check the JUCE and bundled dependency
   notices. Keep `BREW_TAP_TOKEN` in the Dawbox repository's Actions secrets,
   with contents write access limited to `yungibly/homebrew-tap`.
2. Merge the tested changes into `main`. Push a tag named `v` followed by
   that exact version on the merged commit. A manual workflow run rehearses
   the builds and installs without publishing.
3. Check the release and final live install in Actions. Only a tag push can
   publish. The workflow verifies the version and main ancestry, creates a
   GitHub release with all four archives, SHA-256 sums and a source archive
   including the exact JUCE submodule, then updates just `Formula/dawbox.rb`.
   If the tap update fails, correct its permission and rerun the failed jobs.

## Installed layout

`brew install yungibly/tap/dawbox` installs one command. Use `dawbox gui`
for the app. No copy in Applications, login item, service or separate
desktop shortcut is needed. Use an up-to-date Homebrew with support for
`post_install_steps`. The macOS app is ad-hoc signed. Linux archives target
Ubuntu 24.04 or a compatible system with recent glibc and libstdc++. Use a
desktop with X11 or XWayland, GTK 3, WebKitGTK 4.1, ALSA, Fontconfig and
FreeType. On Ubuntu 24.04, `sudo apt install libwebkit2gtk-4.1-0 libasound2t64`
supplies the window's runtime dependencies on a typical desktop. The CLI
runs without an audio device, GUI libraries or a display.

**Uninstall with `brew uninstall dawbox`.** The default private copies and
temporary hot-reload builds live inside the Homebrew keg on both platforms.
A normal upgrade moves the library directory intact to preserve ownership
receipts, and saved scenarios point through Homebrew's stable opt path.
The embedded page uses a nonpersistent WebKit data store on both platforms.
Uninstall removes the keg and command. Keep your originals, saved scenarios
and renders outside the keg. For a persistent library set `DAWBOX_PLUGINS`
to your own directory. Explicit paths, separate source installs and their
old caches, third-party plugin data, and caches managed by Homebrew or the
operating system remain outside the formula's control.
