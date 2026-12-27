# GPU model format support inventory

This note records the model formats exposed by the pinned `pulp-gpu-nam`
source and the current TONE3000 integration boundary. It is a follow-up lane
for v0.0.4 and does not change the release claim.

## Source inventory

The audit used `pulp-gpu-nam` commit
`e573c6d4a851c4b687f23f0864767e0ed2089a3d`. The relevant dispatch source is
`src/nam_runtime.hpp`, SHA-256
`8176dd7ae2b938bcb7df5f921040ea649c20fbe0bb309427bf4f7d9de7cc1071`.
Its CMake toggles expose these loaders:

| Architecture | File family | Source runtime path | GPU eligibility in that source |
| --- | --- | --- | --- |
| WaveNet (A1) | `.nam` | `NamModel` | Fused GPU path |
| WaveNet-A2 | `.nam` / SlimmableContainer shape | `NamA2` | CPU runtime in this source |
| ConvNet | `.nam` | `NamConvNet` | CPU runtime in this source |
| LSTM | `.nam` | `NamLstmModel` | CPU runtime in this source |
| Linear | `.nam` | `NamLinearModel` | CPU runtime in this source |

The source also contains a Keras/JSON toggle in its CMake configuration, but
`NamRuntime::Arch` and its dispatcher do not expose a Keras architecture. A
Keras model therefore needs a separate loader and proving tests before it can
be offered as a supported download.

The checked-in sample models are `example.nam` (WaveNet),
`wavenet_a1_standard.nam` (WaveNet), and `lstm.nam` (LSTM). Their SHA-256
values are respectively
`66bda2b379289eff079c0755588bc9a92760654d9cc9af1b97cf30d0e92b167d`,
`ceb53469a19ce278e2235da982ae676cb8d5451a8de22a7ecc7a2617d07224d1`, and
`df9f78c49f49c2bb32411df47e3f53746075adb206b92d017e06379d1e56234a`.
The sample WaveNet files declare 48 kHz or omit the field. The LSTM sample
declares 48 kHz.

## Current TONE3000 boundary

The current TONE3000 source accepts A2 model containers for CPU playback and
reports A2 as CPU-only. Its GPU descriptor path accepts compatible A1 WaveNet
models only. A2 validation currently requires a 48 kHz model contract. The
existing rate and lifecycle tests cover classification at 44.1, 48 and 96 kHz,
but those parser checks do not establish GPU execution or a live-host receipt.

That boundary is intentional for v0.0.4. Downloading a model that the plugin
can parse is not enough to claim GPU support. Each new architecture needs a
runtime implementation, a capability/eligibility policy, sample-rate
qualification, one/four-instance measurements, and live host receipts.

## Recommended follow-up order

1. Keep A1 WaveNet as the only public GPU-download class for v0.0.4.
2. Finish the corrected Pulp shared-I/O/A2 provider integration first. Do not
   infer A2 realtime support from a blocking-readback or CPU probe.
3. Add ConvNet, Linear, and LSTM download eligibility only after their existing
   CPU loaders are wired into TONE3000 and their 44.1/48/96 kHz behavior has
   exact receipts.
4. Treat Keras/JSON as a separate adapter project. The source toggle alone is
   not a runtime contract.
5. Benchmark each architecture at one and four instances across 32, 64, 128,
   256, 512 and 1024 frames. Publish a GPU claim only for architectures with a
   measured, deadline-safe GPU path.

This document records source inspection and design scope only. It is not a
release artifact, package, signing receipt, or live DAW verification.
