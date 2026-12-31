# TONE3000 benchmarks

## 2026-12-30 signed v0.0.4 candidate against upstream v0.0.14

On the three A2 factory presets where both builds matched audio and met
every deadline with one instance, the signed v0.0.4 candidate used **28.8%
less render CPU** in the median paired comparison. Only Bogner Fullstack
and Matchless Crunch also passed with four instances in the primary batch.
At four instances, callback p95 fell 32.7% for Bogner and rose 0.8% for
Matchless.

**Four instances of Ampeg Bass Drive missed deadlines in both tests.** The port
missed eight scheduled deadlines on the first attempt. In a separate
lower-load repeat it missed three and overran one processing budget.
Upstream missed none in the repeat. These short headless VST3 tests on a
busy Apple M5 Max (18 cores, macOS 27.3 build 26C62, arm64) do not establish
sustained playback, DAW performance, editor speed or GPU delivery.

| Paced CPU workload | Presets passing both checks on both builds in the primary batch | Median process CPU change | Median callback p95 change |
| --- | --- | ---: | ---: |
| One instance | Bogner Fullstack, Matchless Crunch, Mesa Pitch Shift | 28.8% lower | 32.4% lower |
| Four instances, heavy load | Bogner Fullstack, Matchless Crunch | 24.8% lower | 15.9% lower |

For each preset, take the median of four runs per build, calculate
100 × (port − upstream) / upstream and take the median of the qualifying
percentages. With two presets this is their arithmetic mean.
The callback p95 uses inclusive interpolation within each
run. Each included preset passed −95 dBFS over every sample without shifting
or skipping startup. A late start can cause a scheduled deadline miss.
Overruns count callbacks whose processing alone exceeded 2.667 ms.
These counts overlap. Each preset had 3,000 callbacks per build per batch.

### Exclusions from the paced comparisons

Each pair shows **upstream → port**. A miss or overrun on either build
excludes that preset from the corresponding comparison. Four instances
also require a passing one-instance reference. Marshall Bluesbreaker met
every deadline with four instances, but upstream missed one deadline and
overran once with one instance. Both workloads are excluded for that preset.
The final three presets also failed audio parity. No offline, control or
repeat results enter either comparison.

| Preset | Excluded workload | Scheduled misses | Processing overruns |
| --- | --- | ---: | ---: |
| Ampeg Bass Drive | One instance | 1 → 0 | 0 → 0 |
| Ampeg Bass Drive | Four instances | 279 → 8 | 50 → 6 |
| Ampeg Bass Drive | Four-instance repeat | 0 → 3 | 0 → 1 |
| Marshall Bluesbreaker | One / four | 1 → 0 / 0 → 0 | 1 → 0 / 0 → 0 |
| Mesa Pitch Shift | Four instances | 4 → 0 | 1 → 0 |
| Dual Orange Merge | One / four | 0 → 0 / 5 → 13 | 0 → 0 / 2 → 2 |
| Stereo Crunch Verb | One / four | 0 → 0 / 9 → 33 | 0 → 0 / 1 → 13 |
| Stereo Fuzz | One / four | 83 → 145 / 0 → 1 | 6 → 4 / 0 → 0 |

### All five audio-matched presets, including deadline failures

| Preset | Peak difference (dBFS) | One instance CPU (ms) | Four instances CPU (ms) | One instance p95 (µs) | Four instances p95 (µs) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Ampeg Bass Drive | −110.13 | 239.94 → 170.89 | 926.55 → 597.65 | 480.84 → 374.47 | 1,780.25 → 1,157.58 |
| Bogner Fullstack | −110.11 | 128.63 → 91.54 | 416.20 → 277.22 | 211.73 → 143.21 | 641.43 → 431.96 |
| Marshall Bluesbreaker | −106.67 | 148.57 → 76.02 | 232.98 → 99.47 | 245.32 → 207.63 | 236.34 → 241.10 |
| Matchless Crunch | −102.64 | 82.35 → 82.16 | 195.95 → 164.02 | 118.43 → 139.03 | 328.42 → 331.04 |
| Mesa Pitch Shift | −106.86 | 87.63 → 51.42 | 327.74 → 142.78 | 131.01 → 83.36 | 528.14 → 272.09 |

Each pair runs from upstream to port. Both paced runs reported 768 samples
of latency for Mesa Pitch Shift and zero for the other presets. Peak audio
difference includes every sample without shifting or dropping startup. Each
build repeated its own WAV byte for byte. Matchless Crunch took longer at p95
in all three batches, including 121.24 → 123.08 µs offline. Marshall
Bluesbreaker also had a slightly higher p95 with four instances.

In the first Ampeg batch with four instances, one upstream callback
started 221.88 ms late. The separate Ampeg repeat ran at lower system
load (24.76 → 23.35). Render CPU was 831.91 → 569.94 ms and callback p95
was 1,481.82 → 1,010.51 µs. The port still missed deadlines.

**Supplemental command check.** After the primary batches, we repeated
the commands below with Bogner Fullstack. Both builds met every deadline
with one instance. At four instances the port missed one of 3,000 deadlines,
with a maximum start delay of 3.740 ms and completion lateness of 1.588 ms.
Upstream missed none. Neither build overran the processing budget. Both
matched their solo WAVs exactly and the cross-build peak was −110.11 dBFS.
The four-instance command returned 1 as intended. These 24 additional
renders are separate from the percentages and CSV. The four-instance
summary SHA-256 is `39d1a482bdd4970277a9453042042a2b1cf3768a24ba96320ec7d6b23c49f97a`.

The [per-run CSV](release-evidence/v004-factory-cpu.csv) includes all 192
primary renders and the eight Ampeg repeat renders, including slower runs,
mismatched stereo presets and first loads. Each row includes SHA-256 digests
for the WAV and raw callback timings. Pairwise audio columns describe
the entire preset comparison. Blank latency and scheduled-miss fields
mean the renderer was offline.
CPU and RSS include the host. Four-slot process CPU includes the
host’s sample comparisons after each callback. Callback timings exclude
those comparisons. Load measures instantiation of the first slot,
excluding state restore. Initial offline loads were 689.025 → 343.808 ms.
One-minute system load sampled at each preset boundary ranged from
22.19–28.24 offline, 17.99–38.77 paced with one instance and
28.19–118.77 paced with four. Treat small differences as inconclusive.

Each preset ran twice in upstream/port/port/upstream order, each time in
fresh processes with closed editors. Each render used 850 ms to settle,
64 silent preroll blocks, then 96,000 stereo frames at 48 kHz in 128-frame
blocks. In the four-instance run, each slot processed the same input
serially in each callback. The renderer compared the extra slots with
the first after timing.
Dumble Spread was excluded because Wobble modulates it independently.

### Where the routing differs

