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
   PLST v1 envelopes, checksums, matching parameter stores and exact single
   normalized T3R4 model rigs, including the GPU request and embedded NAM.
2. Start a fresh renderer for each mode at 44100, 48000 and 96000 Hz. Pass
   `--restore-headless-state SEED --save-state RETURNED`. Only CPU gets
   `--reference-chain-delay 384`. No restore gets `--gpu on`. Each returned
   file must be distinct and byte-identical to its unchanged seed. The
   renderer remains responsible for actually applying the state.
3. Check the direct pair and all three restored pairs. Each 48 kHz restore
   also has to agree with its own direct render over the entire file.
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
| PDC in host frames | 1152 | 1087 | 42 | 2348 | 1152 |

## Measured latency and waveform

All frame numbers are zero-based. The right PCM16 input is half the left.
The first left impulse is +8000 at one tenth of the rate, except for the
repaired 96 kHz stimulus below. The other two are −10000 three frames before
half a second and +11000 one frame before one second. The last second is
zero input.

| Hz | Input frames | CPU PDC + converted reference | GPU PDC | A1 peak lags | Required peak frames | Signed peak levels |
| --- | --- | --- | ---: | --- | --- | --- |
| 44100 | 4410, 22047, 44099 | 29 + 353 | 382 | 44, 29, 43 | 4836, 22458, 44524 | −0.294785, −0.304015, −0.295908 |
| 48000 | 4800, 23997, 47999 | 0 + 384 | 384 | 48, 32, 48 | 5232, 24413, 48431 | −0.301484, −0.309279, −0.303037 |
| 96000 | **9599**, 47997, 95999 | 44 + 768 | 812 | **64**, 66, 64 | **10475**, 48875, 96875 | **+0.343581**, −0.327304, +0.343581 |

**The first 96 kHz response is predicted and needs device confirmation.**
In the retained A1 diagnostics, the old input at 9600 had no usable delayed
response. Both modes peaked at 10401 in the inclusive offset range 800–1100,
with magnitude about 0.000052. The small sample at 9601 was startup signal.
The new input at 9599 repeats the measured third stimulus (+11000, +5500)
exactly 675 blocks earlier, preserving converter and block phase. Its required
offset of 876 and response profile come from the third peak at 96875.
The retained diagnostic report has SHA-256
`e4591bc3d50e4a54096a307718b595ac317385509f1ca4608b67bda471be59e0`.
All nine WAVs and six logs matched its recorded hashes. The old GPU runs
reported 1, 14 and 7 fallbacks respectively and missed deadlines at every
rate. These recordings supply calibration only.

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
(1% relative or 0.00002 absolute tolerance) and a signed sum (0.005 absolute
tolerance, 0.1 for the repaired first response to allow startup drift).
After the final band every remaining sample must stay within the fixed
quiet limit of 0.0000096, 0.000001 or 0.0000018 respectively. These checks
catch shared spikes, lost decay and polarity changes. They cannot exclude
every shared distortion that preserves the measured features.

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
