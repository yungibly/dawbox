# Keep a few plugin builds on hand

A scenario can load a VST3 straight from its build folder. Install a copy when
you want it on the window's menu, or want to keep yesterday's build around
while you work on today's.

```sh
dawbox install build/Filter.vst3 --as yesterday
dawbox install build/Filter.vst3
dawbox plugins
dawbox plugins --check
dawbox remove Filter --as yesterday
```

Reinstalling the same name and label replaces that copy. Omit `--as` for the
everyday build. Labels can contain spaces. Use one visible folder name for a
label, with no leading or trailing spaces, path separators or `.vst3` suffix.

The private folder is the only place dawbox looks by itself. Set
`DAWBOX_PLUGINS` to a separate folder to share builds between projects, or use
a fresh one for an automated test. Listing an empty library creates no files.

## See what changed

`dawbox plugins` returns the folder and a sorted `plugins` array. Each entry
has a `name`, `label` and exact `path` to use in a scenario. The empty label
means the everyday build. The following fields come from the files on disk,
without running any plugin code.

| Field | What it tells you |
| --- | --- |
| `kind` | `instrument`, `effect`, or `unknown` if the bundle has no usable manifest. The instrument menu includes unknown builds. |
| `version` | The version in the manifest, or an empty string. |
| `build` | The window checks file IDs, timestamps and sizes. Compare this stamp across runs for one path. Reinstalling an identical file can change it. |
| `status` | `present` if the bundle contains a binary for this platform, otherwise `missingBinary`. |
| `managed` | Whether dawbox recognizes this copy as one it installed and can remove. |

For a load test, use `dawbox plugins --check`. Run this only on plugins you
trust. Each build loads in its own process, with a 15-second timeout, so one
failure doesn't hide the other results. A working build reports `ready`,
channel counts, sidechain and MIDI support, and a parameter count. A failed
build reports `failed` and an `error`. The command exits with code 2 when
the report's `failed` count is nonzero. Use `dawbox params <path>` for details.

The window shows **Changed** on a slot while the disk build differs from
the one you hear. **Missing** means its binary is gone. A reload waits
until every file is present and stable so the current mix can keep playing.
Click the badge to retry after repairing a build.

## Replace or remove just one copy

`dawbox remove` takes the exact `name` and optional label from the list. It
never takes a path. This leaves your original plugin build and every other
label alone. A scenario that refers to a removed path will need another build
at that path or a change to its JSON.

Install checks the new copy in a separate process before swapping it into
place. If the copy fails to load, the working build stays put. Use a local
folder that supports extended attributes and atomic directory swaps. The
install marker lives on the bundle directory, outside its signed contents.

Copies placed by hand or by an older version still appear on the menu when
kept in the root or one label folder below it. If `managed` is false, move
that copy aside first, then install it from its new location. Dawbox will
leave an unrecognized copy alone. Linked bundles and linked label folders
are skipped.
