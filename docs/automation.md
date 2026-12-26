# Test a plugin from a script

Use the same [scenario](../README.md#writing-a-scenario) for listening and for
automated checks. These commands run offline on macOS and Linux, without a
window, audio device or plugin installation. They load the exact VST3 you
name. Only run scenarios and plugins you trust.

## Start with one effect

Put `input.wav` beside `effect.json` and point the slot at a local build.

```json
{
  "tracks": [{
    "name": "Input",
    "clips": [{"file": "input.wav"}],
    "plugins": [{"path": "build/Filter.vst3"}]
  }],
  "render": {"tail": 1}
}
```

```sh
dawbox params build/Filter.vst3
dawbox validate effect.json
dawbox test effect.json --min-peak-db -80 --max-peak-db 0 --fail-on-warning
dawbox render effect.json before.wav
```

- `params` reports each control's ID, current and default normalized values,
  units, display text at both ends (`atZero`, `atOne`) and whether it accepts
  automation. Stepped parameters include `steps` and up to 64 `choices`.
  For a larger range, use the normalized value or the plugin's display text.
- `validate` loads the audio, states and plugins, checks routing, and resolves
  the render length and latency. Inspect `plugins[].params` for the effective
  values at the render start, including automation. `plugins[].automated`
  lists the keys driven by lanes when present. A text value that maps to a
  different menu choice warns for discrete controls with up to 64 steps.
  Use `test --fail-on-warning` to catch it. Validation skips audio processing.
- `test` processes the entire master, including the tail, and checks for
  non-finite samples. Add limits to catch silence, clipping or a change in
  output. No audio file is created.
- `render` writes a stereo 32-bit float WAV, even when the signal clips. It
  replaces the destination only after finishing the file. Keep output paths
  separate from the scenario, source files, plugin bundles and saved states.

Set `sampleRate` to a whole number from 8,000 to 384,000 Hz. WAV headers
store whole Hz, so the saved file and its comparison use the same rate.

Use `"bypass": true` on an effect for a dry comparison with the same timing.
MIDI stays routed to the first slot that accepts it. Bypassing that slot
won't send notes to the next instrument. For a different instrument, change
the slot's `path` or use a separate track.

## Compare two builds

After rebuilding the VST3 at the same path, run the scenario again against
the first render.

```sh
dawbox --json test effect.json --reference before.wav
dawbox --json test effect.json --reference before.wav --tolerance-db -100
```

The first command requires exact equality for every decoded 32-bit float
sample. Use a Dawbox render as the reference for float precision. When
reading 32-bit integer PCM, the conversion to float can round away changes
in the lowest bits. The second command allows an absolute difference up to
0.00001 full scale on either channel.
Use the second only if a small difference is intentional. Check that the
plugin itself is deterministic before relying on an exact comparison.

The reference WAV must match the sample rate, stereo channel count and
length of the render. No resampling, extra padding or time shift is applied.
The `reference` object reports `peakErrorDb`, `rmsErrorDb` and the number of
individual samples outside the tolerance (`mismatches`). If any differ,
`firstMismatch` identifies the first affected frame, counting from zero
after latency compensation. `reference.nanOrInf` counts non-finite samples
in the reference itself. Any such sample fails the check, even with a
tolerance. A format or length mismatch fails without comparing samples.

Both commands stream the master in blocks. The session still holds input
clips in memory. A long render or reference comparison needs no extra
full-length output buffer.

## Feed a scenario directly

Use `-` for the scenario in `validate`, `test` or `render`. Send one JSON
object per invocation. Relative paths start at the current working directory
for stdin and at the scenario's parent directory for a file. This smoke test
needs no plugin or fixture and should report 24,000 silent frames.

```sh
printf '%s\n' '{"render":{"beats":1}}' | dawbox --json test -
```

To check several block sizes without writing temporary scenarios, run this
in the directory containing `effect.json`.

```python
import json
import subprocess

with open("effect.json") as source:
    scenario = json.load(source)

for size in (32, 127, 512, 1024):
    scenario["blockSize"] = size
    result = subprocess.run(
        ["dawbox", "--json", "test", "-", "--min-peak-db", "-80", "--max-peak-db", "0"],
        input=json.dumps(scenario), text=True, capture_output=True, timeout=60,
    )
    if not result.stdout:
        raise RuntimeError(result.stderr or f"dawbox exited with {result.returncode}")
    report = json.loads(result.stdout)
    if result.returncode:
        raise RuntimeError((size, report))
    print(size, report["latencySamples"], [ch["peakDb"] for ch in report["channels"]])
```

## Read the result

Put `--json` **before** a command for one compact JSON object on stdout.
This sends plugin console output to stderr. Without the flag reports
are indented and errors go to stderr.

| Exit | Meaning |
| --- | --- |
| 0 | The command succeeded. |
| 1 | Bad input, load failure or I/O error. With `--json` read `command` and `error`. |
| 2 | A check failed. Read `test`'s `passed`, `failures` and measurements, or [`plugins --check`](plugins.md)'s per-build results. |

The master peak is the largest absolute sample on either channel, including
the tail. `--min-peak-db` and `--max-peak-db` are inclusive. All dB options
accept finite numbers between -200 and 200. Comparisons use unrounded
amplitudes. Reports round dB to two places, with a display floor of -200.
Silence displays as -200 but falls below even `--min-peak-db -200`.
`--fail-on-warning` also fails a test if `warnings` contains an entry, such
as a sample rate conversion.

`channels[0]` is left, `channels[1]` is right. Each gives the peak and RMS
in dBFS, `peakSample`, a signed mean (`dcOffset`), and counts of samples
over full scale and samples that are NaN or infinite. Nonzero counts include
the corresponding zero-based `firstOverFullScale` or `firstNanOrInf` index.
When a tail is rendered, `tailPeakDb` reports its loudest sample.
