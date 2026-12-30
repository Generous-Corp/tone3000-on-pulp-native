# Headless A1 host-rate qualification

This private checker covers one pinned A1 model, one instance, 128-frame
callbacks and two seconds of stereo input per render. It requires a renderer
with headless state restore and per-callback deadline telemetry. The Python
change alone cannot qualify a renderer. Live hosts, plug-in formats and
physical I/O are outside this check.

## Running the checks

The synthetic suite uses a fake renderer and needs no installed model.

```sh
/usr/bin/python3 -B native/tools/test-check-gpu-rates.py
python3.12 -B native/tools/test-check-gpu-rates.py
python3.14 -B native/tools/test-check-gpu-rates.py
```

For device testing, supply absolute paths to the renderer, rig-state checker,
pinned A1 NAM and a fresh dedicated evidence directory.

```sh
python3.12 -B native/tools/check-gpu-rates.py \
  "$RENDERER" "$CHECK_RIG_STATE" "$A1_MODEL" "$RATE_OUTPUT"
```

Keep the directory private. The input snapshot and every serialized rig
contain model bytes. A complete run publishes `summary.json` only after
all gates pass. Failures after preflight retain `diagnostic.json` and the
available artifacts. Reusing an evidence directory archives an existing
summary and refuses the run. Keep the original directory for each attempt.

## Two seeds and six restores

The checker pins the A1 SHA-256 from the local matrix helper. It copies the
model as `a1.nam` and all three input WAVs into a private read-only directory.
The renderer and rig checker consume those snapshots. The report records
commands, hashes, exit status and before/after identities including inode and
change time. An in-place rewrite followed by restoration still changes file
metadata. Permissions and identity checks assume a trusted local renderer
and filesystem.

1. Run two direct 48 kHz renders in separate processes with `--save-state`.
   CPU gets `--reference-chain-delay 384` and GPU gets `--gpu on`. Check both
   PLST v1 envelopes, checksums, matching PULP v1 parameter stores and exact
   single normalized T3R4 model rigs, including the GPU request and embedded
   NAM. Each of the 26 control IDs must occur exactly once with a finite
   normalized value from 0 to 1 inclusive.
2. Start a fresh renderer for each mode at 44100, 48000 and 96000 Hz. Pass
   `--restore-headless-state SEED --save-state RETURNED`. Only CPU gets
   `--reference-chain-delay 384`. No restore gets `--gpu on`. Each returned
   file must be distinct and byte-identical to its unchanged seed. The
   positional model path must stay absent, so only the saved state can
   supply the model. The harness removes inherited `PULP_TRACE_PATH` from
   the environment for each invocation.
3. Check the direct pair and all three restored pairs. Each 48 kHz restore
   also has to agree with its own direct render over the entire file.
   Both channels of all four 48 kHz renders must be silent through frame
   383 inclusive, covering the full zero-initialized delay.
   Require one GPU stage, 748 delivered blocks, 748–750 completions, no
   fallbacks or recovery, and the expected added latency. CPU has no GPU
   stage or GPU delivery report.

The separate `--verify-gpu-host-rates` check restores a **three-stage** rig
once. It must retain the request through the following sequence, including
the unsupported 88.2 kHz fallback and return to 48 kHz. Its log cannot
substitute for any seed or render.

| Host Hz | 48000 | 44100 | 88200 | 96000 | 48000 |
| --- | ---: | ---: | ---: | ---: | ---: |
| GPU stages | 3 | 3 | 0 | 3 | 3 |
| PDC in host frames | 1152 | 1087 | 42 | 2380 | 1152 |

## Measured latency and waveform

All frame numbers are zero-based. The right PCM16 input is half the left.
The first left impulse is +8000 at one tenth of the rate, including the
corrected 96 kHz converter path. The other two are −10000 three frames before
half a second and +11000 one frame before one second. The last second is
zero input.

| Hz | Input frames | CPU PDC + converted reference | GPU PDC | A1 peak lags | Required peak frames | Signed peak levels |
| --- | --- | --- | ---: | --- | --- | --- |
| 44100 | 4410, 22047, 44099 | 29 + 353 | 382 | 44, 29, 43 | 4836, 22458, 44524 | −0.294785, −0.304015, −0.295908 |
| 48000 | 4800, 23997, 47999 | 0 + 384 | 384 | 48, 32, 48 | 5232, 24413, 48431 | −0.301484, −0.309279, −0.303037 |
| 96000 | **9600**, 47997, 95999 | 76 + 768 | 844 | **63**, 65, 64 | **10507**, 48906, 96907 | **+0.339713**, −0.336767, +0.324952 |

