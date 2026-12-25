# TONE3000 GPU host matrix

`native/tools/compare-hosted-gpu.py` drives the existing
`tone3000-render-model` fixture path. Each matrix cell runs fresh CPU, GPU,
GPU, CPU processes. The outer pair is the CPU A/A control, the inner pair is
the GPU A/A control, and the first CPU/GPU pair is used for the aligned output
residual. Callback p95 and deadline misses come from the renderer's timing file
and paced stdout. WAV SHA-256 values make repeatability explicit.

The required cells are one and four independent instances at 32, 64 and 128
frames. The input must be a compatible A1 `.nam` fixture and a stereo WAV at
48 kHz because the existing parity checker aligns the GPU's 384-sample latency.

```sh
HOST="$PWD/native/build-host-rates/tone3000-render-model"
MODEL="/absolute/path/to/wavenet_a1_standard.nam"
INPUT="/absolute/path/to/stereo-48k-input.wav"
OUT="$PWD/artifacts/gpu-host-matrix-$(git rev-parse HEAD)"

python3 native/tools/compare-hosted-gpu.py "$HOST" "$MODEL" "$INPUT" "$OUT"
python3 -m json.tool "$OUT/summary.json" >/dev/null
```

The summary records the host, model and input hashes, per-run WAV hashes, p95
callback time in microseconds, callback overruns, scheduled deadline misses,
GPU delivery and fallback counts, A/A results, and CPU/GPU peak and RMS
residuals. The generated run directory is disposable evidence and is not
committed.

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

The harness was committed without executing the matrix because this checkout
does not contain the A1 model or input fixture, and governed build capacity was
not established during this session. The remaining runtime gates are a real
M5 host with governed capacity, a compatible A1 fixture, confirmation that the
GPU backend initializes, and direct observation of all six cells with zero
unexpected fallbacks or deadline misses. Renderer/grouping behavior and
publication remain outside this harness.
