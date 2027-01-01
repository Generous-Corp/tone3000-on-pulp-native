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

The p95 columns are medians of two per-run values. The GPU-requested runs
reported 384 samples of latency and used more total process CPU in every row.
The earlier runner could prepare three extra headless processors alongside
four VST3 slots. Repeat the four-instance measurements with a recorded count
of four VST3 slots and zero headless hosts before drawing performance conclusions.
Keep the smaller-buffer regressions visible in the historical record.

## When the GPU earns a recommendation

The existence of a GPU path is not a performance result. The report may
recommend GPU for a workload only when the same build, model, input, host,
sample rate and callback sequence have a passing CPU baseline and a passing
GPU run. A passing run has the required audio residual, no silent or nonfinite
samples, no unreported fallback, and no deadline miss or device xrun.

For each instance count, report the total process CPU, GPU execution time,
resident memory, callback p95 and p99, worst lateness, reported latency and
stable run duration. Repeat one, four and eight instances with the same model
and with distinct models. Include the cost of model load and teardown in a
separate cold-start table. Do not average away a failed lane or replace a
failed run with a favorable retry.

The useful-GPU claim is a workload-specific comparison. It requires lower
aggregate CPU or higher stable instance capacity at the same audio result and
latency budget. If GPU uses more CPU, adds latency, misses deadlines or needs
fallback in a case where CPU passes, mark that case **GPU not useful**. If the
GPU only wins at a larger callback, state that limit beside the result. A
shared model or grouped submission may be credited only when the receipt shows
the number of plugin instances, the number of model loads and the per-lane
audio checks.

The summary must list the passing cases, the rejected cases and the reason for
each rejection. A synthetic host run can select cases for follow-up, but it
cannot support a realtime claim. A2 GPU remains unclaimed until the admitted
provider, calibration, timing and live-host gates are all satisfied.

## How to state the result

Use a decision row for every measured workload. The row must say **GPU useful**,
**GPU not useful**, or **inconclusive**, followed by the limiting evidence. Do
not turn a lower callback p95 into a general GPU recommendation. Callback
headroom, total process CPU, memory, added latency, deadline misses, fallback
count and audio residual answer different questions.

The current historical evidence illustrates the distinction. The private A1
four-lane paced matrix showed much lower callback p95 in GPU mode at 48 kHz and
128 frames, with zero substitutions in that run, but it did not record an
aggregate process-CPU comparison. It therefore supports **inconclusive for
overall realtime efficiency**, while supporting a narrower statement about
audio-thread headroom. The earlier independent-session scaling sweep reached
64 lanes without GPU substitutions but missed the realtime budget and used
more process CPU and memory. That case is **GPU not useful for that live
workload**. A grouped offline A1 reamp prototype cut batch wall time on its
synthetic fixture, while a real guitar-DI follow-up failed the per-sample
residual gate. The former is **promising offline evidence**, and the latter is
**rejected pending numerical repair**. Neither result qualifies A2 or a DAW.

For shared-model claims, include `model_load_count`, `instance_count`, and a
per-lane audio result in the receipt. If each plugin owns an independent GPU
session, say so explicitly. “Several plugins used the GPU” does not establish
that they shared one model or one submission. A future grouped provider earns a
positive result only when it beats the independent CPU and GPU controls on the
same host and preserves every lane's audio, timing, and recovery gates.

The headless matrix now records `render_process_cpu_us`,
`prerender_rss_bytes`, `postrender_rss_bytes`, and `process_peak_rss_bytes` for
every CPU and GPU trial, including each four-instance aggregate process. A
missing, malformed, negative, or non-integer field rejects the matrix before a
summary is written. These are process-level measurements. They do not imply
GPU execution time or model sharing.

### Current decision ledger

These rows make the present evidence easy to interpret. They are historical
diagnostics and inherit the evidence boundary at the top of this document.

| Workload | Observed comparison | Decision | Limitation |
|---|---|---|---|
| Four independent A1 realtime lanes, 48 kHz / 128 frames | Callback p95 was 879/1,009 µs CPU versus 23/26 µs GPU in the two paired runs, with zero GPU substitutions | Inconclusive for overall efficiency | Aggregate process CPU and memory were not captured in that matrix |
| Independent A1 sessions at 64 lanes | 6.57 s CPU versus 16.87 s GPU process CPU, 132 MiB versus 549 MiB RSS, and 750/750 late periods | GPU not useful at this measured scale | The serial headless host did not reach realtime in either mode |
| Grouped offline A1 reamp, 64 synthetic tracks | 2,146 ms CPU versus 1,198 ms grouped GPU end-to-end batch time, −105.60 dBFS peak residual | Promising offline evidence | No DAW callback or A2 qualification |
| Grouped GPU with real guitar-DI windows | 1,888 ms CPU versus 1,106 ms GPU setup/render/write, but −85.57 dBFS peak residual | Rejected pending numerical repair | Fails the −95 dBFS per-sample gate |

