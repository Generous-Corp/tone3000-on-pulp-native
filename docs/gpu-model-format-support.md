# GPU model format support inventory

The [TONE3000 source reviewed here](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/b4770f322e9453bbed64928b0fc9b4783b1ed0c2/native/src/GpuEligibility.hpp#L267-L343)
includes headless CPU tests for A2, ConvNet, LSTM and Linear.
Only compatible A1 WaveNet models pass the GPU eligibility check.
The evidence below covers local files and generated models. It does not
qualify a catalog download, realtime performance or a v0.0.4 release.

## Source inventory

The pinned `pulp-gpu-nam` [dispatcher](https://github.com/danielraffel/pulp-gpu-nam/blob/e573c6d4a851c4b687f23f0864767e0ed2089a3d/src/nam_runtime.hpp#L349-L402)
recognizes five NAM architectures when their loaders are enabled.
Its [GPU check](https://github.com/danielraffel/pulp-gpu-nam/blob/e573c6d4a851c4b687f23f0864767e0ed2089a3d/src/nam_runtime.hpp#L235-L251)
requires `Arch::WaveNet`. The SHA-256 of `src/nam_runtime.hpp` is
`8176dd7ae2b938bcb7df5f921040ea649c20fbe0bb309427bf4f7d9de7cc1071`.

| Architecture | File family | Source runtime path | GPU eligibility in that source |
| --- | --- | --- | --- |
| WaveNet (A1) | `.nam` | `NamModel`, `Arch::WaveNet` ([runtime lines 269-271](https://github.com/danielraffel/pulp-gpu-nam/blob/e573c6d4a851c4b687f23f0864767e0ed2089a3d/src/nam_runtime.hpp#L269-L271)) | Fused GPU path |
| WaveNet-A2 | `.nam` / A2-shaped WaveNet or SlimmableContainer | `NamA2`, `Arch::WaveNetA2` ([runtime lines 272-274](https://github.com/danielraffel/pulp-gpu-nam/blob/e573c6d4a851c4b687f23f0864767e0ed2089a3d/src/nam_runtime.hpp#L272-L274)) | CPU runtime in this source |
| ConvNet | `.nam` | `NamConvNet`, `Arch::ConvNet` ([runtime lines 275-277](https://github.com/danielraffel/pulp-gpu-nam/blob/e573c6d4a851c4b687f23f0864767e0ed2089a3d/src/nam_runtime.hpp#L275-L277)) | CPU runtime in this source |
| LSTM | `.nam` | `NamLstmModel`, `Arch::Lstm` ([runtime lines 278-280](https://github.com/danielraffel/pulp-gpu-nam/blob/e573c6d4a851c4b687f23f0864767e0ed2089a3d/src/nam_runtime.hpp#L278-L280)) | CPU runtime in this source |
| Linear | `.nam` | `NamLinearModel`, `Arch::Linear` ([runtime lines 281-283](https://github.com/danielraffel/pulp-gpu-nam/blob/e573c6d4a851c4b687f23f0864767e0ed2089a3d/src/nam_runtime.hpp#L281-L283)) | CPU runtime in this source |

The source also contains a separate Keras/JSON runtime. Its CMake configuration
[`src/CMakeLists.txt`](https://github.com/danielraffel/pulp-gpu-nam/blob/e573c6d4a851c4b687f23f0864767e0ed2089a3d/src/CMakeLists.txt#L16-L25)
contains the Keras/JSON build toggle, while
[`src/keras_runtime.hpp`](https://github.com/danielraffel/pulp-gpu-nam/blob/e573c6d4a851c4b687f23f0864767e0ed2089a3d/src/keras_runtime.hpp#L380)
implements that separate loader. `NamRuntime::Arch` and its dispatcher do not
expose a Keras architecture, and TONE3000 has no Keras adapter or proving tests.
It therefore cannot be offered as a supported download.

The pinned external fixture files are
[`src/models/example.nam`](https://github.com/danielraffel/pulp-gpu-nam/blob/e573c6d4a851c4b687f23f0864767e0ed2089a3d/src/models/example.nam)
(WaveNet),
[`src/models/wavenet_a1_standard.nam`](https://github.com/danielraffel/pulp-gpu-nam/blob/e573c6d4a851c4b687f23f0864767e0ed2089a3d/src/models/wavenet_a1_standard.nam)
(WaveNet), and
[`src/models/lstm.nam`](https://github.com/danielraffel/pulp-gpu-nam/blob/e573c6d4a851c4b687f23f0864767e0ed2089a3d/src/models/lstm.nam)
(LSTM). Their SHA-256 values are respectively
`66bda2b379289eff079c0755588bc9a92760654d9cc9af1b97cf30d0e92b167d`,
`ceb53469a19ce278e2235da982ae676cb8d5451a8de22a7ecc7a2617d07224d1`, and
`df9f78c49f49c2bb32411df47e3f53746075adb206b92d017e06379d1e56234a`.
The sample WaveNet files declare 48 kHz or omit the field. The LSTM sample
declares 48 kHz.

## TONE3000 eligibility and CPU coverage

The [NAM catalog request](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/b4770f322e9453bbed64928b0fc9b4783b1ed0c2/native/src/Catalog.hpp#L401-L411)
sends `architecture=2`. The [local eligibility check](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/b4770f322e9453bbed64928b0fc9b4783b1ed0c2/native/src/GpuEligibility.hpp#L267-L343)
inspects the file itself. A successful local render cannot tell us which
models the service will return.

### A1 on MacBookPro18,4 with macOS build 26C62

[Version 0.0.3](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/50bc021bc25b8461c84fa4c5fc9e2536145d7bda/native/src/Processor.cpp#L281-L308)
offered GPU audio for compatible A1 models at 48 kHz. On this specific Mac
and OS build, v0.0.4 uses CPU audio for A1 at every buffer size. Tests found
audio gaps even with a single instance. The saved GPU preference stays intact
and the CPU path adds no GPU delay. Other Mac and OS combinations keep their
existing A1 behavior.

### A2 WaveNet

The [A2 importer](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/b4770f322e9453bbed64928b0fc9b4783b1ed0c2/native/src/GpuEligibility.hpp#L149-L210)
accepts compatible standalone WaveNet and SlimmableContainer models.
The [rate tests](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/b4770f322e9453bbed64928b0fc9b4783b1ed0c2/native/tools/test-gpu-eligibility.cpp#L101-L179)
require 48 kHz in the model and its children. Host rates can differ.

At 44.1, 48 and 96 kHz, the [headless restore test](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/b4770f322e9453bbed64928b0fc9b4783b1ed0c2/native/tools/check-rig-state.cpp#L302-L352)
checks a synthetic Lite/Full pair with the saved GPU preference off and on.
It requires identical CPU audio for each tier across preferences, zero GPU
stages and zero added GPU latency. At [128 frames](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/b4770f322e9453bbed64928b0fc9b4783b1ed0c2/native/tools/test-a2-multi-instance.cpp#L20-L26),
the [four-instance test](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/b4770f322e9453bbed64928b0fc9b4783b1ed0c2/native/tools/test-a2-multi-instance.cpp#L187-L316)
checks isolated histories and continued rendering after one instance closes.

The [tested A2 revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/bd692cb0525cd19ced0f751b6e3046b2c679ec5c/native/tools/test-a2-multi-instance.cpp#L307-L316)
passed all six tier and host-rate combinations on CPU. Its private matrix
log is 1,409 bytes with SHA-256
`4af2b39cfa188339f150e8655027c5535f3959f62ca314805dd941438c9d5a9d`.
The [expanded CPU test](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/504d53e873edd681126d9d05fa653619c364b3dc/native/tools/test-a2-multi-instance.cpp#L316-L344)
then passed 36/36 cases across both tiers, all three rates and
[32, 64, 128, 256, 512 and 1,024 frames](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/504d53e873edd681126d9d05fa653619c364b3dc/native/tools/test-a2-multi-instance.cpp#L21-L30).
Its private log is 7,445 bytes with SHA-256
`1aced71334156aadf4856015ed767323032ad9e56179be98c1459c620dd19c94`.
Both tests used separate binaries from the LSTM renderer below.

[Pulp 1.319.0](https://github.com/Generous-Corp/pulp/blob/e3d16c0cebd363d1f00bffdcb79ac0c023924c36/core/gpu_audio/include/pulp/gpu_audio/gpu_audio_program.hpp#L227-L230)
rejects the `NeuralA2` program kind. The later [A2 session](https://github.com/Generous-Corp/pulp/blob/eaa993db831b98a5d0a0134548121338364d30ea/core/gpu_audio/include/pulp/gpu_audio/gpu_a2.hpp#L53-L70)
is a diagnostic for one stream. Multiple in-flight slots do not establish
multi-instance GPU execution. A2 stays on CPU in this TONE3000 revision.

### ConvNet, LSTM and Linear

The vendored NAM engine registers CPU loaders for
[ConvNet](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/b4770f322e9453bbed64928b0fc9b4783b1ed0c2/plugin/NeuralAmpModelerCore/NAM/convnet.cpp#L384),
[LSTM](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/b4770f322e9453bbed64928b0fc9b4783b1ed0c2/plugin/NeuralAmpModelerCore/NAM/lstm.cpp#L203)
and [Linear](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/b4770f322e9453bbed64928b0fc9b4783b1ed0c2/plugin/NeuralAmpModelerCore/NAM/linear.cpp#L650).
The [eligibility test](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/b4770f322e9453bbed64928b0fc9b4783b1ed0c2/native/tools/test-gpu-eligibility.cpp#L386-L394)
checks that all three lack a GPU descriptor. The [portable render test](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/b4770f322e9453bbed64928b0fc9b4783b1ed0c2/native/tools/test-nonwave-cpu-render.py#L52-L228)
uses generated 48 kHz NAM 0.7.0 files, 8,193 stereo frames and 64-frame blocks.
It runs in [macOS acceptance](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/b4770f322e9453bbed64928b0fc9b4783b1ed0c2/.github/workflows/macos-native-acceptance.yml#L93)
and [portability CI](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/b4770f322e9453bbed64928b0fc9b4783b1ed0c2/.github/workflows/native-portability.yml#L106).

| Host rate | What the generated fixtures check |
| --- | --- |
| 44.1, 48 and 96 kHz | Finite, non-silent CPU audio that changes when model weights change |
| 48 kHz only | Four distinct outputs compared with isolated renders, restored audio after the fade, and byte-identical CPU output when GPU processing is requested |

### Separate LSTM diagnostic

On 2026-12-27 a private macOS arm64 run used the 48 kHz LSTM 0.5.4 file
pinned above and an [earlier headless renderer](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/972543464e185f7ac9dcd1fcdaf9db4bb850c09c/native/tools/render-model.cpp#L513-L550)
built with Pulp 1.319.0 and Vellum 0.2.13. At each host rate, it processed
8,193 frames in blocks of up to 64. Four instances ran serially with input
[gains of 1, 0.875, 0.75 and 0.625](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/972543464e185f7ac9dcd1fcdaf9db4bb850c09c/native/tools/render-model.cpp#L456-L465). Each output differed from the others
and matched its isolated control exactly.

The restored signal followed the [25 ms fade](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/972543464e185f7ac9dcd1fcdaf9db4bb850c09c/native/src/Processor.hpp#L319)
within 3.58 × 10⁻⁹ and matched the direct render exactly thereafter.
A separate single-instance run at each rate requested GPU processing.
The renderer reported GPU unavailable and zero GPU blocks. The output
matched CPU rendering byte for byte. These [paced runs](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/972543464e185f7ac9dcd1fcdaf9db4bb850c09c/native/tools/render-model.cpp#L494-L571)
missed deadlines. The counts describe this build and run only.

| Host rate | Fade frames | Missed deadlines in 129 paced CPU callbacks |
| --- | ---: | ---: |
| 44.1 kHz | 1,102 | 90 |
| 48 kHz | 1,200 | 94 |
| 96 kHz | 2,400 | 92 |

| Private diagnostic | Bytes | SHA-256 |
| --- | ---: | --- |
| Headless renderer | 8,383,832 | `6e5caa0adf609e28c6d9c29e1beafd7f5eadb20e9a2e37c41ed6591dc9d24444` |
| JSON receipt for 24 renderer invocations | 13,129 | `7c2d8535039098e51058cba759d2ec57e4dea2055a4a542cccfabc1619a33d11` |

## Follow-up

1. Before expanding the catalog, verify the API's architecture selection
   and check actual downloads against known model bytes. LSTM has a local
   fixture. ConvNet and Linear still need representative external files.
2. Keep A2 on CPU until a compatible provider and consumer pass the
   realtime matrix and live host checks. A blocking readback cannot prove
   deadline-safe processing.
3. Verify v0.0.4 with one and four instances at 32, 64 and 128 frames.
   The larger buffers have A2 CPU regression coverage. GPU and live DAW
   qualification at those sizes remain follow-up work.
