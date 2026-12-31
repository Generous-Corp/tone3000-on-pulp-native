# macOS TONE3000 evaluation

Download the [latest upstream release](https://github.com/tone-3000/tone3000-plugin/releases/latest)
and the [port release](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases).
Record both tags and installer SHA-256 digests. Run both VST3s on the same
Mac using the same host. Start with the shared A2 and IR workloads.

| Question | Fixture | Pass evidence |
| --- | --- | --- |
| Does the port preserve the rig? | Same A2 capture and short cabinet | Latency-aligned per-channel render, settled level, and saved-session restore |
| Does long convolution behave under load? | Same long stereo IR with full tail drain | Both channels match the agreed audio threshold, with no truncation, xruns, or callback misses in the tested configuration |
| Where is the headroom? | The matched rig, one and four instances, then a capacity sweep | p95/p99/max callback time, process CPU, RSS, and highest stable count at the same rate and buffer |

The [benchmark record](benchmarks.md) includes the v0.0.14 versus v0.0.4
results, missed deadlines and a complete Bogner Fullstack example. Repeat
the comparison for each new pair of releases.

## Run the comparison

Use the [release comparison driver](../native/tools/compare-vst3-releases.py) for the fixed 48 kHz,
128-frame baseline. Use official component state and the converted port
preset for the same rig. The driver refuses a state and preset that are not
the exact CPU conversion pair. Run both against themselves before interpreting
A/B differences. Each run records the host and fixture hashes along with
each VST3's version, build number, executable hash and whole-bundle hash.
The driver checks these again after rendering, including embedded resources
and providers. Changing any of these inputs requires a new solo run.

The factory comparison measures CPU processing. The upstream v0.0.14 plug-in has no GPU path, and
`--paced-instances` does not request the port's GPU mode. Use the separate
[GPU evaluation](gpu-evaluation.md) procedure for A1 CPU/GPU work.

Run the offline reference first. Every paced run requires that passing
reference. Proceed to four only if the one-instance audio and deadline gates
pass. Keep the paths unchanged and use new output directories.

```sh
set -e
python3 -B native/tools/compare-vst3-releases.py \
  "$HOST" "$UPSTREAM_VST3" "$PORT_VST3" "$UPSTREAM_STATE" "$PORT_PRESET" \
  "$INPUT_WAV" "$OFFLINE_OUTPUT_DIR"

python3 -B native/tools/compare-vst3-releases.py \
  "$HOST" "$UPSTREAM_VST3" "$PORT_VST3" "$UPSTREAM_STATE" "$PORT_PRESET" \
  "$INPUT_WAV" "$SOLO_OUTPUT_DIR" --paced-instances 1 \
  --offline-reference "$OFFLINE_OUTPUT_DIR"

python3 -B native/tools/compare-vst3-releases.py \
  "$HOST" "$UPSTREAM_VST3" "$PORT_VST3" "$UPSTREAM_STATE" "$PORT_PRESET" \
  "$INPUT_WAV" "$FOUR_OUTPUT_DIR" --paced-instances 4 \
  --offline-reference "$OFFLINE_OUTPUT_DIR" \
  --single-reference "$SOLO_OUTPUT_DIR"
```

Keep the existing −95 dBFS peak threshold for the matched fixture. Include the
full IR tail in the input and output window. CPU and RSS metrics include the
headless host process. Plugin load is instantiation time and excludes state
restore. Record the macOS build, power mode, foreground workload and system
load with the receipts. For 44.1/96 kHz, odd and changing
callback sizes, editor open/closed, and instance capacity, use the corresponding
DAW checks and record the actual host trace and buffer sequence. The fixed-block
driver alone does not exercise those cases. Report live host checks separately
from headless timing. Include failed runs in the published results.
