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
It installs a local archive as a release candidate and adds a labelled VST3.
It upgrades to the stable version using the same archive, checks
that the build is still loadable and removable, opens the window silently,
then uninstalls. The original VST3 stays in the build tree.

## Publish binaries

1. Set the project version in `CMakeLists.txt`. When updating JUCE, check the
   dependency inventory and `packaging/notices.py`. Keep `BREW_TAP_TOKEN`
   in the Dawbox repository's Actions secrets,
   with contents write access limited to `yungibly/homebrew-tap`.
2. Merge the tested changes into `main`. Push a tag named `v` followed by
   that exact version on the merged commit. A manual workflow run rehearses
   the builds and installs without publishing.
3. Check the release and all four live installs in Actions. Only a tag push can
   publish. The workflow verifies the version and main ancestry, creates a
   GitHub release with all four archives, SHA-256 sums and a source archive
   including the exact JUCE submodule, then updates just `Formula/dawbox.rb`.
   If the tap update fails, correct its permission and rerun the failed jobs.
4. Each fresh runner installs from the public tap. It checks the URL for
   its architecture, version and licence, compares a render with its
   reference, opens the window without starting playback and uninstalls.
   The Mac runners also verify both code signatures.

To check a release by hand, download all five archives and `SHA256SUMS` from
the same release, then run `shasum -a 256 -c SHA256SUMS`. The full source
asset is **dawbox-source.tar.gz**. GitHub’s automatic source links omit JUCE.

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