Do not collapse these rows into a single “GPU is faster” headline. The first
row concerns callback headroom, the second concerns a failed realtime scale,
and the last two concern offline throughput with different audio gates.

### Machine-readable decision output

`native/tools/compare-hosted-gpu.py` writes `summary.json` with
`schema_version: 2`. Every one/four-instance and 32/64/128-frame cell has a
`workload_verdict` object containing `decision`, exact reasons, median process
CPU and peak RSS for both modes, callback p95/p99/max values, latency delta, and
the duration represented by the fixture. The top-level `decision_counts` makes
it easy for a report or CI job to show how many cases were useful, rejected, or
inconclusive without interpreting a timing column by hand.

The driver emits **GPU useful** only when the aligned audio and A/A gates pass,
the CPU and GPU runtime gates pass without fallback, the GPU added latency is
within the 384-sample A1 contract, and aggregate process CPU is lower than the
CPU control. A lower callback p95 with higher aggregate process CPU is
**inconclusive**. When a completed cell is evaluated with a failed GPU runtime
gate, it is **GPU not useful** for that workload. Each result states that model
sharing is unmeasured and that the evidence is a paced-headless A1 diagnostic.
It never implies A2 support or live DAW performance. The runner accepts
optional renderer-provided GPU
execution time, but model-load count remains unmeasured. Captures without the
GPU timing field remain **inconclusive** until that instrumentation is
provided. A malformed or failed cell aborts the run without writing a summary,
preserving the fail-closed matrix gate. The
runner rejects missing, malformed, zero or negative process CPU/RSS metrics
before producing a verdict.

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

For one GPU-requested VST3 diagnostic trial on macOS, use a governed
`tone3000-render-model` build, an extracted VST3 bundle and a fresh directory.
Omit `--gpu on` for CPU and `--cabinet "$CABINET"` for raw NAM. Use a new
directory for each trial. Omit `--lane-output-prefix` and its value for one slot.

```sh
mkdir "$FRESH_OUTPUT_DIR" &&
env -u PULP_TRACE_PATH "$RENDERER" "$A1_MODEL" "$STEREO_48K_INPUT" \
  "$FRESH_OUTPUT_DIR/lane-1.wav" "$FRESH_OUTPUT_DIR/timings.ns" \
  --vst3 "$PORT_VST3" --cabinet "$CABINET" --gpu on --pace on \
  --instances 4 --lane-output-prefix "$FRESH_OUTPUT_DIR/lane" --block 128 \
  --settle-ms 500 --preroll 64 --metrics "$FRESH_OUTPUT_DIR/metrics.json" \
  --deadline-telemetry "$FRESH_OUTPUT_DIR/deadlines.ns" >"$FRESH_OUTPUT_DIR/render.log" 2>&1
```

Check `plugin_instance_count` and `headless_instance_count` in `metrics.json`.
The VST3 host reports latency and callback timing. It cannot prove internal GPU
delivery or fallback counts. Use the [headless matrix](gpu-host-matrix.md)
for that evidence. Its Python driver accepts the renderer, model, input and
output directory as its four positional arguments.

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
   command and SHA-256 digests of its inputs. The Standard A1
   starting fixture is [wavenet_a1_standard.nam at the pinned GPU NAM revision](https://github.com/danielraffel/pulp-gpu-nam/blob/4a3b12aeab7f51cd961d38a4de2af68ad83d2a70/src/models/wavenet_a1_standard.nam).
3. Keep per-run logs, timings, metrics, deadlines and audio on every
   lane. Start with CPU/CPU to establish run-to-run noise for the new host.
   Verify the audio gate before reading performance. Compare deltas on
   that machine instead of treating M5 timings as universal.
4. Repeat the most useful cases in the target DAW. Record actual hardware
   buffer and xruns separately from the paced software-host deadlines.
   Use different parameters in the lanes and confirm that automation,
   bypass, sleep and model replacement preserve independent output.