Dual Orange Merge, Stereo Crunch Verb and Stereo Fuzz each use one shared
amp head before the signal splits. On those presets
[upstream selects the left input](https://github.com/tone-3000/tone3000-plugin/blob/39e00606870ef0532c8020a029fde9e1d922106f/plugin/include/Processor.h#L1113-L1122).
[The port averages left and right](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/ddde6fd3e75fee6523d4854cf436ae772aa7c78a/native/src/Processor.hpp#L596-L601),
just as it did in [v0.0.3](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/50bc021bc25b8461c84fa4c5fc9e2536145d7bda/native/src/Processor.hpp#L440-L445).
A guitar duplicated across both inputs therefore reaches the same amp in both
products. A second take on the right changes what the port sends to the amp.

The table shows offline peak differences in dBFS. L and R are the two
generated channels below. M is their average. The controls used a separate
ABBA round per preset and input. The port produced byte-identical WAVs
with (L,R), (R,L) and (M,M). Upstream produced byte-identical WAVs with
(L,R) and (L,L). All three rigs stay out of the speed comparison.

A separate one-round (M,M) control with one and four paced instances
gave the same residuals as the last column. No single-slot callbacks
missed a deadline on either product in this control. At four slots the
port had 8, 1 and 1 scheduled misses respectively, with 4 processing
overruns on Dual Orange Merge. Upstream had zero misses or overruns.
These control runs stay separate from the primary timings.

| Preset | Original L,R | Swapped R,L | Correlated L,L/2 | Dual mono L,L | Dual mono M,M |
| --- | ---: | ---: | ---: | ---: | ---: |
| Dual Orange Merge | −14.19 | −15.98 | −22.00 | −105.31 | −111.05 |
| Stereo Crunch Verb | −9.32 | −9.80 | −22.20 | −97.79 | −100.15 |
| Stereo Fuzz | −5.31 | −4.80 | −20.82 | −102.99 | −102.52 |

### Reproduce the signed VST3 comparison

Both packages passed Apple's signature and notarization checks. The VST3
bundles were extracted directly with `pkgutil --expand-full` and passed
`codesign --verify --deep --strict`. The port used [Pulp 1.321.0 and
Vellum 0.2.13](gpu-release-goal-status.md#2026-12-30-corrected-v004-package-handoff).
The arm64 renderer was built from
[the harness source](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/45bf2df4fad04abbdfe1645c565ace2214017be1)
with AppleClang 21.0.0.21000503. The original
[measurement driver](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/b89d19a3f23b77012bbb7877e2d576e09167bded/native/tools/compare-vst3-releases.py)
stored deadline counts separately. We recalculated the audio and deadline
checks from those captures for both tables. Every extra slot matched the
first exactly and every primary WAV matched its one-instance counterpart.
The [Ampeg repeat](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/179f240da5e1c381c6a06ccb4f2bc17bebcd9e69)
predates the requirement for a passing solo reference and remains diagnostic.

The [current driver](../native/tools/compare-vst3-releases.py) checks the
converted CPU preset before rendering. Create a passing offline reference
first. Every paced run requires the same bundle hashes, exact input paths and
input hashes, compatible settings, and byte-identical WAVs for each build.
A run also requires an exact integer VST3 instance count in its metrics
receipt, including one instance for offline renders. The driver checks every
callback timing sidecar against the renderer's frame-sized processing budget,
including a partial final callback, and rejects a logged overrun count that
does not match. Reference summaries are revalidated from their per-run
metrics, timing sidecars and paced logs, so their stored deadline totals and
`deadlines_passed` value cannot authorize a four-slot run by themselves.
A paced run returns exit status 1 if either `audio_passed` or
`deadlines_passed` is false in `summary.json`. The four-slot command also
requires a passing one-slot paced reference. Older references need a fresh
run.

| Input | SHA-256 |
| --- | --- |
| [Upstream v0.0.14](https://github.com/tone-3000/tone3000-plugin/releases/tag/v0.0.14) installer · [source](https://github.com/tone-3000/tone3000-plugin/commit/39e00606870ef0532c8020a029fde9e1d922106f) | `803cbf97d9aca03a72e710a9a0836678328a4d048c5acd7d04585ccf1ea22cf0` |
| [Port v0.0.4 candidate](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/ddde6fd3e75fee6523d4854cf436ae772aa7c78a) installer | `b3621b8f67873eb8407c5ae2ed6b4aabba7a09a2590efd3f1b9805bf59a977ae` |
| Upstream VST3 executable | `9060886ed9d84d6da570ddf1a523df41d39cc63a1d13c4042cac07dcba673d32` |
| Port VST3 executable | `c3a08f1385ab6fbbd4b625be9c4e77fc88079c6f1887b1acf37e1885d9fdd814` |
| Renderer | `8f4744e028c2091905d9d1221f7a5e89e1bfe5f6595fee28dd4f2e0148a5b10c` |
| Stereo signal | `1882b7260ca4f87357cde3fd2699d41baa360675f5fdef6b894d19e32e64353e` |
| Per-run CSV | `ea1271700553d03f0487401ca3e9d1ba5d8ce1afa5709db735add3a0d31b1609` |
| Factory file digest list | `975e4b77716f06e842f96b00e43ff41f457fd523a70bd51dbe74bf88cc6dd010` |

To repeat one preset, set `UPSTREAM_VST3` and `PORT_VST3` to the extracted
bundles. Set `PULP_SOURCE` and `PULP_SDK` as in the
[build instructions](../README.md#build-on-macos-arm64). Run from this
repository in Bash. Use the names in the results table for other presets.
Compare the two conversion receipts against the [fixture SHA-256 digests](release-evidence/v004-factory-files.sha256).
The primary measurement used a separate batch per mode, with presets
in alphabetical order within each batch.

The example below reproduces v0.0.4. For the updated stereo routing in
v0.0.5, omit `--legacy-branch-input` and use the
[updated fixture digests](release-evidence/v005-factory-files.sha256).
The comparison checks the conversion against the port VST3 version.
Only Dual Orange Merge, Stereo Crunch Verb and Stereo Fuzz change. Their
new conversions select the left input before branching. Run paced comparisons
at normal priority. On macOS, `nohup` can give the renderer a nice value of
5, which invalidates the timing check.

```bash
set -e
cmake -S native -B build-compare -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=13.4 \
  -DPulp_DIR="$PULP_SDK/lib/cmake/Pulp" -DT3K_FORMAT_TEST_ONLY=ON -DT3K_REQUIRE_A2_PROVIDER=ON
"$PULP_SOURCE/tools/ci/governed-build.sh" cmake --build build-compare --target tone3000-render-model
work=$(mktemp -d)
rig='Bogner Fullstack'
revision=39e00606870ef0532c8020a029fde9e1d922106f
base="https://raw.githubusercontent.com/tone-3000/tone3000-plugin/$revision/resources/factory-presets"
curl -fsSL "$base/${rig// /%20}.t3kpreset" -o "$work/rig.t3kpreset"
python3 -B tools/inspect_upstream_preset.py "$work/rig.t3kpreset" --upstream-vst3-state "$work/rig.state"
python3 -B tools/inspect_upstream_preset.py "$work/rig.t3kpreset" --legacy-branch-input --output "$work/rig.tonepreset"
PYTHONPATH=native/tools python3 -B - "$work/input.wav" <<'PY'
from pathlib import Path
import sys
from benchmark_checks import write_wav
write_wav(Path(sys.argv[1]), (((i%257-128)*18/32768, (i%113-56)*46/32768) for i in range(96000)))
PY
status=0
if ! python3 -B native/tools/compare-vst3-releases.py build-compare/tone3000-render-model \
  "$UPSTREAM_VST3" "$PORT_VST3" "$work/rig.state" "$work/rig.tonepreset" \
  "$work/input.wav" "$work/offline"
then
  status=1
fi
if test "$status" = 0 && ! python3 -B native/tools/compare-vst3-releases.py \
  build-compare/tone3000-render-model "$UPSTREAM_VST3" "$PORT_VST3" \
  "$work/rig.state" "$work/rig.tonepreset" "$work/input.wav" "$work/1" \
  --paced-instances 1 --offline-reference "$work/offline"
then
  status=1
fi
if test "$status" = 0 && ! python3 -B native/tools/compare-vst3-releases.py \
  build-compare/tone3000-render-model "$UPSTREAM_VST3" "$PORT_VST3" \
  "$work/rig.state" "$work/rig.tonepreset" "$work/input.wav" "$work/4" \
  --paced-instances 4 --offline-reference "$work/offline" \
  --single-reference "$work/1"
then
  status=1
fi
echo "Results in $work"
test "$status" = 0
```

## Repeat for each release

Pair the latest official [TONE3000 release](https://github.com/tone-3000/tone3000-plugin/releases/latest)
with the exact installer from the latest [port release](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases).
Add a dated comparison here with both tags, source revisions, installer
SHA-256 digests, platform and architecture, SDK versions, and harness revision.
Label any prepublication test by its commit and package digest.

1. Extract both installers and run their VST3 bundles in fresh host processes
   on the same machine. Keep the host, OS, sample rate, block size, processing
   mode, channel layout, input, models, gain, and restored settings fixed.
   Use the shared A2 NAM and IR fixtures below and record input asset digests.
2. Alternate upstream/port/port/upstream for at least two rounds. Save every
   timing and render receipt. Report callback median and p95, process CPU,
   peak RSS, instantiation time, host-reported latency, and the aligned audio
   difference. Retain first runs and show the spread when cold startup varies.
3. Repeat with AUv2 for editor measurements. Use the same logical size and
   backing scale. Record first content, reopen time, frame errors, and memory.
   Verify the actual rendered dimensions before comparing a resize workload.
4. Use a separate paced A1 test for the port's CPU and GPU modes at one and
   eight instances. Report latency, deadlines, GPU delivery counts where the
   harness observes them, CPU fallback counts, CPU time, and memory.
   Keep provider tracing separate from the exact release timings.

Publish the fixture identities, commands, and measurements together. Include
regressions and unsupported comparisons in the release entry.

## 2026-12-22 Apple Silicon AUv2 startup

This prepublication test compares the released upstream v0.0.14 AU with the signed
port installer built from `f6cfc1edd6d39c73aaa24be3dc02e34325752528` using Pulp
v1.305.1 and Vellum 0.2.8. Both ran natively on an M5 Ultra with macOS 27.3.
The Pulp editor probe ran each AU in a fresh process with its default empty rig,
48 kHz audio, 128-frame callbacks, and a 1024 × 614 editor at 2× backing scale.
Each column reports four runs across two upstream/port/port/upstream rounds.

| Metric | Upstream median (range) | Port median (range) |
| --- | ---: | ---: |
| Plugin instantiation | 14.69 ms (12.69–41.75) | 7.86 ms (7.44–8.06) |
| Editor first content | 150.48 ms (74.57–185.51) | 42.63 ms (39.91–46.16) |
| Peak host RSS | 103.50 MiB (102.56–104.23) | 100.01 MiB (98.70–105.13) |

Both builds restored state and had zero render errors and zero over-budget
audio blocks. The first-content measurement uses the offscreen host's Metal
observation. Native window presentation, live resize, and loaded rigs require
separate measurements.

- Upstream installer SHA-256 `803cbf97d9aca03a72e710a9a0836678328a4d048c5acd7d04585ccf1ea22cf0`
- Port installer SHA-256 `10a5227da1a096a2d5a091805e2d6c3342786328743710ae6ea880d93b1a6870`
- Probe executable SHA-256 `935dedbc0dc74cf7a885567efa14cbb1aea3bf1f3e71f830834ab16bd03cf24e`

Extract each installer and set `UPSTREAM_AU` and `PORT_AU` to the resulting
component paths. Set `PROBE` to the built `pulp-editor-ab-probe` executable.
Run the following from a scratch directory and keep the eight JSON receipts.

```sh
cat > actions.txt <<'EOF'
label idle_main
idle 350
label reopen
reopen 2 250
EOF
i=0
for bundle in "$UPSTREAM_AU" "$PORT_AU" "$PORT_AU" "$UPSTREAM_AU" \
              "$UPSTREAM_AU" "$PORT_AU" "$PORT_AU" "$UPSTREAM_AU"; do
  i=$((i + 1))
  "$PROBE" --format au --plugin "$bundle" --scale 2 --script actions.txt \
    --out "run-$i.json" --block 128 --rate 48000 || exit 1
done
```

## Released upstream VST3 and the Vellum port

The upstream v0.0.14 VST3 and the port at revision `7c8bd2c6f65f4d61c21dc8758e74a964ea37d9c5` ran in the same offline Pulp v1.301.0 host on Apple M5 Ultra. The port used AppleClang 21.0.0.21000503 in Release mode. Each fixture used the same A2 Lite NAM, mono IR, and five seconds of stereo input at 48 kHz with 128-frame callbacks. The editor was closed. Each result is the median of twelve runs per build in six upstream/port/port/upstream rounds. CPU and RSS include the host.

| Fixture | Build | Callback median | Callback p95 | Process CPU | RSS | Plugin load |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 44.1 kHz, 80 ms cabinet | Upstream | 18.23 µs | 19.73 µs | 34.51 ms | 62.66 MiB | 13.09 ms |
| 44.1 kHz, 80 ms cabinet | Port | 9.46 µs | 10.56 µs | 18.04 ms | 25.07 MiB | 1.17 ms |
| 44.1 kHz, 1.17 s reverb | Upstream | 16.92 µs | 91.58 µs | 53.87 ms | 103.29 MiB | 14.22 ms |
| 44.1 kHz, 1.17 s reverb | Port | 9.15 µs | 25.40 µs | 19.75 ms | 28.59 MiB | 1.24 ms |

The peak audio differences were −115.47 dBFS and −101.19 dBFS respectively. Plugin load measures instantiation. First editor content and live resize require a separate host capture.

For a repeat with your own fixtures, load the same A2 capture and IR in both builds. Use a raw upstream VST3 component state containing that rig for `UPSTREAM_STATE`. Set `UPSTREAM` and `PORT` to the plugin bundles and `HOST` to the built `tone3000-render-model` executable. Repeat these invocations in ABBA order under similar host load. Each invocation writes float32 audio, callback durations in nanoseconds, and process metrics. Restore settling and silent preroll occur before timing.

For an exact upstream-versus-port comparison, use the converted `.tonepreset`
and the `compare-vst3-releases.py` driver in the release procedure above. The
manual `--model` and `--cabinet` form below is a lower-level render example. It
does not prove that the port's controls and saved rig match the upstream state.

```sh
"$HOST" - "$INPUT" upstream.wav upstream.ns \
  --vst3 "$UPSTREAM" --state "$UPSTREAM_STATE" --block 128 \
  --settle-ms 500 --preroll 1024 --metrics upstream.json
"$HOST" "$MODEL" "$INPUT" port.wav port.ns \
  --vst3 "$PORT" --cabinet "$IR" --block 128 \
  --settle-ms 500 --preroll 1024 --metrics port.json
```

## WaveNet A1 on CPU and GPU

The port at revision `e657060f203f2473fb0053c99e60dd0f1b589f20` ran in the same Pulp host on the same machine. The fixture was the 16-channel [GPU NAM WaveNet A1 example](https://github.com/danielraffel/pulp-gpu-nam/blob/4a3b12aeab7f51cd961d38a4de2af68ad83d2a70/src/models/wavenet_a1_standard.nam), followed by the 1.17 s CPU reverb IR. Both modes ran paced at 48 kHz with 128-frame callbacks. Each row summarizes two runs in CPU/GPU/GPU/CPU order.

| Mode | Callback median | Callback p95 | Process CPU | RSS | Reported latency |
| --- | ---: | ---: | ---: | ---: | ---: |
| CPU | 175.29 µs | 232.71 µs | 360.76 ms | 27.80 MiB | 0 samples |
| GPU NAM | 197.42 µs | 251.08 µs | 919.62 ms | 50.83 MiB | 384 samples |

The hosted renders differed by −110.69 dBFS peak after alignment. A separate direct processor run delivered 1,873 GPU blocks with zero CPU fallback blocks and a −110.54 dBFS peak residual after alignment. GPU mode adds 8 ms at 48 kHz and retains CPU processing for deadline fallback. This fixture ran more efficiently in CPU mode. Upstream v0.0.14 rejects A1 imports, so the upstream comparison above uses A2, which runs on CPU in the port.

To reproduce the paced hosted comparison, select a compatible A1 model for `MODEL`. Use the same IR, input, and host settings in both runs.

```sh
"$HOST" "$MODEL" "$INPUT" cpu.wav cpu.ns --vst3 "$PORT" \
  --cabinet "$IR" --pace on --block 128 --settle-ms 500 --preroll 64 \
  --metrics cpu.json
"$HOST" "$MODEL" "$INPUT" gpu.wav gpu.ns --vst3 "$PORT" \
  --cabinet "$IR" --gpu on --pace on --block 128 --settle-ms 500 --preroll 64 \
  --metrics gpu.json
```

For GPU-delivery counters, repeat both modes without `--vst3`, `--settle-ms`, and `--preroll`. Save the GPU run's stdout and pass the two direct renders and GPU log to `native/tools/check-gpu-parity.py`. Compare the direct runs with each other because the hosted runs include preroll.

For a per-track parity check, render every instance with distinct gain
using `--lane-output-prefix`. The checker compares each aligned output
and uses the aggregate GPU and fallback counts. This headless test calls
instances in sequence on a simulated audio callback.

```sh
"$HOST" "$MODEL" "$INPUT" cpu.wav cpu.ns --pace on --block 128 \
  --instances 8 --lane-output-prefix cpu-lane --metrics cpu.json > cpu.log
"$HOST" "$MODEL" "$INPUT" gpu.wav gpu.ns --gpu on --pace on --block 128 \
  --instances 8 --lane-output-prefix gpu-lane --metrics gpu.json > gpu.log
python3 native/tools/check-gpu-parity.py cpu.wav gpu.wav gpu.log \
  --lanes cpu-lane gpu-lane
```

### A1 emergency CPU recovery

Run `tone3000-check-rig-state --verify-gpu-double-miss "$MODEL"` on a
hardware GPU with the Standard A1 fixture above. This intentionally holds
both workers. A missing result counts as a dropout immediately, even if the
plug-in conceals it. One dropout in any instance fails the GPU run.
`fallback_blocks` counts actual CPU shadow substitutions. Failed receipts
also show `dropout_blocks` and completed `protected_cpu_blocks`. A partial
reserve block counts only after all 128 samples have been rendered.

Each prepared GPU stage has an independent, prewarmed CPU model that stays
idle during normal playback. The first double miss stops new GPU submissions
across that plug-in instance. The affected stage renders the due input on CPU
as the host consumes it. Each sibling switches on its next due model block.
Each stage processes at most the current slice's input frame count on the
reserve, splitting at 128-frame boundaries without replaying prior inputs.
This bounds the work in frames. Callback deadlines require separate testing.
An earlier serial stage may have rendered up to 256 frames ahead and have
another 128 frames queued. Already playing stages therefore switch within
384 frames at 48 kHz. Stages still starting up retain their usual padding.
The delay stays at 384 frames per GPU stage, including the dry mix.

The reserve lacks the stalled worker's recent input history. A one-block
fade from the last live sample softens the transition. Its output can differ
from an uninterrupted CPU model while that history fills. The test measures
the join, the largest transient error and the return to the full-history
reference. Rig edits and saved-state restores preserve the CPU switch until
the host next prepares audio. This diagnostic cannot qualify GPU delivery.

Each protected A1 replacement skips provider setup and keeps its 384-sample
delay on an independent CPU reserve. During startup the processor may still
emit the output filter’s decaying tail. The test checks for any new signal
during that delay. The next host prepare clears protection and retries GPU setup.

### Independent scaling benchmark

GPU Audio’s ADC24 NAM presentation reports roughly 2.4× real-time throughput for 64 tracks at 128 samples per buffer on an Apple M2 Max. This chart measures throughput in GPU Audio’s scheduler. The public plugin source is a candidate for a future same-host A/B. It has no release binaries on GitHub, and its documented build refers to an Artifactory dependency. [GPU Audio plugin source](https://github.com/gpuaudio/nam_plugin/tree/e908af61a33eba8d908c6e02bd063c1b690ed6ab) [GPU Audio’s NAM presentation, slides 24–28](https://github.com/gpuaudio/gpuaudio-sdk/blob/main/Guides/NeuralAmpModeler.pdf)

The local port ran 96,000 samples at 48 kHz with 128-frame callbacks on M5 Ultra using the 16-channel A1 model and no IR. The headless host calls its plugin instances serially within each paced period. The port gives each instance its own GPU session and keeps its CPU fallback processing active. This sweep was one run per cell. The 750 periods each had a 2.67 ms processing budget.

| Instances | CPU callback p95 | GPU callback p95 | CPU / GPU over-budget periods | GPU fallback blocks |
| ---: | ---: | ---: | ---: | ---: |
| 8 | 1.49 ms | 1.24 ms | 0 / 0 | 0 |
| 16 | 2.56 ms | 2.66 ms | 20 / 37 | 0 |
| 32 | 4.59 ms | 4.77 ms | 750 / 750 | 0 |
| 64 | 9.32 ms | 9.89 ms | 750 / 750 | 0 |

At 64 instances, CPU mode used 6.57 s process CPU and 132 MiB RSS. GPU mode used 16.87 s process CPU and 549 MiB RSS, delivered 47,872 blocks, and added 384 samples of latency per instance. The first track’s aligned output matched to −104.83 dBFS peak at all five instance counts. GPU block delivery and host callback deadlines measure different parts of the system. The 64-instance run did not reach real time.

To repeat this experiment, pass `--instances` to the headless renderer at both settings. The output WAV contains the first track. Timing and process metrics cover all instances.

```sh
"$HOST" "$MODEL" "$INPUT" cpu64.wav cpu64.ns \
  --instances 64 --pace on --block 128 --metrics cpu64.json
"$HOST" "$MODEL" "$INPUT" gpu64.wav gpu64.ns \
  --instances 64 --pace on --gpu on --block 128 --metrics gpu64.json
```

### Grouped compute on the current SDK

The released Pulp v1.301.2 SDK pins Vellum v0.2.8 with Skia m158 and Dawn revision `1716e88cc9e58398fab5d4473f7f2e858667b677`. Its low-level GPU compute API can group same-shape WaveNet instances in shared buffers and dispatch the whole group per pass. The plugin-facing realtime session still accepts one causal stream.

The Pulp scaling probe tested the same 16-channel A1 model at 64 streams, 48 kHz, and 128 samples on M5 Ultra. Across four unpaced group runs, average wall time per period ranged from 0.56 to 0.82 ms (3.25–4.76× real-time compute throughput). The slowest p99 was 1.17 ms, with zero periods above 2.67 ms, and the worst checked residual was −124.1 dB relative to reference energy over a limited interval on selected streams. Ordinary timing excludes periodic timestamp-query samples. The separate one-submit batch path, which still encodes each model’s passes independently, took 15.18 ms mean in its 64-stream run. The grouped numbers exclude live callback admission, fallback work, and editor GPU activity.

The Vellum and Pulp routing check assigns the GPU runtime interface to Vellum and the realtime WaveNet session to Pulp. The next integration step is a shared provider that admits compatible streams to a group off the audio thread. It needs independent causal history and output sequencing for every stream. Tests should cover mixed group membership, stream reconfiguration, expired input, device loss, and editor GPU load.

The current fallback runs each CPU model continuously. Grouping reduces GPU submission overhead, but that CPU workload is still in the callback budget. Any replacement must preserve correctly aligned audio on a missed GPU deadline. At 48 kHz and 128 frames, a deliberate burst on Pulp v1.301.2 forced 30 CPU fallbacks alongside 718 GPU deliveries. The output stayed aligned at 384 samples and matched the CPU render to −104.83 dBFS peak. Keep this check alongside the 64-stream deadline test when comparing a new scheduler.

In the latest-SDK port run, the existing independent sessions delivered 47,872 GPU blocks. The mean combined callback was 9.62 ms and all 750 periods exceeded budget. Compare the shared provider against that paced result, then against GPU Audio’s plugin using the same model, track count, and local host.

The GPU NAM project also measured its three-channel WaveNet A1 example at 10.4 µs per CPU callback and 21.3 µs per GPU callback at 128 frames on M5 Max. A paced local check with the same model on M5 Ultra measured 14.96 µs CPU and 19.71 µs GPU median callbacks, with 1,873 GPU deliveries, zero fallbacks, and a −135.51 dBFS aligned peak residual. These harnesses and machines differ. Both ran this small capture faster on CPU. [GPU NAM benchmark receipt](https://github.com/danielraffel/pulp-gpu-nam/blob/main/src/docs/macos-gpu-benchmark-20261217.md)

The nine factory presets in upstream v0.0.14 contain 21 active A2 models across their serial and parallel lanes. The port’s GPU path supports compatible A1 WaveNet captures. A factory-preset GPU comparison therefore needs A2 inference support in addition to the remaining preset-conversion work. [Upstream factory presets](https://github.com/tone-3000/tone3000-plugin/tree/v0.0.14/resources/factory-presets)

### Grouped A1 with CPU recovery on separate workers

On M5 Ultra, a fixed-group prototype using Pulp v1.301.2 and Vellum v0.2.8
processed the Standard A1 WaveNet with 16 or 32 independent inputs. One GPU
worker dispatched each group, and four CPU workers kept a separate NAM history
for each stream. The producer checked for ready output without waiting, three
128-sample periods after input release at 48 kHz. Each run had 1,125 measured
periods. A deliberate 15 ms GPU-worker stall tested recovery.

| A1 tracks | Steady GPU misses | Forced GPU misses | Recovered periods | Missing output |
| ---: | ---: | ---: | ---: | ---: |
| 16 | 0, 0 | 5, 6 | 5, 6 | 0, 0 |
| 32 | 0, 0 | 7, 7 | 7, 7 | 0, 0 |

The table counts observations by the paced producer. One 32-track stall run
had eight GPU completions past the nominal schedule, seven of which were
still late when the producer checked. The selected outputs across all tracks
matched the independent reference within −107.90 dBFS peak over 148,096
frames per track. At 32 tracks the four CPU workers together used 6.18–6.35
seconds of CPU time during each three-second run.

A separate CPU/grouped/grouped/CPU round at 32 tracks used the same four CPU
workers with a one-second measurement window and the same three-block output
deadline. All 375 output periods were ready in each run. The numerical
comparison excludes the warmup so the CPU model's prewarm and the GPU's
initial history have time to converge. The worst grouped residual was
−111.32 dBFS peak across all 32 measured streams. This load did not establish
a steady-state deadline advantage over the parallel CPU renderer.

A separate diagnostic stalled one CPU worker for 15 ms with the same
32-track schedule. With CPU processing alone, nine output periods were
unavailable when checked. With grouped GPU processing, the CPU shadow
was late for 12 periods and the GPU still supplied every period. The grouped
run's aligned output matched the reference to −111.32 dBFS peak. The
CPU-only run's numerical check scores eventual output and excludes the
delivery gaps. This is a fault injection test. It shows what independent
GPU and CPU scheduling can cover, while the ordinary DAW load and the
frequency of comparable CPU stalls remain unmeasured. Local logs and the
diagnostic source are under
`build-sdk-1.302.0/local-arm64-b21c1a6/grouped-use-case/cpu-control`.

The prototype uses a fixed group and prerecorded buffers. It has no dynamic
admission, DAW integration, or editor GPU load. The next live comparison
uses 16 and 32 independent guitar tracks with contention on the same machine.
For an offline experiment, batch independent stem renders and retry a failed
batch on CPU. Compare complete render wall time and output against the
parallel CPU path.

The cross-track aggregation is also documented in GPU Audio's host scheduler.
Its FIR example uses uniform partitioned overlap-save and processes FFTs
on the GPU. A batch of independent IR lanes gives a better like-for-like
test of that design than extrapolating from one long IR.
[GPU Audio SDK architecture and FIR example](https://github.com/gpuaudio/gpuaudio-sdk/blob/4cde62009594e0f4f1db712d27be4fea8b0d06c8/README.md)

### Offline batch reamping prototype

On M5 Ultra with Pulp v1.302.0 and Vellum v0.2.8, grouped GPU WaveNet
rendered the Standard A1 capture on 64 distinct generated mono inputs.
Each track had 400,384 samples at 48 kHz, including 16,384 warmup samples.
The GPU path processed all tracks as a group in 512-sample blocks. The
parallel CPU path used the port's NAM Core model and assigned complete
tracks to 24 workers. Both wrote identical-size planar float32 outputs.
Tests ran in CPU/GPU/GPU/CPU order.

| Mode | Render wall time | Per-batch setup, render, and output write |
| --- | ---: | ---: |
| CPU, 24 workers | 1,864 ms | 2,146 ms |
| Grouped GPU | 1,047 ms | 1,198 ms |

Values are medians of two runs per mode. Per-batch setup includes model or
group preparation and input buffers. Measurements exclude the initial
device availability check, model descriptor parsing, WAV decoding and any
DAW work. Both CPU renders matched byte for byte. Both GPU renders matched
the CPU reference within −105.60 dBFS peak across all 64 tracks, including
startup. Shorter CPU tuning runs at 8, 16 and 24 workers informed the
24-worker control. Local source, inputs and receipts are under
`build-sdk-1.302.0/local-arm64-b21c1a6/offline-reamp`.

In a separate 32-track check, a forced GPU failure after eight blocks
produced no partial output. Rerunning the batch on CPU yielded byte-identical
output to the CPU control. Offline batch reamping can use that retry policy
without maintaining a live CPU shadow. This diagnostic measures a batch
of compatible A1 captures. The released plugin does not yet use this
grouped path for DAW bounces or A2 presets.

### Real guitar DI batch with WAV decode and encode

A follow-up used the NeuralAmpModelerPlugin example guitar DI, a 16-second,
48 kHz mono 24-bit PCM WAV. We prepared 64 different 400,384-frame
windows from that one recording and wrote each to a separate input WAV.
Both modes opened and decoded every input, processed the Standard A1
capture at 512 frames per block, and wrote 64 independent float32 WAVs
using Pulp's audio-file APIs. The CPU path used 24 workers. The benchmark
ran two trials per mode in CPU/GPU/GPU/CPU order.
[Source fixture and repository license](https://github.com/sdatkinson/NeuralAmpModelerPlugin/tree/698c4e2f8ebb20da65229d3ebdcbd54efb4e6561)

| Mode | Render wall time | Setup, WAV decode, render, and WAV write |
| --- | ---: | ---: |
| CPU, 24 workers | 1,582 ms | 1,888 ms |
| Grouped GPU | 941 ms | 1,106 ms |

The CPU WAVs matched byte for byte. Both GPU trials had a worst peak
difference of −85.57 dBFS and an aggregate relative RMS difference of
−95.45 dB. They failed the existing −95 dBFS peak criterion. At the worst
sample, an independent double-precision WaveNet reference over a window
with 8,192 samples of preceding context was closer to the CPU output.
Over the subsequent 512 samples, peak deviations from that oracle were
−101.08 dBFS for CPU and −85.98 dBFS for grouped GPU. This window
identifies a numerical difference on the grouped path. It does not
identify the GPU operation responsible.

A separate run through the current independent-session port renderer used
the first DI window duplicated into stereo at 128-frame host callbacks.
After aligning the reported 384 samples, the GPU result differed from CPU
by −86.42 dBFS peak. The GPU delivered 3,126 blocks with zero fallbacks.
The current port therefore also missed the peak criterion on this input,
independently of grouped dispatch.

A shader isolation pass on the same released SDK constructed a one-channel
WaveNet whose output is exactly `tanh(input)` in real arithmetic. Against
a double-precision reference over 32,768 inputs from −15 to +15, the
WaveNet and dense GPU paths agreed and each had maximum absolute error
`1.79e-7`. That bounds the isolated activation result. It does not bound
error propagated through the full model.

Diagnostic overrides of the grouped WaveNet shader then rendered the
entire first DI stem. Zeroing the activation changed the output hash,
verifying that the overrides reached the active shader. Explicit fused
multiply-add and compensated summation trials produced byte-identical
WAVs to the released shader on this backend. Splitting the convolution
sum across two accumulators improved the peak residual to −88.63 dBFS.
An explicit exponential activation with a small-input polynomial yielded
−90.93 dBFS. Combining both yielded −91.38 dBFS. These trials still
missed the −95 dBFS criterion, and no shader override was adopted.
The diagnostic source, variants, and logs live alongside the batch receipt.

This trial measures offset windows of one guitar recording through the
same A1 capture. It does not cover 64 unrelated performances, varied
capture weights, or an exported DAW session. The two modes used the
same input files. The original fixture SHA-256 is
`0a9c16d66c095d730636c7a1a04273d23ef46b4372c3a1e5480898afb8c88c27`.
The local source, per-input digests, and trial receipts are under
`build-sdk-1.302.0/local-arm64-b21c1a6/offline-reamp/wav-batch`.

### Capture size and input level controls

We repeated the 64-stem run with two controls in CPU/GPU/GPU/CPU
order. The small A1 used the original DI windows. The Standard A1
used the same windows padded by 12 dB before either backend read them.
Process wall time includes device setup, WAV decode, render, and export.
Each row shows medians of two runs per mode. Both CPU runs for each
control matched byte for byte. We checked every sample of all 64 mono
WAVs in both GPU runs.

| Capture and input | CPU wall time | Grouped GPU wall time | Worst peak residual |
| --- | ---: | ---: | ---: |
| Small A1, original DI | 265 ms | 480 ms | −138.34 dBFS |
| Standard A1, DI padded by 12 dB | 1,880 ms | 1,140 ms | −87.46 dBFS |

The small capture passed the −95 dBFS criterion and finished sooner on
CPU. The Standard capture finished about 1.65× as fast on GPU and still
missed the criterion. These controls use the offline prototype, with the
24-worker CPU path and 512-frame blocks from the original DI experiment.
The local logs and all-lane residuals are in the `gain-sweep` directory
under the WAV batch receipt. [Pinned small and Standard A1 models](https://github.com/danielraffel/pulp-gpu-nam/tree/4a3b12aeab7f51cd961d38a4de2af68ad83d2a70/src/models)

### Offline block size sweep

We reran the unpadded Standard A1 DI batch at 128, 256 and 1,024 frames
per block. Each backend processed the same 400,384 frames per stem.
The order was CPU/GPU/GPU/CPU at each block size, with 24 CPU workers.
Times are median process wall times including setup and WAV I/O.

| Frames per block | CPU wall time | Grouped GPU wall time | Worst peak residual |
| ---: | ---: | ---: | ---: |
| 128 | 2.18 s | 2.10 s | −85.57 dBFS |
| 256 | 2.11 s | 1.65 s | −85.57 dBFS |
| 1,024 | 2.06 s | 1.09 s | −85.57 dBFS |

Both CPU runs matched byte for byte at each block size. Every GPU run
had the same worst residual magnitude on stem 1 across all 64 stems,
matching the earlier 512-frame test. Larger blocks improve throughput
for this offline experiment. The parity miss persists across all four
block sizes, so the next numerical investigation can hold block size
fixed. Logs and per-run residuals are in `block-sweep` under the WAV
batch receipt.

We also compared the first run for each backend across all four block
sizes. Every stem was byte-identical across block sizes within its backend.
Across the CPU/GPU pair, 79,479 of 25,624,576 samples (0.31%) exceeded the
peak threshold, with at least one such sample on every stem. The worst
sample was frame 146,526 (zero-based) on stem 1. These results rule out a
block-size-dependent discrepancy for this fixture and show that the miss
extends beyond the single largest residual. See `block-sweep/equivalence.json`
in the local receipt.

To check a repeat run from the offline probe, pass the CPU and GPU output
directories to the all-stem checker. It validates the format and frame count,
compares every sample in each numbered WAV and exits with status 1 if the
worst peak residual exceeds −95 dBFS. The `--report-only` option keeps that
residual informational.
Both modes exit with status 2 for invalid input, including a completely
silent reference or candidate track. A quiet tail with any nonzero sample
is valid.

```sh
python3 native/tools/check-reamp-parity.py "$CPU_OUT" "$GPU_OUT" \
  --tracks 64 --frames 400384
```

## IR workloads

The current GPU switch applies to NAM inference. Cabinet and reverb
convolution runs on CPU. The separate provider-enabled convolution harness
ran each IR in CPU/GPU/GPU/CPU order on M5 Ultra. These are medians of two
runs per mode. Process CPU excludes the separately measured tail drain.

| IR fixture | CPU / GPU callback median | CPU / GPU process CPU | CPU / GPU RSS |
| --- | ---: | ---: | ---: |
| 0.50 s cabinet | 35.52 / 22.46 µs | 73.73 / 969.13 ms | 15.09 / 58.55 MiB |
| 2.67 s stereo room | 51.83 / 72.42 µs | 98.96 / 1201.36 ms | 33.52 / 190.39 MiB |
| 8 s synthetic stereo | 57.79 / 236.08 µs | 104.80 / 2663.14 ms | 77.39 / 615.00 MiB |

GPU mode added 384 samples. The worst aligned peak residual among the
fixtures was −129.89 dBFS. The cabinet shortened the audio callback but
increased total process CPU and memory. Neither long IR gave an overall
GPU gain in this harness.

The current macOS build also passed a separate hosted restore check with
an A2 amp and the 7.64 s Black Lagoon WAV. Use the matching WAV identified
below and run:

```sh
tone3000-check-rig-state "$A2_AMP_NAM" "$BLACK_LAGOON_WAV" \
  "$CLAP_EXECUTABLE" "$VST3_BUNDLE" "$AU_EXECUTABLE"
```

Set `A2_AMP_NAM` to `test/files/a2-amp-test.nam` from the upstream
v0.0.14 reference checkout. CLAP reported the expected IR tail length. CLAP, VST3,
and AUv2 matched the restored internal reference sample for sample over
8,192 input frames and 366,848 silent-input frames at 48 kHz. The silent
interval covers the reported IR tail rounded up to a 128-frame block.
A short cabinet control also matched across all three formats, including
5,504 silent-input frames.

The [Black Lagoon reservoir IR](https://www.tone3000.com/tones/74633)
provides a real long-tail example. The upstream v0.0.14 Stereo Crunch Verb
preset embeds tone 74633, model 653271 as a 7.64 s stereo 44.1 kHz WAV
(SHA-256 `66a910c9d1321454fe1ad383915f6d7ddb9bb21c9bc6383bc30eae4891bfca18`).
With the same CPU/GPU/GPU/CPU test order, median process CPU was 130.55 ms
on CPU and 2,986.75 ms on GPU, excluding tail drain. Median callback time
was 74.40 µs and 244.79 µs respectively. GPU added 384 samples and
delivered 4,364 blocks per channel with two fallbacks per channel in
each run. Both aligned renders matched within −117.59 dBFS peak. A separate
four-second stack sample included setup and rendering. During rendering
the callback entered `GpuConvolver::prime_fallback`, while transport
workers entered Dawn queue submission and Metal command encoding.
An instrumented run using macOS thread accounting measured 387.86 ms
on the GPU run's callback thread and 2,596.31 ms across all other
threads during active input. The CPU run measured 142.67 ms on its
callback thread. A second GPU run with the diagnostic trace flags set
measured 392.74 ms on the callback thread and 2,708.18 ms elsewhere,
but the diagnostic provider SDK was built with `PULP_TRACING=OFF`,
so the runtime attachment could not produce a Perfetto file. A subsequent
local rebuild enabled `PULP_TRACING` alongside the experimental shared-I/O
convolver and exact provider proof. Across 874 sampled terminal events,
Perfetto recorded 0.035 ms p95 encoding, 0.140 ms p95 in the submit call,
and 2.095 ms p95 from submission to observed completion. The trace reported
no GPU-only elapsed time. The two lanes delivered 4,364 and 4,363 GPU blocks
with two and three fallbacks, respectively. After aligning by 384 samples,
the traced render matched the CPU reference to −117.59 dBFS peak over the
overlap and −118.92 dBFS peak after the four-second input ended. The
trace-off runs remain the performance baseline.

[Studio 3 Live Room](https://www.tone3000.com/tones/studio-3-live-room-99227) is a real stereo room candidate with a documented 17 ms pre-delay. [Tone Charm’s spring-style reverb](https://www.tone3000.com/tones/delay-and-reverb-ambient-shoegaze-machine-by-tone-charm-audio-free-88860) is a fully wet effect candidate. The original WAV downloads require sign-in. Their duration and performance remain unmeasured here.

### CPU fallback cost

A local tracing-enabled provider build on M5 Ultra measured `tone3000_nam_prime_cpu_fallback` around CPU inference and its buffer copies. The 16-channel A1 model ran paced for 750 callbacks at 48 kHz and 128 frames. At one instance the scope averaged 169.83 µs per callback versus 179.49 µs overall. At eight serial instances the scope averaged 143.73 µs per instance, or 1.150 ms per callback versus 1.195 ms overall. All 5,984 eligible eight-instance deliveries used the GPU with zero fallbacks. The CPU path still ran once per instance on every callback to keep recovery ready.

These are elapsed times from one trace-enabled run at each count on the diagnostic SDK. They include trace overhead and possible scheduling delays. The run isolates time within the existing CPU fallback path. The paired trace-off experiment below measures the corresponding callback and process CPU change.

A local trace-off ABBA comparison on M5 Ultra used the same 16-channel A1 fixture, 96,000 input frames, 48 kHz, 128-frame callbacks, and released Pulp v1.301.2. Both Release processor-only binaries came from the same source with AppleClang 21.0.0. The isolated GPU-only binary changed the transport miss policy to silence and disabled CPU priming. Across two runs per mode at eight serial instances, mean callback time was 1.106–1.229 ms with warm fallback and 0.042–0.043 ms with GPU-only. Process CPU was 1.740–1.840 s and 1.459–1.472 s respectively. Each steady run delivered 5,984 GPU blocks with 384 samples added latency. These callback timings measure execution duration. GPU worker activity remains in the process CPU totals.

In a separate one-instance forced burst, each build delivered 718 GPU blocks. Warm fallback supplied 30 blocks and matched the aligned CPU reference to −104.83 dBFS peak. GPU-only with silence substitution differed by −7.71 dBFS peak across 30 consecutive blocks, about 80 ms of disrupted output. The silence policy is a diagnostic control. The product uses the warm CPU fallback.

The paced renderer also reports completion misses against the original sample clock, maximum callback start delay, and maximum completion lateness. With warm fallback at 48 kHz and 128 frames, one current M5 Ultra run at eight instances finished all 750 periods on time, with a 0.425 ms maximum start delay. At 64 instances all 750 periods missed and maximum completion lateness accumulated to 5.022 s, even though the transport reported 47,872 GPU deliveries and zero CPU fallbacks. The serial headless harness keeps its initial clock when overloaded. Its accumulated lateness measures throughput shortfall over the run. It is separate from reported plugin latency. The deliberate burst option changes release timing while retaining the nominal sample-clock deadlines.

For per-track parity add `--lane-output-prefix cpu` or `--lane-output-prefix gpu` to the corresponding multi-instance command. The original output is track one. Additional WAVs use the prefix and a one-based track suffix, and each receives the same fixture at a distinct deterministic gain. Check every CPU/GPU pair against its own reference. An eight-track run yielded a worst aligned peak residual of −103.05 dBFS with zero scheduled misses and zero CPU fallbacks. Pairing CPU track one with GPU track eight failed at −6.25 dBFS. These runs used the existing independent GPU sessions and checked the render interval available after alignment.

A local on-demand replay diagnostic tested whether recent input could reconstruct CPU state after a GPU miss. For each stream, it processed 4,093 history samples and the 128-sample output block through the actual 16-channel A1 CPU model. The reference processed each distinct stream continuously at 48 kHz. Across two 12-trial runs per configuration, the one-stream replay on one worker took 5.44–5.58 ms median and up to 6.12 ms. At 64 streams on eight workers, replay took 48.11–51.42 ms median and up to 54.77 ms. Peak residuals were −143.47 dBFS and −137.45 dBFS respectively.

The replay reconstructs the output for this fixture, but the 64-stream case exceeds the full 8 ms delivery budget before accounting for miss detection or scheduling. Even the single-stream result would require more than 6 ms of advance notice at the observed maximum. Keep warm CPU fallback for the grouped prototype and measure cheaper recovery under forced misses before changing the product path.

See the [shared GPU audio implementation and benchmark plan](gpu-audio-plan.md).

## Tuner comparison states

Capture `--tuner-idle`, `--tuner-intune`, `--tuner-flat`, `--tuner-sharp`, and
`--tuner-accidental` to compare with the upstream testbed's five tuner
scenarios. These fixtures seed the displayed reading, including the +27¢
shown in the sharp reference, and exercise the Vellum paint path. They do not
measure pitch tracking from audio. Use `native/tools/tuner-parity-regions.json`
at 1024×614 to check the bars, note glyphs, and numeric readout.

## Block-detail comparison states

Use the upstream `main-detail-local.png` screenshot for the offscreen
`tone3000-capture-main --detail` fixture. Both show the local AC30 Brl 3
model with 50% input and output trim and 85% mix. Compare at 1024×614 using
the regions in `native/tools/block-detail-parity-regions.json`.

The similarly named `main-detail-local-matched.png` capture renders a catalog
match for the same local model. It adds Info and Share, shifts EQ to their
left, and shows download, favorite, and model counts in place of the local
gear badges. Create the candidate with `tone3000-capture-main <capture.png>
--detail-catalog` and use `native/tools/block-catalog-header-parity-regions.json`
for the header and statistics comparison.

For the signed-out Info panel, render `--detail-info-signed-out` as
`main-detail-info-signed-out.png` and compare it with the pinned upstream
fixture of the same name. This opens Info through the editor hit target and
renders the sign-in prompt. A full-frame comparison still includes artwork,
statistics, routing controls and any other differences elsewhere in the frame.

For the EQ curve, render `--eq-curve` and compare against the upstream
`main-detail-eq-curve.png` at 1024×614. Pass
`--regions native/tools/block-eq-curve-parity-regions.json` to the same
comparison tool. The current capture passes the zero line region and
fails the readout, graph, and frequency label regions. Removing just the readout in an otherwise
unchanged reference passed the whole-frame tolerance but failed the readout
region and the overall comparison.

For the main editor, `tone3000-capture-main <capture.png> --resize` emits
120 `tone3000_offscreen_resize` slices with `PULP_TRACE_PATH` set and a
trace-enabled SDK. On M5 Ultra, the diagnostic Pulp 1.300.4 build measured
34.33 ms for the first paint, 3.98 ms p95 across all paints, and a
4.24 ms maximum after the first paint. The released Pulp 1.304.0 SDK used
for the local tester lacks the tracing target. These are offscreen raster
paint durations. Native presentation, audio-loaded resizing, and an
upstream timing comparison require separate measurements.

The `--resize-eq-curve` capture mode profiles 120 offscreen raster paints of
this fixture during proportional resize. In two interleaved runs per variant,
the curve paint took 1.04–1.07 ms median with the existing renderer and
1.03–1.11 ms with a prototype cache of the filter response. The cache
recalculated once at about 0.044 ms and the captures were byte identical.
The timing ranges overlapped, so the cache was dropped. This measures the
offscreen raster harness rather than GPU presentation in a DAW.

## Visual parity for knob interiors

Compare the pinned upstream `main-empty` scenario and the offscreen standalone
capture at the 1024×614 logical design size. Run the importer's
`spike/parity/parity_diff.py` with `--ref-image`, `--cand-image`,
`--design-w 1024 --design-h 614`, and one `--region X Y WIDTH HEIGHT` per control.

| Control | Interior region |
| --- | --- |
| Input | 62 502 6 24 |
| Gate | 193 511 6 16 |
| Bass | 353 502 6 24 |
| Middle | 425 502 6 24 |
| Treble | 497 502 6 24 |
| Output | 978 502 6 24 |

These regions isolate the fill from the pointer and silhouette. The previous
capture failed all six checks and the updated standalone passed all six. Keep
the full-screen comparisons and interaction captures for the rest of each control.

For `main-detail-local-matched`, check the three darker block knob interiors at
`137 406 4 13`, `808 406 4 13`, and `867 406 4 13`. All three passed with
the fixture's current knob values. Check that each block meter contains all 12
dots at x=147 and x=877, starting at y=195 with 14 pixels between centers. Use
matched input and output peaks for a color comparison of the lit dots.

For the full block detail, pass `--regions native/tools/block-detail-parity-regions.json`
to the importer's comparison with the same design size. It checks the power button and other toolbar controls, metadata, meters,
the model row, and complete knobs.
The updated composite still fails the full-control comparison. The independent
interior checks measure palette without pointer, ring, label, or placement
differences.

For a bypassed capture, pass `--detail-bypassed` to `tone3000-capture-main`.
The harness clicks the block power button and checks that the callback
changed the fixture state before recording the frame. Capture the initial
state with `--detail`. Use the block power region for both frames.

## Ampeg Bass Drive factory rig

The converted three-block Ampeg Bass Drive rig matched the local upstream
v0.0.14 VST3 to −103.38 dBFS peak over two ABBA rounds. Both ran in the same
Pulp v1.301.2 offline host on M5 Ultra with paced 48 kHz / 128-frame callbacks,
850 ms settling, 64 silent preroll callbacks, and 96,000 measured stereo frames.
The source fixture was the pinned upstream factory preset. The upstream
component state was assembled locally from its parameter tree and chain
snapshot. The port used the older locally rebuilt VST3 at source revision
`9fe2344ac38fd1762035469250672fbb8b1ea9e4` with unrelated local documentation
edits present. This run does not qualify the final packaged binary.

For an offline local block, use the upstream `main-detail-local` capture rather
than `main-detail-local-matched`, which carries a matched Catalog tone and
renders extra metadata. The local fixture seeds the block meters at −22 dBFS
input and −16 dBFS output. With those levels and the original blue–yellow–red
ramp, both strips pass the region check. Six of the thirteen regions pass on
the local-detail capture.

The converter also preserves EQ bypass, placement, and all six bands. A
modified Ampeg fixture added +6 dB at 650 Hz before the first NAM and a 3.8 kHz
high cut after the cabinet. One paced 48 kHz VST3 run per build on M5 Ultra
matched to −104.70 dBFS peak and −117.46 dBFS RMS. Both reported zero latency
and used 128-frame callbacks, 850 ms settling, 64 silent preroll callbacks,
and the same 96,000-frame input. The upstream state came from the same edited
factory snapshot. This is an active-EQ correctness check. Six factory rigs
still have unsupported routing or other parameter requirements.

## Offscreen AU editor host

On M5 Ultra, the local Pulp v1.301.2 AU attached in `pulp-editor-ab-probe`
at 48 kHz and 128 frames. Use `--format au --plugin <component> --scale 2
--check-frames` and run outside the visible screen through the probe's
offscreen host. The first run accepted 30 corner-resize steps between
1024×614 and 1280×860 and attached on both reopens. The initial session
read back 64/64 frames and recorded zero render errors or callback overruns.
First Metal content measured 622 ms on that first run, around 10 ms on each
reopen, and 41 ms on a separate attach. The resize/reopen run left one
layer observed after final close, while the separate attach closed with
zero. The source of that difference remains open.

An empty rig's first insert, clicked at logical (226, 267), opened the live
Catalog and rendered its public results. The host state check passed.
Authenticated downloads and hosted loaded-block EQ interaction are separate
acceptance checks.

An empty-rig startup comparison at 2× used four interleaved runs per AU
against the upstream v0.0.14 release. Median time to first content was
99.31 ms upstream and 43.93 ms in the port. Peak RSS was 100.10 MB and
97.97 MB respectively. The harness detected no flashes in either build.
The audio-level gate failed during its state exercise, which temporarily
changes every automatable control independently for each plugin. The
upstream AU exposes 44 controls and the port exposes 13. Across four runs,
the median levels before mutation were −15.05 dBFS for both. During the
mutation they were −56.01 dBFS upstream and −15.05 dBFS in the port.
In the last 200 ms after restore, both were again −15.05 dBFS and all
parameter readbacks matched each plugin's starting values. The mutated
states are different workloads, so this run verifies the empty-rig
restored level and does not establish loaded-rig automation parity.

Median physical footprint was 291.54 MB upstream and 619.78 MB in the port
at editor open, then 291.66 MB and 107.88 MB after the first 250 ms idle.
A separate run per build with `EDITOR_AB_FOOTPRINT_DETAIL=1` found the port's
dirty graphics memory fell from 562 MB to 50 MB over that interval, while
512 MB appeared as reclaimable graphics memory. Upstream reported
219.12 MB dirty at both points. After the state exercise and final close,
the port retained 211.66 MB of dirty graphics memory versus 10.50 MB
upstream in that detailed run. Startup, steady idle, and retention after
close are distinct measurements. A repeat with raw macOS footprint output
reported 208 MB of dirty owned, unmapped graphics memory and about 3.7 MB
of dirty IOAccelerator memory after close. IOSurface had no dirty bytes at
that point. The categories identify the accounting source, but they do not
identify the allocation owner in the renderer.

An additional port run reopened the AU four times in the same process.
Dirty graphics memory after each intermediate close was 1.31, 228.06,
227.66, and 227.66 MB. The first reopen changed the retained footprint,
but the next two close samples did not show continued growth. The final
close after the state exercise retained 211.66 MB with zero live layers.

## Factory preset coverage

Run the preflight against the upstream v0.0.14 factory preset directory.

```sh
python3 tools/inspect_upstream_preset.py --preflight "$UPSTREAM"/resources/factory-presets/*.t3kpreset
```

The current preflight converts all nine factory presets. Stereo Crunch Verb
and Dual Orange Merge still exceed the matched audio tolerance.
Marshall and Matchless store off-center balance and enabled alignment
but select a mono serial chain with spread disabled. Upstream leaves
alignment idle and centers balance on this route. With the same
48 kHz input and 128-frame VST3 callbacks, the converted presets matched
the upstream renders to −105.48 dBFS and −97.64 dBFS peak respectively.
The converter supports pitch shifting before a mono serial chain and Spread
after it. Branched presets run the shared head once, process each side
independently, then apply polarity and Balance. The native state preserves
lane membership across saves. Merged presets align and balance the two
branches at the chain rate, then run the tail on the merged bus. Branched
playback uses CPU audio until the two lanes can maintain equal GPU delay.
The editor still shows a single block list.

Two ABBA rounds of Stereo Fuzz matched upstream to −99.31 dBFS at
48 kHz and 128 frames. Callback p95 was 61.38 µs upstream and 51.14 µs
in the port. Stereo Crunch Verb rendered and restored, but one ABBA round
measured −79.24 dBFS. Bypassing both IRs still left a −74.77 dBFS
residual, and increasing the original preset's preroll to 32,768 frames
left a −79.47 dBFS residual. Both factory presets reproduced their own
render after a fresh VST3 instance restored state. Local receipts are in
`build-sdk-1.305.1/branched-rigs`.

Dual Orange Merge converted all five blocks and reproduced its output
byte for byte after VST3 state restore. Against upstream at 48 kHz and
128 frames, two ABBA rounds measured −80.74 dBFS peak residual.
Callback p95 was 151.90 µs upstream and 98.19 µs in the port, with
callback medians of 71.77 µs and 85.56 µs. Disabling Align changed the
peak residual to −80.95 dBFS. With Align off and only one NAM stage
active at a time, the shared head, left, and right cases measured
−75.31, −86.20, and −87.11 dBFS. This reproduces the discrepancy
with the IR tail bypassed. Local receipts are in
`build-sdk-1.305.1/merged-rig`.

Dumble Spread uses a mono serial chain. In the official v0.0.14 VST3,
the factory rig rendered identically with Align enabled or disabled after
turning Spread Wobble off in both states. The converter retains the Spread
settings and ignores the inactive Align settings on that route. Two runs
of the unchanged, wobble-enabled factory
state differed by −11.38 dBFS peak. Use the wobble-disabled fixture for
sample-level comparison and characterize the live modulation separately.
This control used the 96,000-frame stereo fixture at 48 kHz, 128-frame
callbacks, 850 ms settle time, and 8,192 silent preroll frames.
In two ABBA rounds on M5 Ultra, the port matched the wobble-disabled
reference within −97.41 dBFS and restored the same audio byte for byte in
a fresh VST3 instance. Callback p95 was 26.10 µs upstream and 18.35 µs in
the port, render CPU was 18.55 and 12.56 ms, and post-render RSS was
61.79 and 25.13 MiB. An earlier single-round run had a slower port p95.
The unmodified factory preset also loaded and rendered finite samples with
Wobble on. The Vellum faceplate and deck expose the post-chain settings.
Pre-chain Spread remains pending.

With Balance set to 75% and Wobble disabled, the same two-round VST3
comparison reached −98.01 dBFS peak residual. A fresh port instance
restored the saved component state and reproduced the balanced render
byte for byte. The converter retains a saved balance even on a rig where
Spread is off. The processor centers the output while the mono route
is active.

Mesa Pitch Shift uses the original product's onset and drift-splice algorithm
with Pulp DSP and the port's mono input path. In two VST3 ABBA rounds at 48 kHz
and 128 frames on M5 Ultra, the peak residual was −105.12 dBFS. The factory
30 ms window reported 768 samples of latency in both VST3s. A fresh port
instance loaded the saved state and reproduced the render byte for byte.
Callback p95 was 58.30 µs upstream and 35.56 µs in the port, render CPU
was 32.05 and 20.11 ms, and post-render RSS was 68.15 and 27.08 MiB.
These receipts cover the factory settings, including a −2 semitone shift.
Vellum exposes Pitch, Step, Tonality, Buffer, and Mix. A native AU check
reported 768 samples with the 30 ms buffer, 1,488 with the 60 ms buffer, and
zero when bypassed at 48 kHz. Local receipts are in
`build-sdk-1.305.1/pitch-stage` and `build-sdk-1.305.1/pitch-editor`.

The same Mesa factory rig was rendered with one changed setting at a time
at 48 kHz and 128 frames. Each case used one ABBA round and the same input,
settling, and preroll as the factory comparison.

| Pitch variant | Peak residual |
| --- | ---: |
| 20 ms Buffer | −105.37 dBFS |
| 40 ms Buffer | −105.17 dBFS |
| 60 ms Buffer | −105.74 dBFS |
| 2,600 Hz Tonality | −102.65 dBFS |
| +24 semitones, 20 ms Buffer | −109.40 dBFS |
| +3.5 semitones, Step off | −65.14 dBFS |

The fractional case still exceeds the −95 dBFS tolerance. After restore
and save, the upstream VST3 stored the requested 3.5 semitones as
3.4999992847442627. The port preserves 3.5 exactly, verified through the
AU parameter interface. Both builds repeat their own renders exactly.
The fractional discrepancy remains open. Exact input hashes and renders
are in `build-sdk-1.305.1/pitch-matrix`.

The notarized Apple Silicon Catalog tester at
`4f84493988bb650943475c13b7ac7a03c0f0c9eb` repeated the Mesa factory comparison.
The extracted VST3 matched upstream at −105.12 dBFS peak. In two ABBA rounds,
callback p95 was 54.83 µs upstream and 31.20 µs in the port, render CPU
was 30.76 and 19.23 ms, and RSS was 66.86 and 25.29 MiB. The installer is
77,341,893 bytes with SHA-256
`1b5606b7004c7c38a75303b5b17ddd299499679a27d5152e353f7310ef3b463b`.
The extracted AU, VST3, and CLAP passed the hosted Black Lagoon tail
comparison, and the AU passed dynamic pitch-latency validation.
Local receipts are in `build-sdk-1.305.1/feature-tester-4f844939`.

The official upstream VST3 now has reference WAVs for all nine v0.0.14
presets. For each reference, the host state preserves the preset's
parameter and chain trees and selects stereo input. The generated Marshall
state matched the existing benchmark state byte for byte. The three
supported conversions also ran through the notarized candidate's VST3.
All used the same 96,000-frame input at 48 kHz, 128-frame blocks, 850 ms of
restore settling, and 8,192 silent preroll frames. Peak differences were
−103.38 dBFS for Ampeg, −105.41 dBFS for Marshall, and −99.50 dBFS for
Matchless. Bogner Fullstack uses a bypassed pitch stage and empty
insertion slots with a default stereo flag. The converter accepts both
as inactive settings. The packaged port measured −87.28 dBFS with
8,192 frames of silent preroll and −101.98 dBFS with 16,384 or 32,768
frames. The other WAVs from that run remain upstream references. Per-preset state and render digests are in
`build-sdk-1.302.0/local-arm64-release-candidate-59a3735/upstream-factory-reference`.

To generate a reference for a factory preset, use the original VST3 and
the same input and preroll as the port comparison. The export preserves
the preset's embedded assets, effect settings, and chain routing.

```sh
python3 tools/inspect_upstream_preset.py "$PRESET" --upstream-vst3-state upstream.state
"$HOST" - "$INPUT" upstream.wav upstream.ns \
  --vst3 "$UPSTREAM" --state upstream.state --block 128 \
  --settle-ms 850 --preroll 64 --metrics upstream.json
```

### CPU preset startup

A local editor-free VST3 built with Pulp 1.302.0 and CPU restore fades
was compared with the official v0.0.14 VST3 and the packaged port before
the fade change. The host and input were the same for each render. On
Apple M5 Ultra, each run processed 96,000 stereo frames at 48 kHz with
128-frame blocks, 850 ms of restore settling, and zero silent preroll.

| Factory preset | Previous port peak residual | CPU restore-fade build peak residual |
| --- | ---: | ---: |
| Ampeg Bass Drive | −14.38 dBFS | −103.60 dBFS |
| Bogner Fullstack | −10.55 dBFS | −102.87 dBFS |
| Marshall Bluesbreaker | −16.25 dBFS | −104.54 dBFS |
| Matchless Crunch | −7.90 dBFS | −95.07 dBFS |

Measure from the first callback. The settling delay lets the original
finish asynchronous asset loading without advancing audio. The commands
above generate the upstream state and render. Set `--preroll 0` for that
render, convert the same preset, and render in the port with the same
input and block size.

```sh
python3 tools/inspect_upstream_preset.py "$PRESET" --output port.tonepreset
"$HOST" port.tonepreset "$INPUT" port.wav port.ns \
  --vst3 "$PORT" --block 128 --settle-ms 850 --preroll 0 --metrics port.json
```

Compare the maximum absolute difference across both channels of the two
float WAVs as `20 * log10(peak_difference)`. The four supported fixtures
met the −95 dBFS peak threshold in this build. This comparison covers
CPU audio after host state restore. Packaged editor, GPU, and unsupported
preset routes require their own measurements.

### Individual model and IR coverage

Regenerate the local fixture library and its per-asset source manifest from
the same upstream revision. The destination must be a new directory.

```sh
python3 tools/inspect_upstream_preset.py --extract-assets "$FIXTURE_DIR" \
  "$UPSTREAM"/resources/factory-presets/*.t3kpreset
```

The active blocks in the pinned v0.0.14 factory presets contain 20 unique
A2 SlimmableContainer files (294–301 kB) and nine unique WAV IRs, deduplicated
by SHA-256. Each asset rendered in the offline host at 48 kHz. Each A2 file
also rendered at both exposed size settings. The two sizes produced distinct
audio for all 20 captures, and all 40 VST3 state restores produced
byte-identical WAVs to the corresponding direct renders. The IRs include
mono and stereo PCM and stereo float, 44.1 and 48 kHz, and durations from
31 ms to 7.64 s. A second IR run loaded each WAV after a NAM block and
rendered 100 ms of stereo excitation followed by 10.9 seconds of silence.
All nine VST3 state restores produced byte-identical WAVs to the direct
renders over that entire window. This compares the port's direct and
hosted paths across the decay window.

On the Pulp v1.304.0 macOS build, all 29 assets also passed
`tone3000-check-rig-state` across AUv2, VST3, and CLAP. This run paired
each extracted model with `test/files/cab-ir-test.wav` and each extracted
IR with `test/files/a2-amp-test.nam`, both from the pinned upstream
checkout. Check the extracted asset hashes against the manifest before
running. Pass the pair followed by the CLAP executable, VST3 bundle,
and AU executable. The tester compares the initial signal and the
reported tail after host state restore. This run exercises individual
assets in two-block rigs. Factory routing and complete preset parity
have separate coverage.

Eight unique local NAM Core and GPU NAM examples also rendered through the
port on CPU. The set includes LSTM 0.5.4, WaveNet 0.5.x, WaveNet 0.6.0 with
condition DSP and A2 feature examples, WaveNet 0.7.0, and SlimmableContainer
0.7.0 up to 665,758 bytes. The 407,452-byte Standard A1 WaveNet rendered
with 4,123 GPU blocks, zero CPU fallbacks, and 384 samples of added latency.
The latency-aligned GPU output differed from CPU by −109.99 dBFS peak on
100 ms of stereo excitation followed by 10.9 seconds of silence.
The Perfetto run for that same A1 fixture measured 0.174 ms p95 in the submit
call and 1.396 ms p95 from submission to observed completion. Preparing the
CPU fallback took 0.446 ms p95 per block, even though output always used GPU.
The trace did not report GPU-only execution time.

With tracing disabled, the same Standard A1 model ran a three-second input
at 48 kHz in the paced offline host, using 128-frame callbacks. In one
CPU/GPU/GPU/CPU round, CPU and GPU median callback times were 160.0 and
228.6 µs, callback p95 values were 525.3 and 539.9 µs, and process CPU
times were 274.9 and 581.6 ms. Peak RSS was 17.41 and 39.21 MiB.
Each GPU run delivered 1,123 blocks without a CPU fallback, added 384
samples of latency, and matched the aligned CPU render to −109.23 dBFS
peak. Single-instance GPU mode did not improve performance in this test.

Keep catalog sampling separate from the factory matrix. The factory captures
are a narrow band of A2 file sizes. For live coverage, select user-requested
downloads across currently trending tones and larger captures, then verify
format and size from the file before assigning coverage. Use locally
licensed A1 WaveNet fixtures of different sizes for the shared GPU NAM path.
The [TONE3000 API terms](https://www.tone3000.com/api/terms) govern downloads
and storage of catalog content.

### Factory preset performance

The released upstream v0.0.14 VST3 and the port's Pulp v1.301.2 VST3
ran in the same offline host on M5 Ultra with the editor closed.
Each fixture used 96,000 stereo frames at 48 kHz, 128-frame callbacks,
850 ms of settling, and 8,192 silent preroll frames. Values are medians
across four runs per build in two upstream/port/port/upstream rounds.
CPU and post-render resident memory include the host.

| Factory preset | Build | Callback median | Callback p95 | Process CPU | RSS |
| --- | --- | ---: | ---: | ---: | ---: |
| Marshall Bluesbreaker | Upstream | 20.96 µs | 92.23 µs | 24.94 ms | 142.61 MiB |
| Marshall Bluesbreaker | Port | 17.19 µs | 32.60 µs | 15.27 ms | 36.61 MiB |
| Matchless Crunch | Upstream | 41.29 µs | 50.90 µs | 32.12 ms | 52.83 MiB |
| Matchless Crunch | Port | 37.66 µs | 44.87 µs | 29.13 ms | 25.26 MiB |

Across all timed runs, each build reproduced its own output sample for
sample. Worst cross-build peak residuals were −105.48 dBFS for Marshall
and −97.64 dBFS for Matchless.

### Repeat with Pulp v1.302.0

The port at commit `e6d576be1bbad1cc9b67fcb99f66b7b0c6d2bea4` and the
[official upstream macOS package](https://github.com/tone-3000/tone3000-plugin/releases/tag/v0.0.14)
ran in one Pulp v1.302.0 offline VST3 host on Apple M5 Ultra with macOS 27.3.
The upstream package matched its published SHA-256. Each run restored a
matched factory rig, used 96,000 input frames at 48 kHz with 128-frame
callbacks, settled for 850 ms, and processed 8,192 silent preroll frames.
Each result is the median of six runs per build across three ABBA rounds.
The port was a local Release build with the Catalog OAuth client omitted.
The editor was closed throughout.

| Factory preset | Build | Callback median | Callback p95 | Process CPU | Resident memory | Instantiation |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Marshall Bluesbreaker | Upstream | 20.29 µs | 87.35 µs | 23.55 ms | 133.94 MiB | 10.75 ms |
| Marshall Bluesbreaker | Port | 16.65 µs | 20.37 µs | 14.18 ms | 30.33 MiB | 1.01 ms |
| Matchless Crunch | Upstream | 40.90 µs | 55.71 µs | 32.17 ms | 51.66 MiB | 10.20 ms |
| Matchless Crunch | Port | 36.71 µs | 51.81 µs | 30.33 ms | 24.17 MiB | 1.02 ms |

Each build reproduced its own output sample for sample. The worst
cross-build peak differences were −105.41 dBFS for Marshall and
−99.50 dBFS for Matchless. These results measure the restored rigs in the
offline host. They do not measure editor presentation or other presets.

### Notarized macOS candidate repeat

We reran the same two rigs with the VST3 extracted from the notarized
arm64 installer at port revision `59a3735945c7a433b0f5e146252a035d760746b4`.
The upstream bundle, fixtures, host settings, and three ABBA rounds
were the same as above. RSS is process resident memory after rendering.

| Factory preset | Build | Callback median | Callback p95 | Render CPU | RSS | Instantiation |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Marshall Bluesbreaker | Upstream | 20.79 µs | 91.46 µs | 24.51 ms | 133.81 MiB | 12.06 ms |
| Marshall Bluesbreaker | Packaged port | 16.65 µs | 20.29 µs | 14.21 ms | 35.05 MiB | 1.16 ms |
| Matchless Crunch | Upstream | 40.60 µs | 44.27 µs | 31.02 ms | 50.66 MiB | 11.23 ms |
| Matchless Crunch | Packaged port | 36.96 µs | 40.33 µs | 28.25 ms | 24.27 MiB | 1.17 ms |

Each build produced byte-identical WAVs across all six runs of each rig.
Peak differences between builds were −105.41 dBFS for Marshall and
−99.50 dBFS for Matchless. Receipts are in
`build-sdk-1.302.0/local-arm64-release-candidate-59a3735/packaged-ab`.
The packaged VST3 also completed a separate paced A1 GPU run with 384
samples of reported latency. The release host emitted no Perfetto file,
so that run provides no per-block GPU delivery or fallback evidence.

### Repeat a CPU factory comparison for a new release

Run the driver first in offline mode using the upstream VST3 component state
and the corresponding converted port preset. Supply the exact VST3 bundles
from the releases under test and fresh output directories. Use the offline
summary as the reference for each paced measurement.

```sh
set -e
python3 -B native/tools/compare-vst3-releases.py \
  "$HOST" "$UPSTREAM_VST3" "$PORT_VST3" "$UPSTREAM_STATE" "$PORT_PRESET" \
  "$INPUT_WAV" "$OFFLINE_OUTPUT_DIR"

python3 -B native/tools/compare-vst3-releases.py \
  "$HOST" "$UPSTREAM_VST3" "$PORT_VST3" "$UPSTREAM_STATE" "$PORT_PRESET" \
  "$INPUT_WAV" "$PACED_OUTPUT_DIR" --paced-instances 1 \
  --offline-reference "$OFFLINE_OUTPUT_DIR"
```

The driver runs two CPU ABBA rounds by default. It records the input,
executable, bundle and output WAV hashes alongside the per-run logs. Offline
comparisons accept stereo WAVs at 44.1, 48 or 96 kHz. For the paced example
above, use a stereo 48 kHz float32 WAV for both commands. The driver
checks each render against the input rate and frame count and includes the
last partial callback. Callback p95 uses inclusive linear interpolation
between observed durations. A single callback supplies its own p95. The driver
writes the median metrics and worst peak residual to `summary.json`. An exact
match has a null dBFS value. It exits 1 if a build's renders differ between
repeats or any upstream/port pair exceeds the −95 dBFS peak threshold.
Run `python3 -B native/tools/test-compare-vst3-releases.py`
for synthetic regression checks.

### CPU factory comparison with Pulp v1.305.1

The local Apple Silicon port built with Pulp v1.305.1 and Vellum 0.2.8
ran against the released upstream v0.0.14 VST3 on M5 Ultra. Both ran in
the same offline host with 96,000 stereo input frames at 48 kHz,
128-frame callbacks, 850 ms settle time, 8,192 preroll frames, and the
editor closed. Results are medians of four runs per build in two ABBA
rounds. Use the verified factory presets and component states described
above. The local build used no Catalog client.

| Factory preset | Build | Callback median | Callback p95 | Render CPU | RSS | Instantiation |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Marshall Bluesbreaker | Upstream | 20.94 µs | 92.70 µs | 25.35 ms | 137.31 MiB | 13.22 ms |
| Marshall Bluesbreaker | Port | 17.25 µs | 29.90 µs | 15.24 ms | 35.45 MiB | 1.21 ms |
| Matchless Crunch | Upstream | 40.75 µs | 53.13 µs | 32.24 ms | 53.73 MiB | 13.09 ms |
| Matchless Crunch | Port | 38.31 µs | 54.86 µs | 31.35 ms | 26.14 MiB | 1.19 ms |
| Ampeg Bass Drive | Upstream | 88.25 µs | 122.85 µs | 69.35 ms | 67.70 MiB | 12.49 ms |
| Ampeg Bass Drive | Port | 71.08 µs | 106.82 µs | 56.81 ms | 26.53 MiB | 1.29 ms |
| Bogner Fullstack | Upstream | 50.28 µs | 70.69 µs | 39.96 ms | 64.00 MiB | 13.08 ms |
| Bogner Fullstack | Port | 40.27 µs | 53.20 µs | 31.77 ms | 26.98 MiB | 1.23 ms |

Each build reproduced its own WAV byte for byte on each rig. Cross-build
peak residuals were −106.62 dBFS for Marshall and −99.50 dBFS for
Matchless, −103.60 dBFS for Ampeg, and −102.87 dBFS for Bogner.
Local input hashes and per-run output are in
`build-sdk-1.305.1/upstream-abba`.

The notarized Catalog-enabled tester repeated Marshall Bluesbreaker against
upstream under the same two-round protocol. Callback p95 was 93.66 µs
upstream and 37.41 µs in the packaged port. Render CPU measured 25.87
and 15.80 ms, and resident memory measured 145.30 and 35.82 MiB.
Both bundles repeated their own audio byte for byte and cross-build peak
residual was −106.62 dBFS. This is the VST3 extracted from the tester
built from `e55b6c3665fce9c27d2e2d56180f6974655afedd`; local receipts
are in `build-sdk-1.305.1/catalog-tester-e55b6c36/marshall-abba`.

The notarized Apple Silicon tester from
`6050f4ca1d914638990e53d230eace556ddf9b6d` repeated all four factory rigs
with the same stereo input and two-round protocol. Each row uses the
packaged VST3 with the editor closed.

| Factory preset | Build | Callback median | Callback p95 | Render CPU | RSS | Instantiation |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Marshall Bluesbreaker | Upstream v0.0.14 | 20.51 µs | 88.74 µs | 23.77 ms | 130.97 MiB | 11.83 ms |
| Marshall Bluesbreaker | Signed port tester | 17.19 µs | 19.99 µs | 14.57 ms | 31.24 MiB | 1.07 ms |
| Matchless Crunch | Upstream v0.0.14 | 40.52 µs | 43.51 µs | 30.75 ms | 50.31 MiB | 12.10 ms |
| Matchless Crunch | Signed port tester | 37.38 µs | 40.49 µs | 28.42 ms | 24.25 MiB | 1.07 ms |
| Ampeg Bass Drive | Upstream v0.0.14 | 83.49 µs | 92.31 µs | 63.91 ms | 66.27 MiB | 11.63 ms |
| Ampeg Bass Drive | Signed port tester | 69.75 µs | 76.76 µs | 53.17 ms | 24.89 MiB | 1.09 ms |
| Bogner Fullstack | Upstream v0.0.14 | 49.40 µs | 52.83 µs | 37.61 ms | 63.49 MiB | 11.99 ms |
| Bogner Fullstack | Signed port tester | 40.44 µs | 43.84 µs | 30.76 ms | 24.67 MiB | 1.03 ms |

Each build repeated its output byte for byte for every rig. Peak residuals
were −106.62 dBFS for Marshall, −99.50 dBFS for Matchless, −103.60 dBFS for
Ampeg, and −102.87 dBFS for Bogner, with zero samples outside tolerance.
The port installer SHA-256 is
`0c1e9195fbb0a1a054b6b1f074171dca14b1ea6e5caaccf51827e93c03404fc8`.
The per-rig receipts under `build-sdk-1.305.1/exact-6050f4c` include the
input and binary hashes, timings, and output WAVs.

### Clean Catalog title build

The local Apple Silicon build from
`b747a93924b9d2a52f62d08c4ac13da6175117fd` repeated all four rigs against
the official v0.0.14 VST3. This used the same M5 Ultra, Pulp 1.305.1,
Vellum 0.2.8, input, CPU settings, and two ABBA rounds. The editor was
closed and the port was built without a Catalog client ID.

| Factory preset | Callback p95, upstream → port | Render CPU, upstream → port | RSS, upstream → port | Peak audio residual |
| --- | ---: | ---: | ---: | ---: |
| Marshall Bluesbreaker | 96.83 → 23.71 µs | 26.30 → 15.40 ms | 135.40 → 35.99 MiB | −106.62 dBFS |
| Matchless Crunch | 46.32 → 42.63 µs | 31.76 → 29.11 ms | 51.98 → 26.09 MiB | −99.50 dBFS |
| Ampeg Bass Drive | 116.57 → 87.14 µs | 72.27 → 54.64 ms | 68.07 → 26.60 MiB | −103.60 dBFS |
| Bogner Fullstack | 61.09 → 59.64 µs | 41.71 → 34.20 ms | 62.96 → 26.73 MiB | −102.87 dBFS |

Every render repeated byte for byte within its build and all four rigs
passed the −95 dBFS threshold. Matchless p95 moved in the opposite
direction in the earlier run above, and the Bogner repeat was close.
Local input hashes and per-run receipts are in the `abba-*` subdirectories
of `build-sdk-1.305.1/catalog-title-verification`.

### Factory stereo tone-stack isolation

The released v0.0.14 VST3 and local port rendered the same 96,000 stereo
frames at 48 kHz in one CPU ABBA round per row. The bypass rows used
matched state copies with only the global tone EQ switched off.

| Factory preset | Original preset residual | Global tone EQ bypassed |
| --- | ---: | ---: |
| Stereo Crunch Verb | −79.24 dBFS | −107.32 dBFS |
| Dual Orange Merge | −80.74 dBFS | −122.30 dBFS |

For Dual Orange with only the head NAM enabled, the residual was
−75.31 dBFS. Disabling the gate alone left it at −75.09 dBFS.
Disabling global tone EQ produced identical audio samples. These runs
isolate the remaining factory differences to the global tone stack.
After preserving the knob's single-precision position and using
single-precision tone-stack sections, the unchanged Stereo Crunch Verb
and Dual Orange Merge presets passed at −97.35 and −100.83 dBFS,
respectively. All eight deterministic factory presets passed −95 dBFS
and both builds reproduced each WAV in the ABBA repeat. Dumble Spread
also passed at −97.41 dBFS with Wobble disabled in both states. With
Wobble enabled, both builds rendered but independently modulated the
signal. The isolated Dual Orange head diagnostic remained slightly
above the threshold at −94.51 dBFS.

### Restoring state from the published native preview

The [published preview.3](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/tag/v0.0.1-preview.3)
saved a VST3 state containing the 16-channel WaveNet A1 test model and GPU
selection. The signed Apple Silicon candidate from
`6050f4ca1d914638990e53d230eace556ddf9b6d` loaded that component state.
Both bundles ran in the same paced host at 48 kHz and 128 frames with
850 ms of settle time and 8,192 frames of silent preroll. Both reported
384 samples of latency and zero scheduled deadline misses.

With the tone controls flat, the renders matched sample for sample.
With the bass control at 0.75 normalized, the peak residual was
−90.74 dBFS and 3,468 samples exceeded the comparison tolerance.
The candidate uses the single-precision tone stack described above.
These results cover one saved model and the flat and boosted EQ settings.

### Hosted factory preset restore

Pass a converted preset and the three local plugin artifacts to exercise
complete state and the reported tail across the macOS formats.

```sh
tone3000-check-rig-state --verify-preset "$PRESET" "$CLAP_BINARY" "$VST3_BUNDLE" "$AU_BINARY"
```

AUv2, VST3, and CLAP rendered sample-identical output to the direct port
for the eight deterministic factory presets and Dumble Spread with
Wobble disabled. Each comparison drove 8,192 frames of stereo input at
48 kHz and included the reported tail, up to 375,040 total frames for
Stereo Crunch Verb. AU also reported the expected 0, 768, 1,488, and 0
samples of added pitch latency during the control changes.

### Paced A1 repeat with Pulp v1.302.0

The same source and SDK rendered the standard 16-channel A1 WaveNet in
the direct headless processor. Both modes used 144,000 input frames at
48 kHz and 128-frame callbacks. Each result summarizes two runs in
CPU/GPU/GPU/CPU order.

| Mode | Callback median | Callback p95 | Process CPU | Peak RSS | Added latency |
| --- | ---: | ---: | ---: | ---: | ---: |
| CPU | 203.92 µs | 363.52 µs | 257.12 ms | 17.44 MiB | 0 samples |
| GPU | 154.67 µs | 346.71 µs | 433.39 ms | 38.72 MiB | 384 samples |

Each GPU run delivered 1,123 blocks with zero fallback deliveries.
The aligned peak residual was −109.23 dBFS. The faster callback came
with higher process CPU and peak memory, plus 8 ms of added latency.

With eight independent instances called in sequence on one simulated
audio callback, GPU mode reduced the median per-run p95 callback from
2.053 ms to 1.174 ms. The callback median was 1.076 ms on CPU and
1.078 ms on GPU. Both CPU runs missed 17 synthetic deadlines. The GPU
runs missed one and zero, and each delivered 8,984 GPU blocks with zero
fallback deliveries. Process CPU increased from 1,463 to 2,449 ms and
peak memory from 31.15 to 99.13 MiB. This headless scheduling result
does not establish a DAW track count.

The released SDK did not emit a Perfetto capture for the paced run.
A separate diagnostic provider build of the same TONE3000 source
recorded GPU admission and delivery events and CPU fallback priming
spans. Across 1,125 completed CPU fallback priming spans, p95 was
0.554 ms and the maximum was 1.141 ms. The traced run delivered no
fallback audio. Its timings are separate from the table above.

Local repeat evidence is under `build-sdk-1.302.0/current-benchmark`.
The VST3 receipts, input digests and summaries are in `runs`. The
paced runs are in `gpu-runs` and `gpu-eight`. The separate
Perfetto diagnostic is in `gpu-runs`.

### Paced guitar DI with Pulp 1.304.0

A local Apple Silicon Vellum VST3 build ran the Standard A1 capture at
48 kHz and 128-frame callbacks on M5 Ultra. The first 400,384 frames of
the guitar DI above were duplicated to stereo, then processed through
a synthetic three-tap 48 kHz test cabinet. These are single trials. The
host used 500 ms settling and 64 silent preroll callbacks in each mode.

| Mode | Callback median | Callback p95 | Render process CPU | Peak RSS | Added latency |
| --- | ---: | ---: | ---: | ---: | ---: |
| CPU | 165.27 µs | 505.46 µs | 676.08 ms | 29.08 MiB | 0 samples |
| GPU | 166.94 µs | 431.42 µs | 1,259.78 ms | 50.64 MiB | 384 samples |

The cabinet-equipped render passed at −112.55 dBFS peak after 384-sample
alignment. The matching direct run reported 3,126 GPU deliveries and
zero CPU fallbacks. With the cabinet removed, the direct GPU run again
delivered 3,126 blocks with zero fallbacks, but the raw model output
missed the −95 dBFS threshold at −86.42 dBFS. The shorter synthetic
input also passed with the test cabinet at −128.17 dBFS in both hosts.
A deliberate headless deadline burst delivered 715 GPU blocks and 33 CPU
fallbacks with the same −128.17 dBFS residual and 384-sample alignment.
The released host did not emit a Perfetto trace when requested.

With Pulp v1.305.1 and Vellum 0.2.8, an Apple Silicon VST3 repeat
used the same guitar DI, Standard A1 model, and synthetic cabinet at
48 kHz and 128 frames. Across two runs per mode in CPU/GPU/GPU/CPU order,
CPU callback p95 was 279.7–280.6 µs and GPU callback p95 was 247.5–252.4 µs.
CPU used 613–647 ms of process CPU and 28.3–28.6 MiB peak RSS.
GPU used 1,613–1,645 ms of process CPU and 49.8–52.8 MiB peak RSS,
adding 384 samples of host latency. Both GPU runs matched CPU to
−112.55 dBFS peak after alignment. A separate direct repeat delivered
3,126 GPU blocks with zero fallbacks and the same aligned residual.
The hosted probe reports latency and output. The direct probe supplies
delivery counts. Local receipts are in `build-sdk-1.305.1/paced-gpu`.

The notarized tester from `6050f4ca1d914638990e53d230eace556ddf9b6d`
repeated the Standard A1, guitar DI, and cabinet test with its packaged
VST3. The two sequential pairs ran at different times on the same host,
with CPU first in the first pair and GPU first in the second.

| Pair | Mode | Callback median | Callback p95 | Render process CPU | Peak RSS |
| --- | --- | ---: | ---: | ---: | ---: |
| 1 | CPU | 415.58 µs | 632.38 µs | 1,299.32 ms | 28.19 MiB |
| 1 | GPU | 254.71 µs | 626.61 µs | 1,760.38 ms | 51.61 MiB |
| 2 | CPU | 185.79 µs | 343.11 µs | 655.60 ms | 28.61 MiB |
| 2 | GPU | 179.90 µs | 456.76 µs | 1,341.03 ms | 51.63 MiB |

All four runs met their scheduled deadlines. The host reported 0 samples
in CPU mode and 384 in GPU mode. The worst aligned peak residual across
the pairs was −112.55 dBFS. The direction of the p95 difference changed
between pairs. GPU used more process CPU and resident memory in both pairs.
These hosted runs measured output and latency. GPU delivery counts came
from the separate direct test above. The signed VST3 receipts are in
`build-sdk-1.305.1/exact-6050f4c/signed-gpu`.

On the same fixture, a direct DSP repeat delivered 3,126 GPU blocks with
zero fallbacks. A deliberate deadline burst delivered 3,060 GPU blocks
and 66 CPU fallbacks at the same 384-sample alignment. Both runs measured
−112.55 dBFS peak residual against CPU. The probe used the same DSP
source as the signed tester. Receipts are under
`build-sdk-1.305.1/exact-6050f4c/gpu-delivery-probe`.

A fresh host process restored the signed VST3's saved GPU preference
from component state. Both instances reported 384 samples of latency,
met every scheduled audio deadline, and wrote byte-identical output WAVs.
The state file and render logs are under
`build-sdk-1.305.1/exact-6050f4c/gpu-project-restore`.

Removing the cabinet reproduces the earlier raw-output failure on v1.305.1.
The direct run delivered 3,126 GPU blocks with zero CPU fallbacks, but the
384-sample-aligned residual peaked at −86.42 dBFS at 3.053 seconds.
5,022 interleaved samples exceeded the −95 dBFS threshold across the
render, including after the first second. The result rules out treating
the failure as a startup-only discrepancy or crediting the cabinet-equipped
pass as raw NAM equivalence. In a dry control using `--block-settings 0,0.5,0.5,0`,
the same GPU run still delivered 3,126 blocks with zero fallbacks. After
the 384-sample alignment, dry CPU and GPU output matched sample for sample
over their overlap. The discrepancy therefore depends on the wet path.
The dry control verifies the delay and bypass path for this fixture.

### Small host buffers with A1

The v1.302.0 headless renderer repeated the 16-channel A1 workload at 48 kHz
with 32- and 64-frame host callbacks. Each setting ran CPU/GPU/GPU/CPU with
144,000 input frames. Four-instance runs used independent input gain per lane.
GPU inference and its CPU shadow still consume 128-frame quanta. GPU mode
adds 384 samples, independent of the host buffer setting.

| Host frames | A1 instances | CPU / GPU callback p95 | CPU deadline misses | GPU deadline misses |
| ---: | ---: | ---: | ---: | ---: |
| 32 | 1 | 137 / 174 µs | 75, 41 | 21, 25 |
| 32 | 4 | 316 / 606 µs | 94, 0 | 856, 963 |
| 64 | 1 | 274 / 363 µs | 8, 1 | 5, 0 |
| 64 | 4 | 701 / 702 µs | 1, 0 | 1, 6 |

The p95 columns are medians of the two per-run observations. Deadlines are
measured on the scheduled sample clock and include callback start jitter.
At 32 frames the per-period budget is 667 µs. Four GPU instances had over
850 misses in both runs despite zero CPU fallback deliveries. The one-instance
runs had fewer observed misses on GPU, higher p95 callback time, and 8 ms
of added audio latency. These runs give no dependable low-buffer use case
for the current GPU implementation.

### Offscreen AUv2 editor and resize

The Pulp v1.302.0 offscreen host ran upstream v0.0.14 and the local
Vellum port at revision `e6d576b` in two upstream/port/port/upstream
rounds. All eight trials attached, passed the state check, completed two
reopens each, and reported zero render errors. Times and memory values
below are medians across trials. Footprint and peak RSS are different
process measurements.

| Measurement | Upstream | Vellum port |
| --- | ---: | ---: |
| First Metal content | 129.42 ms | 43.39 ms |
| First Metal content on reopen | 94.16 ms | 10.00 ms |
| Peak RSS during capture | 135.56 MiB | 588.88 MiB |
| Footprint after reopen closes | 310.85 MB | 1313.17 MB |

Both builds accepted 248 resize requests. At 2× backing scale, the
expanded upstream capture remained 2048 × 1228 and the port expanded
to 2560 × 1720. The two editors rendered different workloads, so the
resize timing does not establish a performance comparison.

With frame checks and screenshots disabled, two port resize runs
peaked at 189–195 MiB RSS and still recorded 922–934 MB footprint
after reopen closes. Two fixed-size port controls peaked at 103–105
MiB RSS and recorded 38–276 MB after reopen closes. Resize footprint
remains an open issue even without readback.

The offscreen VST3 probe attached to the port and read all 65 initial
sampled frames. The upstream VST3 ran audio but the probe could not
open its editor. Local receipts are in
`build-sdk-1.302.0/current-benchmark/hosted-editor`.

The Pulp v1.305.1 AUv2 port and upstream v0.0.14 also completed the
same offscreen account-click, resize, and reopen script on M5 Ultra.
Both accepted all 21 resize requests, reopened twice, and reported zero
audio render errors. The port opened Settings and its capture expanded
to 2560 × 1720. The upstream capture stayed on the main editor at
2048 × 1228, so the script did not establish matched Settings interaction
or matched resize workload. In this single run, first content was
55.86 ms in the port and 98.18 ms upstream. Peak RSS with frame readback
was 383.89 MiB in the port and 140.55 MiB upstream. The run and captures
are in `build-sdk-1.305.1/native-editor`.

Repeating the port resize with snapshots and frame checks disabled reduced
peak RSS from 383.89 to 105.53 MiB. The host still measured 797.94 MB
physical footprint after the second reopen closed, versus 265–275 MB
after the second close in the fixed-size controls. One observed Metal
layer remained after final close in the resize run and zero in both
fixed-size controls. This isolates part of the peak RSS to readback
and leaves resize-related resource retention to investigate.

A single resize to 1280 × 860 retained 657.59 MB after the second close,
compared with 266.61 MB when opening the same Settings page and skipping
resize. Both controls disabled readback and used the same reopen sequence.
The single-resize run retained two observed Metal layers at final close.
Live-resize bracketing and intermediate sizes are therefore unnecessary to
reproduce retention. See `build-sdk-1.305.1/native-editor/resize-controls`.

The same single resize on the main editor, without opening Settings,
retained 661.59 MB after the second close. The Vellum v0.2.8 source already
includes the teardown that clears the Metal layer's contents and shrinks
its drawable size. Reproduce against that host path before changing the
TONE3000 Settings layout. [Vellum drawable teardown](https://github.com/Generous-Corp/vellum/commit/1dbfa5fcf)

A control AU built with the same SDKs used PulpGain and one Vellum
background view at 1024 × 614. It ran the offscreen fixed and single-resize
scripts without TONE3000 code or frame readback. Physical footprint after
the first close was 30.33 MB fixed and 339.02 MB after resize. After the
second close it was 45.41 and 80.30 MB. The resize run retained two
observed layers at final close versus one in the fixed run. The simple
editor reproduces the first-close spike, with substantial reclamation
before the second close. The local control source and receipts are in
`build-sdk-1.305.1/resize-minimal`.

A fixed-size control on the same machine kept both editors on the main
view at 1024 × 614, with frame readback disabled. In one upstream/port/port/
upstream round, first content was 114–116 ms upstream and 41–50 ms in the
port. Peak RSS was 103.5–103.7 MiB upstream and 97.3–98.2 MiB in the port.
Reopens ranged from 41–83 ms upstream and 17–177 ms in the port.
All four runs passed host state checks and rendered without errors.
This small sample measures first content in the offscreen AU host and
includes a slower port reopen. Receipts are under
`build-sdk-1.305.1/native-editor/fixed-abba`.

### Notarized arm64 preview fixed-size AUv2 check

The official v0.0.14 AU and the signed payload of local port revision
`b21c1a6e9156d44e3347d02debaa3b239df524cd` ran in two fresh host processes
per build in upstream/port/port/upstream order on M5 Ultra. The port uses
Pulp v1.302.0 and Vellum v0.2.8. The stapled package SHA-256 is
`63eed9ae63fb9f9f5b14cee725f47890ff73f4d6000aaf04121c379ac1946da3`.
Both editors opened at 1024 × 614 logical pixels at 2×. No frame readback
or screenshot capture was enabled. All four runs passed attach and state
restore and completed two reopens each without render errors.

| Measurement | Upstream | Port |
| --- | ---: | ---: |
| First Metal content, both trials | 81.30, 75.77 ms | 536.59, 44.02 ms |
| First Metal content on reopen, range | 29.21–45.06 ms | 15.23–17.42 ms |
| Peak process RSS, range | 103.53–103.66 MiB | 97.97–100.25 MiB |

The port's first trial was over half a second. Reopens were consistently
faster in this round. The sample is too small for a cold-start comparison.
Local probe receipts are under `build-sdk-1.302.0/local-arm64-b21c1a6/fixed-size-abba`.

## Intel processor qualification

The published Pulp v1.302.0 x64 archive was verified against its release
SHA-256. Its package reports `PULP_SDK_HAS_VELLUM_BRIDGE=OFF`. Full editor
configuration stops because `Vellum::MirrorView_core` is unavailable.
A separate x86_64 processor-only build ran on M5 Ultra under Rosetta 2.
The rig tests passed for NAM and IR state restore, PRE and POST EQ, blend,
tuner, metering, and sample-rate conversion. At 48 kHz with 128-frame
callbacks, the arm64 and translated x86_64 renderer produced a peak
difference of −132.65 dBFS across 96,000 stereo frames using the same
NAM and cabinet. This qualifies the processor smoke test. Native Intel
host and editor checks and a signed universal package still need an Intel
Vellum editor SDK. Local receipts are in
`build-sdk-1.302.0/intel-qualification`.

A repeat on Pulp v1.304.0 used the checksum-verified Intel SDK and
`T3K_PROCESSOR_ONLY=ON`. The x86_64 rig checks passed on Rosetta 2.
With the same guitar DI, A2 amp, and stereo reverb in both renderers,
400,384 stereo frames at 48 kHz and 128-frame callbacks matched
to −104.13 dBFS peak across native arm64 and translated x86_64.
The Intel editor configure still fails at `Vellum::MirrorView_core`.
The repeat receipts are under `build-sdk-1.304.0/intel`.

### Windows and Linux SDK qualification

The four Pulp v1.304.0 archives for Windows x64, Windows ARM64, Linux x64,
and Linux AArch64 matched the release checksums. Every archive declares
`PULP_SDK_HAS_VELLUM_BRIDGE=OFF` and lacks both the Vellum CMake package
and the `Vellum::MirrorView_core` target required by the editor. The released
Vellum v0.2.8 SDK provides only macOS arm64. A platform with a shipped
Vellum editor SDK still needs native host discovery, editor interaction,
matched audio, and installer qualification. The Vellum release work tracks
Linux x64 and Windows x64 first.
[Pulp v1.304.0 assets](https://github.com/Generous-Corp/pulp/releases/tag/v1.304.0) · [Vellum release matrix](https://github.com/Generous-Corp/vellum/issues/1228)

## macOS AUv3 validation

On M5 Ultra, the port at revision
`5e209bb9b7572a22293e7419f7691c6891e91ecd` built with Pulp v1.301.2 and
Vellum v0.2.8 using `-DT3K_MACOS_AUV3=ON`. A local copy signed with the
generated host and extension entitlements passed strict signature
verification. With only that extension registered for the Audio Unit
identity, both `auval -v aufx TnP3 Gnrs` and the same command with
`-oop` passed.

A Core Audio test host instantiated the extension out of process and
restored saved CPU and GPU WaveNet A1 sessions. Each rendered 144,018
frames at 48 kHz in 127-frame callbacks. Host-reported latency was zero
samples for CPU and 384 for GPU. The aligned peak residual was
−105.34 dBFS. Selecting missing user preset −1000 preserved the loaded
rig and its reported latency, with a peak residual of −108.1 dBFS
against the preceding GPU render.

These runs used an ad hoc signed arm64 build. The test host does not
collect GPU delivery or CPU fallback counts. AUv3 editor interaction in
a DAW, distribution signing, and iPad runtime verification remain open.

A later macOS 27.3 validation printed a success line while the secondary
AUv3 extension crashed during the host user-preset request
`presetStateFor:reply:`. Treat the validator result as incomplete unless
the extension stays up and the correlated crash and XPC logs are clean.
The current port builds against released Pulp v1.302.0, which predates
the proposed preset capability guard. A diagnostic build with the guard
registered in PluginKit on a separate M5 laptop, but Core Audio did not
discover it in that run, so the guard remains unverified in this port.
[Pulp AUv3 preset fix](https://github.com/Generous-Corp/pulp/pull/13961)


The fix is included in released Pulp 1.304.0. An ad hoc signed arm64 build
from `d224254280fc1dd8b747c2709000292f4ad25fdd` passed both default and
out-of-process `auval -v aufx TnP3 Gnrs` on a separate M5 MacBook Pro
running macOS 27.3. The validator opened the expected component in both
modes and rendered the supported mono and stereo configurations. No new
TONE3000 or AU hosting service crash report appeared during that run.

Run the validator from the logged-in Aqua session. On the same laptop,
the SSH background session could list the extension through PluginKit but
Core Audio could not discover it. A one-shot validator job in the Aqua
launchd domain resolved discovery without opening the editor or changing
system-wide plug-in registration. This covers native AUv3 discovery and
validator rendering.

A separate AVAudioEngine test instantiated the same component out of
process on the M5 laptop. It restored a Standard A1 NAM and a synthetic
three-tap cabinet, then read back identical embedded rig bytes and all
original parameter values. AU added one host bypass parameter. Two fresh
CPU instances rendered identical samples after restore. The GPU instance
reported 384 samples of latency and matched the aligned CPU render to
−121.05 dBFS peak over a 48,000-frame test signal following 8,192 frames
of silent preroll. The empty instance produced different audio. No new
TONE3000 or AU hosting service crash report appeared. The host does not
expose per-block GPU delivery counts.

DAW editor interaction, distribution signing, and iPad runtime validation
remain open.