The corrected M3 device run uses the original 9600-frame +8000 PCM16
stimulus. CPU and independent-GPU renders agree at 10507, 48906 and 96907,
with model lags 63, 65 and 64 frames. The private receipts are
`d1551089fb4934d2d8a5d504cf9c5252489224d4f69c72985b15506b5fec32c3` for CPU
and `457ddba6fb83a128029100b03bfe716cca6f783fdedc77efe01dda56ced0a2e7`
for GPU. Their first, second and third signed peaks are +0.33971277,
−0.3367666 and +0.32495168. The 96000 Hz sequence reports PDC 2380 for the
three-stage state restore. These are private device receipts and do not
qualify a live DAW host or a release artifact.

For each channel and input, search for the absolute maximum starting 12
frames before the effective reported onset and ending just before 3 ms
after onset. Subtract the input frame and the calibrated A1 peak lag from
the observed peak. This must equal reported GPU PDC, or reported CPU PDC
plus the 384-frame reference converted from 48 kHz and rounded once.
The PDC map is independently fixed. A shared one-frame shift fails.
This measures latency relative to the pinned response, with 1% signed peak
tolerance. It does not independently identify the model's intrinsic delay.

Compare every stereo sample without shifting or skipping, including the
final right sample, at a −95 dBFS residual limit. Check both channels for
unexpected energy before and between responses. For each response, check
the pre-peak interval and decay bands ending at 5, 25, 50, 100 and 250 ms
after the peak. Each band has an absolute ceiling, a reference L2 norm
(1% relative or 0.00002 absolute tolerance) and a signed sum. The signed-sum
limits are 0.005 for every band at 44.1 and 48 kHz. At 96 kHz, the limits are
calibrated across all three responses. Two additional M3 renders used the
same CPU waveform above and GPU waveforms with SHA-256
`f0579669c5592d25e039218a6011616a29e25765144fbb9594425635dd081811`
and `6d2b99abbcaba7514270d8db853bb1c6ea43dbaa3cf2242405a19ab9bde8dcb2`.
Both measured 14.223402045 for the final GPU response from 5 to 25 ms,
against 14.223441 for the reference. Only this interval in this response
uses the additional allowance. The per-sample residual and timing gates
apply independently, including to these calibration inputs.

| Band | Pre-peak | 0–5 ms | 5–25 ms | 25–50 ms | 50–100 ms | 100–250 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Largest absolute difference across the two additional M3 renders, rounded up | 0.000010 | 0.000021 | 0.000039 | 0.000075 | 0.000045 | 0.000015 |
| 96 kHz CPU and first two GPU responses | 0.00001 | 0.00005 | 0.00002 | 0.0002 | 0.00005 | 0.00005 |
| 96 kHz final GPU response | 0.00001 | 0.00005 | 0.00005 | 0.0002 | 0.00005 | 0.00005 |

After the final band every remaining sample must stay within the fixed
quiet limit of 0.0000096, 0.000001 or 0.0000018 respectively. These checks
catch shared spikes, lost decay and polarity changes. They cannot exclude
every shared distortion that preserves the measured features.

## Scheduling evidence

Use the matching renderer and checker. With `--shadow-report on`, each GPU
stage records three observations in `shadow_snapshots`. They help explain
differences between runs. The timing, audio and delivery checks still apply.

- `render_thread_qos` samples the headless render thread once before the
  timed loop using `qos_class_self()` on macOS. Other systems report
  `unavailable`. All instances share this thread.
- `worker_interactive_qos` is the Pulp transport worker's report that its
  macOS user-interactive priority request succeeded. It can be false on
  other platforms or if the worker joined an audio workgroup. A missing
  SDK field yields JSON `null`. The separate CPU shadow worker has its
  own scheduling policy.
- `transport_worker` names the thread that hands blocks to the GPU.
  `realtime` is this plug-in's thread, which macOS granted a time constraint.
  The Pulp worker then never starts and `worker_interactive_qos` is false.
  `sdk_fallback` is the Pulp worker, used when macOS refuses that policy.
  A renderer without this field yields JSON `null`.

None of them establishes the effective priority throughout a render,
GPU execution time or the scheduling policy of a live host. Keep runs under
a utility or background clamp separate from normal host measurements.

## Paced callback evidence

Every render uses `--pace on --deadline-telemetry FILE` and a separate
duration file. Require exactly 690, 750 or 1500 rows respectively. Each
deadline row holds four decimal nanosecond integers in this order.

```text
duration start_delay rounded_frame_budget remaining_slack
```

Convert absolute start and end frames separately with
`int(frame / rate * 1e9)`, then subtract. The final 44.1 kHz callback
contains eight frames and has a 181406 ns budget. The duration must agree
with its timing row, be positive and fit the unrounded block duration.
Reject negative starts in these normal paced runs. Intentional bursts are
outside this harness. Require `slack = budget - start_delay - duration`
with zero allowed. The maximum start delay must agree with the log. Any
miss, lateness, overrun, missing or extra report, malformed row, nonzero
exit or 40-second process timeout prevents qualification. Waveform
measurements can still be retained when a timing or delivery gate fails.
