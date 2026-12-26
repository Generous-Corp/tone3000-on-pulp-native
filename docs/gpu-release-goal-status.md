# TONE3000 GPU release status

**v0.0.4 is on hold.** The [public release list](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases)
showed [v0.0.3](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/tag/v0.0.3) as latest, release ID 495037724, published 2026-12-23 18:25:53 UTC. The listed installer was 97,271,215 bytes, SHA-256 `9f145e62e5f84cc73be79da6a7707520fafc4f4474ed57e3234508c5b3ff63d3`. The last reconciliation was 2026-12-26 04:01 UTC.
This ledger records a snapshot. Check the linked PRs for subsequent heads,
CI and the standing review before using any source for a build.

## Release plan

| Gate | Evidence | Remaining work |
| --- | --- | --- |
| Pulp A2 | [Provider contract](https://github.com/Generous-Corp/pulp/pull/14187) is open. The latest local Metal proof passed 3,615 assertions in six cases after two slot identity fixes. The public A2 session and product integration remain open. | Land the reviewed provider and verify model-specific equivalence, reset, isolation, fallback and deadlines. Blocking readback supplies no realtime evidence. |
| Eligibility and authentication | [Eligibility](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/16) and [authentication](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/15) merged. Eight eligibility cases passed on the diagnostic build. | Verify the actual control, reason text, explicit CPU selection, unavailable provider, persistence and logout in each live host. |
| Host rates | [Rate changes](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/17) merged. | Record impulse alignment, full tail, measured and reported latency, CPU fallback and state restore at 44.1, 48 and 96 kHz. |
| Independent matrix | [Harness](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/18) merged. [Receipt checks](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/24) [merged](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/73c1919c89101216a9116c808be82728907422c6). Every full diagnostic cell below failed waveform parity. | Run one and four independent instances at 32, 64 and 128 frames with CPU/GPU/GPU/CPU order. Require A/A agreement, per-lane residual at or below −95 dBFS, p95 callback duration within the buffer budget (0.667, 1.333 or 2.667 ms at 48 kHz, rounded here), zero deadline misses and zero unexpected fallbacks. |
| Editor and grouped execution | Vellum 0.2.13 includes [Dawn initialization](https://github.com/Generous-Corp/vellum/pull/1606) and [mixed-provider isolation](https://github.com/Generous-Corp/vellum/pull/1627). Neither proves the reported Logic warning has cleared. The Vellum owner retains the editor and grouped work. | Verify editor open, close, reopen and multi-instance behavior in Logic, REAPER and Pro Tools. Keep editor rendering separate from audio acceleration. |
| SDK | [Vellum 0.2.13](https://github.com/Generous-Corp/vellum/releases/tag/v0.2.13) is pinned by [Pulp's merged update](https://github.com/Generous-Corp/pulp/pull/14270). The [macOS shipping issue](https://github.com/Generous-Corp/pulp/issues/14167) is open. | Verify the next official arm64 SDK, tag, source, lock, provider, release provenance and shipping scan. Reject Pulp 1.309.0 through 1.312.0. A source install cannot qualify. |
| Packaging | [Validator](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/20) is in draft. [Checklist](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/21) has a [repair awaiting review](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/21#issuecomment-8084016177). [Host preparation merged](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/91e67e77bcd6e47d29ac6bbaa8d28c5a624f5676). | Repair holds, admit reviewed changes, rebuild clean Standalone, AUv2, VST3, CLAP and AAX, verify all component bills of materials and bind executable and archive hashes. |
| Signing and live tests | No eligible signed package was verified in this snapshot. Prepared manifests are inventories only. | Verify PACE on AAX, strict Developer ID signatures, notarization acceptance, stapling and Gatekeeper. Match the installed bytes to the final payload and loaded modules in all three hosts. |
| Publication | No eligible release has passed the final review. | Obtain independent release review of the final source, package and receipts. Publish only those verified bytes and verify the public URL, SHA-256, source commit, SDK, Pulp and Vellum versions. |

## Recovery and next actions

- The A2 importer rejected missing root weights and raw NUL suffixes after both
  defects reproduced. The revised diagnostic passed 113 synthetic cases and
  ten checks each on 24 local Lite/Full pairs. They included 20 unique factory
  models from nine presets. Binary size 392,528 bytes, SHA-256
  `139495634401fd4c5c798850cb91f94e04fdc5f8c009dbbd7fb02b72184adfb7`.
  Local receipt SHA-256 `4a9fc5ba3f3549321063f152778763684bc3de9de521c5480b5de98da61e1a62`.
  This tests model selection and weights only. A2 remains disabled for GPU audio.
- The local Pulp provider now rejects a mismatched token slot before encoding.
  Reversed buffer allocation is covered by a regression test. The locally
  modified 11,332,000-byte test binary has SHA-256
  `41a93c1602e046b8486c6f4a534d41d39bf840dcc96f3b2054f56c93f64c0c19`.
  These changes still require independent review and admission.
- The local host inventory tools passed 23 tests on each of two Python versions.
  The five prepared manifests used four diagnostic bundles and one older
  installed AAX. The checksum list hashes to
  `80e94561b598d45ca66a70ffea45f5cebf1cd68b5594859f7c218abe522ede2f`.
  No live playback was tested. The release must use a single qualified build.
- The intermediate installer validator rejects the PACE signature link
  and nested metadata on the expected AAX layout. Correct the PackageInfo
  checks and accept only the verified PACE layout before final validation.
  The build-info change also needs tests for SDKs without Vellum, sidecar
  links and the provenance emitted into an actual bundle.

### M3 independent matrix, 48 kHz

This diagnostic used the pinned inputs below and the updated macOS pacer.
The 8,199,272-byte renderer has SHA-256
`bffe178c95eb1d604e4ac046e3d378e0150a2049bd4e2a070fd17f96bf47df52`.
The local provider has SHA-256
`8ec77457224ea5eaab4c15b063ab595116709523f3c260a67603831483b2576c`.
The 45,410-byte diagnostic record has SHA-256
`f0b5eb5573e8b109188a02e6d8720ef0dfc7f2fc657ff4dfb11f44dfb1464cfb`.
All 24 trials completed. Each column lists results in CPU, GPU, GPU, CPU order.
Times are rounded to the nearest microsecond.

| Instances | Frames | Callback p95 (µs) | Deadline misses |
| --- | --- | --- | --- |
| 1 | 32 | 326 / 1084 / 1019 / 316 | 2 / 7546 / 7242 / 27 |
| 1 | 64 | 580 / 1093 / 1086 / 580 | 3 / 5050 / 4151 / 0 |
| 1 | 128 | 1073 / 1099 / 663 / 1083 | 0 / 0 / 0 / 0 |
| 4 | 32 | 533 / 1899 / 1899 / 546 | 329 / 18958 / 19172 / 615 |
| 4 | 64 | 1324 / 1961 / 1953 / 1237 | 1947 / 6788 / 6964 / 969 |
| 4 | 128 | 2550 / 2066 / 2010 / 2510 | 763 / 102 / 40 / 308 |

The same-backend repeats were byte-identical on every lane. Each GPU trial
reported 7,576 delivered blocks per lane, zero fallback blocks and 384 frames
of latency. Over 969,722 aligned frames the peak residuals were −90.70,
−90.19, −85.82 and −89.37 dBFS for lanes 1 through 4 at all buffer sizes.
Lane 1 also reached −90.70 dBFS alone. The four 64-frame lanes exceeded
the limit on 298, 408, 560 and 648 samples. The error persisted into the last
second. Investigate model arithmetic and callback cost separately. All six
cells failed the −95 dBFS criterion. None qualifies for release.

## Diagnostic runs and remaining work

Both runs used one A1 instance, 128-frame callbacks and an impulse followed by
silence for a full second. The CPU reference delayed the model by 384 samples.
The source installation is for diagnostics only. Matching samples cannot
override a deadline miss or fallback.

| Machine | Host rate (kHz) | CPU / GPU deadline misses | GPU fallback blocks | Added latency (frames) |
| --- | --- | --- | --- | --- |
| M3 | 44.1 | 1 / 1 | 1 | 353 |
| M3 | 48 | 0 / 0 | 0 | 384 |
| M3 | 96 | 1 / 278 | 0 | 768 |
| M5 | 44.1 | 2 / 1 | 1 | 353 |
| M5 | 48 | 0 / 5 | 14 | 384 |
| M5 | 96 | 7 / 17 | 7 | 768 |

The M3 peak residuals were −117.14 dBFS at 48 kHz and −114.29 dBFS at 96 kHz.
The M5 recorded the same peak frame in each reference and candidate pair.
The next test separates late callback starts from long processing times
while retaining the original sample clock. Both runs require repetition
on an approved SDK. M3 transcript SHA-256
`9e14f6267e303ab9bdb61b14867eb74b2006a1a9b8614028423a976eee52e123`.
M5 transcript SHA-256
`12b814bcb2a160df895b7bb161f8fa3c5885e8678fe9ea01328e0ce7aec58ef9`.
The M5 renderer was 8,182,696 bytes, SHA-256
`b914e1e9bd530daca0b14b7077ccd3f6072ebaabf3629a35897eb08c9030af78`.
The separate state test retained the GPU request at 48, 44.1, 88.2, 96 and
48 kHz. It reported three prepared GPU stages at the supported rates and
zero at 88.2 kHz. Transcript SHA-256
`11dededf40f20f36ebc2fcc72aa4f370654e190057cf75d8a2a912cf7dc5ea96`.

## Evidence from the recovery cycle

- The [merged Pulp pin](https://github.com/Generous-Corp/pulp/commit/9795f48ee766c8bda14f3ef3ec4489d59e279f19) names Vellum source `b3a316e926cab262e3c41890e8393b795f0bad4d`. The 75,520,545-byte arm64 Vellum SDK hashes to `9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`. It matches the lock.
- The [Pulp 1.312.0 SDK](https://github.com/Generous-Corp/pulp/releases/tag/v1.312.0) is 197,048,178 bytes, SHA-256 `2f99c4e7dd2e22116c62648f025b4a8b05a644b88c92ad9b8662f2f2193ed026`. It contains the older 0.2.12 provider with forbidden development markers. [Pulp's build-info change](https://github.com/Generous-Corp/pulp/pull/14279) still requires admission.
- The earlier candidate SHA-256 `eeb9feb7402ff0c58599d315669caa4e4e481f38fe28f2f818e8b7e5de78331c` is rejected. Its 181 AppleDouble members, dirty source, SDK 1.305.2, provider markers and missing AAX PACE signature preclude reuse.
- The [diagnostic source](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/3a769676b6d37bec53b1a4a00239e68b49b71107) produced a 280,768-byte eligibility test binary, SHA-256 `689d1d546a2fa73f0aff9b77c7e53390b55804f4ebff6c039b918f17a8f5af37`. It reported `GPU eligibility: 8 cases passed` against a non-distributable source install.
- The matrix inputs are the 407,452-byte A1 model, SHA-256 `ceb53469a19ce278e2235da982ae676cb8d5451a8de22a7ecc7a2617d07224d1`, and 3,880,502-byte stereo WAV, SHA-256 `dc83b0f90c0ee5032cd4147c20532296ec4e2d7a742dcf1ff57ce32134a52f80`.
- The [validator update](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/426043c6847ba1c34448da037130bac8617f6284) passed 37 tests in a clean macOS shell, transcript SHA-256 `72573eeb332c259ca6f6c3830514f5e7e74b51222f7764259bda19d29a05225b`. This includes synthetic component checks. A signed installer still needs separate verification.
- The local A2 Metal session proof at Pulp commit `f2ebbfeb3d96db773991ff542f442d8cd0c8fd1f` passed 3,330 assertions in five cases. Binary SHA-256 `43545f980871a6d7ae07ed63a11b39032a9ef31cb25545a0cc305c0bfc05585b`. The 20,146-byte receipt has SHA-256 `e3c03a3ebad6781d7479a8c80cc76dcaec39cc7f2f3381490141a52d6b19e7fe`. The integration build at Pulp commit `7d79fd3b8d9c275bc99241778efca1443e5e4f7b` produced an 11,309,792-byte test executable, SHA-256 `6f0b84f83b2384e998d257414fdc41fdbe558871c4d458890ec7bc5b163776d5`. CI and review remain separate gates.

### Reproduce the pinned stereo input

Run the block from the root of an authorized local DAWbench DSP 2026
44.1 kHz library containing
`Audio/Silky Road-Guitar-1-44.1K-24Bit.wav` (5,347,784 bytes, SHA-256
`72169a0552d0a9cfc6d97644330306c8619c3586748fca5b6c657cf01d102972`).
With FFmpeg 8.0 and libavformat 62.3.100 this produced the same 970,106
stereo frames and exact WAV hash above. The release gate requires the
matching output digest. Keep source audio and renders out of Git.

```sh
set -eu
DAWBENCH_AUDIO="$PWD/Audio"
WORK=$(mktemp -d)
INPUT="$WORK/matrix-input.wav"
SOURCE_WAV="$DAWBENCH_AUDIO/Silky Road-Guitar-1-44.1K-24Bit.wav"
printf '%s  %s\n' 72169a0552d0a9cfc6d97644330306c8619c3586748fca5b6c657cf01d102972 "$SOURCE_WAV" | shasum -a 256 -c -
ffmpeg -nostdin -n -i "$SOURCE_WAV" -ar 48000 -ac 2 -c:a pcm_s16le "$INPUT"
printf '%s  %s\n' dc83b0f90c0ee5032cd4147c20532296ec4e2d7a742dcf1ff57ce32134a52f80 "$INPUT" | shasum -a 256 -c -
python3 - "$INPUT" <<'PYTHON'
import sys, wave
with wave.open(sys.argv[1], "rb") as wav:
    if wav.getparams()[:4] != (2, 2, 48000, 970106):
        raise SystemExit("Unexpected matrix input")
PYTHON
```

## How to resume

1. Check current worktrees, upstream commits, draft and ready PRs, required checks, SDK issues, release assets and ownership.
2. Repair review holds and red checks first. Run focused tests on each repaired commit, request adversarial review and use the independent review and admission process. Verify the merge commit.
3. Pursue independent provider, matrix, rate and packaging work during bounded external waits. Recheck the SDK and editor handoff before the next build.
4. Update the evidence on each meaningful change. Keep diagnostic runs, live-host observations and signed release receipts distinct.
