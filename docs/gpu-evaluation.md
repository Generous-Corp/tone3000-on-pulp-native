# TONE3000 GPU evaluation

> **Evidence boundary.** The numeric rows below are prepared diagnostic results from a held-SDK or synthetic host run. They are not v0.0.4 release evidence, do not establish A2 realtime support, and do not represent live Logic, REAPER, or Pro Tools verification.

The v0.0.4 matrix compares CPU and GPU inside the Pulp port. The existing
[benchmark record](benchmarks.md) also contains earlier tests against official
TONE3000 v0.0.14, including a shared A2 Lite and cabinet fixture. A fresh
comparison against the current official release remains to be run.

## Historical prepared diagnostic results

The Pulp VST3 host loaded a prepared bundle on M5. Each trial used a Standard A1 WaveNet, a synthetic guitar-band input, a
short synthetic cabinet, 48 kHz, two seconds of paced callbacks, 500 ms of
settling, and 64 preroll callbacks. Four-instance trials processed independent
lanes serially in the host callback with different input gains. Each row ran
CPU, GPU, GPU, CPU. These are scheduled misses in a software host. DAW audio
device xruns are a separate measurement.

| Frames | Instances | p95 CPU / GPU (µs) | CPU misses | GPU misses | Worst aligned difference (dBFS) |
|---:|---:|---:|---:|---:|---:|
| 32 | 1 | 180 / 416 | 2, 10 | 95, 116 | −127.55 |
| 32 | 4 | 508 / 1258 | 24, 122 | 866, 1279 | −121.64 |
| 64 | 1 | 275 / 283 | 0, 1 | 0, 0 | −127.55 |
| 64 | 4 | 777 / 1393 | 2, 41 | 714, 627 | −121.64 |
| 128 | 1 | 517 / 614 | 0, 0 | 1, 0 | −127.55 |
| 128 | 4 | 2242 / 1292 | 22, 3 | 0, 0 | −121.64 |

The p95 columns are medians of two per-run values. GPU reported 384 samples of
latency and used more total process CPU in every row. Four instances at 128
frames merit a longer real-DAW test. The smaller-buffer four-instance results
show a regression that must stay visible alongside any favorable result.

## Comparisons to ship with the evaluation

| Comparison | Fixture | What it establishes |
|---|---|---|
| Official VST3 vs Pulp VST3, CPU | Same supported A2 capture plus cabinet, one and four instances | Apples-to-apples tone match and callback headroom |
| Official VST3 vs Pulp VST3, IR only | Same short cabinet and long stereo IR, including full tail | Convolver behavior at small, variable and large callbacks |
| Pulp CPU vs independent GPU vs grouped GPU | Same Standard A1, dry and cabinet, one/four/eight instances | Where GPU is useful and what sharing changes |
| CPU vs GPU, real session | Fixed DI and preset in the same DAW and audio device configuration | Stable playback, device xruns and audible behavior |

Pin the current official release, candidate commit, installed binaries, input
and IR hashes, sample rate, block sequence, normalization, reported latency,
host and device. Run a same-build A/A control, then alternate the comparison
order. Publish per-run data and all predetermined cases. Include total CPU,
RSS, p95/p99/max callback duration, deadline misses, worst lateness and
stable instance count. Use a realistic stereo rig as a listening demo after
matching routing, level, phase and tail. Run it with the editor both open and
closed. Compare same-model lanes and distinct-model lanes separately.

For CPU/GPU on the same DSP contract, require the existing −95 dBFS peak
residual threshold on each aligned lane, with no silent or nonfinite output.
Include dry NAM, low and high input levels, cold start, delays, fallback,
preset reload and a full IR tail. Set equivalent upstream tolerances before
timing, accounting for intentional differences such as normalization or
resampling. Report measured differences even when timing is favorable.

To rerun the packaged port matrix, use the governed
`tone3000-render-model` build and an extracted VST3 bundle. Omit
`--cabinet` for raw NAM.

```sh
python3 native/tools/compare-hosted-gpu.py \
  "$RENDERER" "$PORT_VST3" "$A1_MODEL" "$STEREO_48K_INPUT" "$FRESH_OUTPUT_DIR" \
  --cabinet "$CABINET"
```

For a matched official-versus-port CPU run, use the existing
[release comparison driver](benchmarks.md#repeat-a-cpu-factory-comparison-for-a-new-release).

### Raw NAM repeat

With the cabinet removed, all six cells passed the aligned audio gate. Worst
peak residuals were −107.23 dBFS across the single-instance cells and
−101.31 dBFS across the four-instance cells. Four instances at 128 frames
missed 1 and 102 deadlines on CPU and 13 and 0 on GPU. This did not repeat
the cabinet case's zero-miss result in both GPU runs. The source was synthetic.
Keep the original guitar DI and a longer real DAW run in the qualification.

## Cross-machine replay checklist

1. Record machine model, macOS build, DAW version, audio device and backend,
   sample rate, block size and the version and SHA-256 of each installer.
   Use the same power mode for all runs, and record foreground workload and
   process architecture. Keep traced and untraced runs separate.
2. Supply the same stereo PCM input, NAM and IR bytes to every run. Save the
   driver command and its `inputs.json` digest receipt. The Standard A1
   starting fixture is [wavenet_a1_standard.nam at the pinned GPU NAM revision](https://github.com/danielraffel/pulp-gpu-nam/blob/4a3b12aeab7f51cd961d38a4de2af68ad83d2a70/src/models/wavenet_a1_standard.nam).
3. Keep `summary.json`, per-run logs, timings, metrics and audio on every
   lane. Start with CPU/CPU to establish run-to-run noise for the new host.
   Verify the audio gate before reading performance. Compare deltas on
   that machine instead of treating M5 timings as universal.
4. Repeat the most useful cases in the target DAW. Record actual hardware
   buffer and xruns separately from the paced software-host deadlines.
   Use different parameters in the lanes and confirm that automation,
   bypass, sleep and model replacement preserve independent output.
