# TONE3000 GPU host matrix

`native/tools/compare-hosted-gpu.py` drives the existing
`tone3000-render-model` fixture path. Each matrix cell runs fresh CPU, GPU,
GPU, CPU processes. The outer pair is the CPU A/A control, the inner pair is
the GPU A/A control, and the first CPU/GPU pair is used for the aligned output
residual. Callback p95 and deadline misses come from the renderer's timing file
and paced stdout. WAV SHA-256 values make repeatability explicit.
The harness removes `PULP_TRACE_PATH` from each renderer process so a
diagnostic Perfetto capture cannot affect the matrix timings. Run the
renderer separately to collect a trace.

The required cells are one and four independent instances at 32, 64 and 128
frames. The input must be the pinned A1 `.nam` fixture and the pinned stereo WAV at
48 kHz because the existing parity checker aligns the GPU's 384-sample latency.

```sh
HOST="$PWD/native/build-host-rates/tone3000-render-model"
MODEL="/absolute/path/to/wavenet_a1_standard.nam"
INPUT="/absolute/path/to/stereo-48k-input.wav"
OUT="$PWD/artifacts/gpu-host-matrix-$(git rev-parse HEAD)"

python3 native/tools/compare-hosted-gpu.py "$HOST" "$MODEL" "$INPUT" "$OUT"
python3 -m json.tool "$OUT/summary.json" >/dev/null
```

The summary records renderer, model and input hashes without copying private
model or audio paths into the report, per-run WAV hashes, p95
callback time in microseconds, callback overruns, scheduled deadline misses,
maximum callback wake delay, maximum completion lateness, GPU delivery and
fallback counts, A/A results, and CPU/GPU peak and RMS residuals. Every run
must emit one standalone `callback_overruns` report with a zero value.
For four instances the aggregate must agree.
Missing, duplicate, malformed, and nonzero reports fail the matrix, including
single-instance CPU and GPU repeats. Each GPU trial must report delivery
without fallback and 384 frames of latency. Each CPU trial must report zero GPU
stages and zero latency.
The summary uses JSON `null` for a zero residual in dBFS. Four-instance
cells include hashes and residuals for lanes 2–4 under `extra_lanes`.
The generated run directory is disposable evidence and is not committed.

Run `python3 -B native/tools/test-compare-hosted-gpu.py` for synthetic
parser regressions. They include a 48,011-frame non-round WAV and mutate the
last aligned right-channel sample in the single instance and each of the four lanes. These tests do not execute the
renderer.

The harness stages the pinned model and audio into a private temporary directory
and passes those snapshots to every renderer process. It checks the renderer
executable identity before and after each process bind. Each trial needs
`ceil(input_frames / block_frames)` callback timings and matching per-callback
deadline telemetry.
No callback may exceed its actual buffer duration, including the partial
last block. For each callback, subtract its start delay and duration from
the difference between its rounded frame deadlines. Zero slack means the callback
finished exactly on time. The reported miss count and maximum lateness must
match the negative slack values, and both must be zero. At 48 kHz the p95 budget for 32, 64 and 128 frames is 2/3,
4/3 and 8/3 milliseconds respectively. Each A1 stage submits a complete
128-frame quantum at a time. Two submissions prime the transport, so
each GPU lane must deliver `floor(input_frames / 128) - 2` blocks.
Worker completion can run ahead of delivery.

The known A1 fixture is the pinned `wavenet_a1_standard.nam` from the
`pulp-gpu-nam` repository at commit `4a3b12aeab7f51cd961d38a4de2af68ad83d2a70`.
Its SHA-256 is
`ceb53469a19ce278e2235da982ae676cb8d5451a8de22a7ecc7a2617d07224d1`.
Acquire it with

```sh
curl -L --fail --silent --show-error \
  -o "$MODEL" \
  https://raw.githubusercontent.com/danielraffel/pulp-gpu-nam/4a3b12aeab7f51cd961d38a4de2af68ad83d2a70/src/models/wavenet_a1_standard.nam
```

The stereo input is the 970,106-frame WAV with SHA-256
`dc83b0f90c0ee5032cd4147c20532296ec4e2d7a742dcf1ff57ce32134a52f80`.
From an authorized local copy of DAWbench DSP 2026, use the 44.1 kHz
`Silky Road-Guitar-1-44.1K-24Bit.wav` with SHA-256
`72169a0552d0a9cfc6d97644330306c8619c3586748fca5b6c657cf01d102972`.
FFmpeg 8.0 with libavformat 62.3.100 reproduced the pinned digest with
`ffmpeg -nostdin -n -i "$SOURCE_WAV" -ar 48000 -ac 2 "$INPUT"`.
Keep the audio out of Git. The harness checks both inputs before rendering.

Runtime qualification still requires all six cells on a governed host.
A synthetic receipt cannot qualify the release or grouped GPU execution.
