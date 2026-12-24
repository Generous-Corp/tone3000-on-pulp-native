# macOS TONE3000 evaluation

The comparison uses the official [TONE3000 v0.0.14 release](https://github.com/tone-3000/tone3000-plugin/releases/tag/v0.0.14) and the port's v0.0.4 release candidate. Use VST3 for both, on the same host and hardware. Compare shared A2 and IR workloads first. The port's A1 GPU measurements are a separate experiment.

| Question | Fixture | Pass evidence |
| --- | --- | --- |
| Does the port preserve the rig? | Same A2 capture and short cabinet | Latency-aligned per-channel render, settled level, and saved-session restore |
| Does long convolution behave under load? | Same long stereo IR with full tail drain | Both channels match the agreed audio threshold, with no truncation, xruns, or callback misses in the tested configuration |
| Where is the headroom? | The matched rig, one and four instances, then a capacity sweep | p95/p99/max callback time, process CPU, RSS, and highest stable count at the same rate and buffer |

Check the existing [benchmark record](benchmarks.md) for prior v0.0.14 results and limitations. The earlier matched A2 Lite and cabinet case showed −110.69 dBFS peak residual. It does not establish the performance of the v0.0.4 binary.

## Run the comparison

On M5s, use the existing release comparison driver for the fixed 48 kHz,
128-frame baseline. Use official component state and the converted port
preset for the same rig. Run both against themselves before interpreting
A/B differences. Record the host, loaded bundle digests and fixture hashes.

```sh
python3 native/tools/compare-vst3-releases.py \
  "$HOST" "$UPSTREAM_VST3" "$PORT_VST3" "$UPSTREAM_STATE" "$PORT_PRESET" \
  "$INPUT_WAV" "$FRESH_OUTPUT_DIR"
```

Keep the existing −95 dBFS peak threshold for the matched fixture. Include the
full IR tail in the input and output window. For 44.1/96 kHz, odd and changing
callback sizes, editor open/closed, and instance capacity, use the corresponding
DAW checks and record the actual host trace and buffer sequence. The fixed-block
driver alone does not exercise those cases. Keep M5 host acceptance and M5s
timing separate. Publish per-run results and failures alongside favorable cases.

The fresh v0.0.4 comparison and DAW listening checks are pending. This page
records the test procedure and prior context.
