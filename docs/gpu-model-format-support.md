# GPU model format support inventory

This note records the model formats exposed by the pinned `pulp-gpu-nam`
source and the current TONE3000 integration boundary. It is a follow-up lane
for v0.0.4 and does not change the release claim.

## Source inventory

The audit used `pulp-gpu-nam` commit
`e573c6d4a851c4b687f23f0864767e0ed2089a3d`. The relevant dispatch source is
[`src/nam_runtime.hpp`](https://github.com/danielraffel/pulp-gpu-nam/blob/e573c6d4a851c4b687f23f0864767e0ed2089a3d/src/nam_runtime.hpp),
lines 70-108 for the architecture enum and names and lines 349-402 for the
`.nam` dispatcher. Its SHA-256 is
`8176dd7ae2b938bcb7df5f921040ea649c20fbe0bb309427bf4f7d9de7cc1071`.
Its CMake toggles expose these loaders:

| Architecture | File family | Source runtime path | GPU eligibility in that source |
| --- | --- | --- | --- |
| WaveNet (A1) | `.nam` | `NamModel`, `Arch::WaveNet` ([runtime lines 75-107](https://github.com/danielraffel/pulp-gpu-nam/blob/e573c6d4a851c4b687f23f0864767e0ed2089a3d/src/nam_runtime.hpp#L75-L107)) | Fused GPU path |
| WaveNet-A2 | `.nam` / SlimmableContainer shape | `NamA2`, `Arch::WaveNetA2` ([runtime lines 99-101](https://github.com/danielraffel/pulp-gpu-nam/blob/e573c6d4a851c4b687f23f0864767e0ed2089a3d/src/nam_runtime.hpp#L99-L101)) | CPU runtime in this source |
| ConvNet | `.nam` | `NamConvNet`, `Arch::ConvNet` ([runtime lines 102-104](https://github.com/danielraffel/pulp-gpu-nam/blob/e573c6d4a851c4b687f23f0864767e0ed2089a3d/src/nam_runtime.hpp#L102-L104)) | CPU runtime in this source |
| LSTM | `.nam` | `NamLstmModel`, `Arch::Lstm` ([runtime lines 93-95](https://github.com/danielraffel/pulp-gpu-nam/blob/e573c6d4a851c4b687f23f0864767e0ed2089a3d/src/nam_runtime.hpp#L93-L95)) | CPU runtime in this source |
| Linear | `.nam` | `NamLinearModel`, `Arch::Linear` ([runtime lines 96-98](https://github.com/danielraffel/pulp-gpu-nam/blob/e573c6d4a851c4b687f23f0864767e0ed2089a3d/src/nam_runtime.hpp#L96-L98)) | CPU runtime in this source |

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

## Current TONE3000 boundary

The repository's A2 descriptor and parser accept A2 model containers for CPU
playback and report A2 as CPU-only. Its GPU descriptor path accepts compatible
A1 WaveNet models only. A2 validation requires a 48 kHz model contract. The
repository evidence for these enforcement boundaries is pinned below; the
parser tests vary both the root and child sample-rate fields, accept 48 kHz,
and reject 44.1 and 96 kHz. Separate host tests must exercise 48 kHz models at
all three host rates. These parser and rate-classification checks do not
establish GPU execution or a live-host receipt.

The headless rig test now restores a synthetic 48 kHz A2 model at 44.1, 48
and 96 kHz. For Lite and Full it compares CPU audio sample for sample with
the saved GPU preference off and on, including the initial fade and an
edited block's gain ramp. Each case requires zero GPU stages and zero
added GPU latency. Pulp v1.318.0's
[program validation](https://github.com/Generous-Corp/pulp/blob/27cac10bc3b2db6323a75b931d91a511b0e99b31/core/gpu_audio/include/pulp/gpu_audio/gpu_audio_program.hpp#L227-L230)
rejects the NeuralA2 kind, and its
[public neural model request](https://github.com/Generous-Corp/pulp/blob/27cac10bc3b2db6323a75b931d91a511b0e99b31/core/gpu_audio/include/pulp/gpu_audio/gpu_neural_model.hpp#L65-L80)
has only a WaveNet session setting. A2 GPU playback still needs a public
provider contract and a compatible consumer.

### TONE3000 source and test evidence

The A2 implementation checks the root and child sample rates and returns the
CPU-only classification in [`native/src/GpuEligibility.hpp`](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/87379755729cd553c968dd03e2a4c16031187194/native/src/GpuEligibility.hpp#L145-L194)
and [`native/src/GpuEligibility.hpp`](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/87379755729cd553c968dd03e2a4c16031187194/native/src/GpuEligibility.hpp#L248-L312).
The focused test asserts A2 CPU-only behavior, the 48 kHz import contract, and
44.1/48/96 kHz root and child-rate classification in
[`native/tools/test-gpu-eligibility.cpp`](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/87379755729cd553c968dd03e2a4c16031187194/native/tools/test-gpu-eligibility.cpp#L130-L163).
It also checks that a valid A1 is GPU-eligible while LSTM and malformed or
wrong-rate models are not ([same test](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/87379755729cd553c968dd03e2a4c16031187194/native/tools/test-gpu-eligibility.cpp#L321-L342)).

The vendored NAM source registers the ConvNet, Linear, and LSTM CPU config
parsers at [`convnet.cpp`](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/87379755729cd553c968dd03e2a4c16031187194/plugin/NeuralAmpModelerCore/NAM/convnet.cpp#L372-L385),
[`linear.cpp`](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/87379755729cd553c968dd03e2a4c16031187194/plugin/NeuralAmpModelerCore/NAM/linear.cpp#L639-L650), and
[`lstm.cpp`](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/87379755729cd553c968dd03e2a4c16031187194/plugin/NeuralAmpModelerCore/NAM/lstm.cpp#L190-L204).
Those registration and parser checks are source-level evidence only; they do
not claim a TONE-owned load/render proof or GPU support.

That boundary is intentional for v0.0.4. Downloading a model that the plugin
can parse is not enough to claim GPU support. Each new architecture needs a
runtime implementation, a capability/eligibility policy, sample-rate
qualification, one/four-instance measurements, and live host receipts.

## Recommended follow-up order

1. Keep A1 WaveNet as the only local-load GPU eligibility candidate for
   v0.0.4. The catalog request path still asks for architecture 2 for NAM
   records, so catalog responses and local descriptor eligibility must be
   tested separately rather than inferred from one another.
2. Finish the corrected Pulp shared-I/O/A2 provider integration first. Do not
   infer A2 realtime support from a blocking-readback or CPU probe.
3. The vendored NAM source registers ConvNet, Linear and LSTM CPU parsers, but
   this document does not claim a TONE-owned load/render proof for them. Add
   download eligibility only after each loader has a
   TONE-owned mono 48 kHz load/render proof, catalog-selection coverage and
   exact 44.1/48/96 kHz receipts. These CPU paths do not establish GPU support.
4. Treat Keras/JSON as a separate adapter project. The source toggle alone is
   not a runtime contract.
5. Keep the v0.0.4 release matrix at one and four instances across 32, 64 and
   128 frames. Benchmark 256, 512 and 1024 frames as optional follow-up work.
   Publish a GPU claim only for architectures with a measured, deadline-safe
   GPU path.

This document records source inspection and design scope only. It is not a
release artifact, package, signing receipt, or live DAW verification.
