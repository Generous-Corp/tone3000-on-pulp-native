# TONE3000 GPU release status

**v0.0.4 is on hold as of 2026-12-29 20:05 UTC.** The [public release list](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases)
showed [v0.0.3](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/tag/v0.0.3) as latest, release ID 495037724, published 2026-12-23 18:25:53 UTC. The listed installer was 97,271,215 bytes, SHA-256 `9f145e62e5f84cc73be79da6a7707520fafc4f4474ed57e3234508c5b3ff63d3`. The last reconciliation was 2026-12-26 05:41 UTC.
This ledger records a snapshot. Check the linked PRs for subsequent heads,
CI and the standing review before using any source for a build.

## Release plan

| Gate | Evidence | Remaining work |
| --- | --- | --- |
| Pulp A2 | PR 14187 is closed unmerged and superseded. The relevant A2 neural-node backend, calibration-gated admission, qualification checker and quarantine repair are merged on Pulp main at `5c78484f74c0b607da70cbb03ad5752b6d873c51`. | CPU A2 is the v0.0.4 scope. GPU A2 remains deferred until official calibration and live realtime proof. Do not infer realtime support from blocking readback. |
| Eligibility and authentication | [Eligibility](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/16) and [authentication](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/15) merged. Eight eligibility cases passed on the diagnostic build. | Verify the actual control, reason text, explicit CPU selection, unavailable provider, persistence and logout in each live host. |
| Host rates | [Rate changes](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/17) merged. | Record impulse alignment, full tail, measured and reported latency, CPU fallback and state restore at 44.1, 48 and 96 kHz. |
| Independent matrix | [Harness](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/18) merged. [Receipt checks](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/24) [merged](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/73c1919c89101216a9116c808be82728907422c6). The historical full matrix failed parity. Later arithmetic experiments are recorded below. | Run one and four independent instances at 32, 64 and 128 frames with CPU/GPU/GPU/CPU order. Require A/A agreement, per-lane residual at or below −95 dBFS, p95 callback duration within the buffer budget (0.667, 1.333 or 2.667 ms at 48 kHz, rounded here), zero deadline misses and zero unexpected fallbacks. |
| Editor and grouped execution | Vellum 0.2.13 includes [Dawn initialization](https://github.com/Generous-Corp/vellum/pull/1606) and [mixed-provider isolation](https://github.com/Generous-Corp/vellum/pull/1627). Neither proves the reported Logic warning has cleared. The Vellum owner retains the editor and grouped work. | Verify editor open, close, reopen and multi-instance behavior in Logic, REAPER and Pro Tools. Keep editor rendering separate from audio acceleration. |
| SDK | [Vellum 0.2.13](https://github.com/Generous-Corp/vellum/releases/tag/v0.2.13) is pinned by [Pulp's merged update](https://github.com/Generous-Corp/pulp/pull/14270). The [macOS shipping issue](https://github.com/Generous-Corp/pulp/issues/14167) is open. | Verify the next official arm64 SDK, tag, source, lock, provider, release provenance and shipping scan. Reject Pulp 1.309.0 through 1.312.0. A source install cannot qualify. |
| Packaging | [Validator merged](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/f45865d90fb2978d5b412dc33a0990c3dd6b963d). [Checklist merged](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/037843d694d708e00eae7b12e8288c68184c7348). [PACE layout validation](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/25) passed seven checks and is ready for independent review. [Host preparation merged](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/91e67e77bcd6e47d29ac6bbaa8d28c5a624f5676). | Repair holds, admit reviewed changes, rebuild clean Standalone, AUv2, VST3, CLAP and AAX, verify all component bills of materials and bind executable and archive hashes. |
| Signing and live tests | Astra exact-head review found the four-format package structurally clean and provenance-complete, but unnotarized. Package SHA-256 `253b14230db6294553d822649bba2ebd0d7d1208a55e89d6eb196df836f3f9c4`; size 74,000,680 bytes. `pkgutil --check-signature` and nested strict codesign pass. `xcrun stapler validate` reports no ticket and Gatekeeper rejects it as unnotarized. | Unlock the M5 login keychain session, run the approved no-Fusion PACE sign-only route for AAX, notarize and staple the final package, then rerun exact hash, stapler, Gatekeeper and live-host checks. |
| Publication | No eligible release has passed the final review. | Obtain independent release review of the final source, package and receipts. Publish only those verified bytes and verify the public URL, SHA-256, source commit, SDK, Pulp and Vellum versions. |

## Current evidence and holds

### 2026-12-29 CPU-A2 package review

- M5s package path `/Users/danielraffel/Library/Logs/tone3000-release/v004-cpu-f30ebb5/apple-only-package-no-aax-m5s/TONE3000-0.0.4-CPU-A2-Private-Test-0.0.4.pkg` exists on `m5s`. It is 74,000,680 bytes with SHA-256 `253b14230db6294553d822649bba2ebd0d7d1208a55e89d6eb196df836f3f9c4`.
- Astra exact-head review found exactly four payloads, AUv2, VST3, CLAP and Standalone, with no AAX choice or payload. The expanded package has zero AppleDouble files, zero `.DS_Store` files, zero unsafe BOM paths, zero symlinks, zero setuid/setgid files and no installer scripts. All nested Developer ID signatures and the Developer ID Installer signature validate.
- Every payload embeds `pulp-build-info.json` with source `f30ebb53f1eb366b551ec96a8cd4ff836a3a186f`, `source_git_dirty=false`, Pulp SDK 1.321.0 archive `6a31b32f0846da7576731eba28e23fc060f18947820a7c9f9c9bc90d0f457624`, Pulp source `235132f6f963a7aed8a2f1f8505a7eb780dca90f`, Vellum 0.2.13 archive `9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`, and `provenance_kind=release`. Shipping manifests contain no A2/GPU/realtime claim.
- Release HOLD remains intentional. The package has no notarization ticket and Gatekeeper rejects it as `Unnotarized Developer ID`. It must not be installed, shared or published. The next owner is M5 for one-time login-keychain approval, then the release lead reruns notarization, stapling and exact post-staple checks.
- The repository has zero open TONE3000 PRs. PR 179 merged at `72d2cc18390438c6ca89b8bbfbc6045a2d7272e`; PR 180 merged at `f30ebb53f1eb366b551ec96a8cd4ff836a3a186f`. Pulp PR 14187 is superseded and closed. No Pulp A2/GPU PR is open.

### Recovered work, 05:41 UTC

- The [status record](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/23),
  [PACE layout](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/25),
  [A2 importer](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/26) and
  [bundle reads](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/29)
  each passed seven CI checks and Astra review. They are ready for standing
  review. A2 stays on CPU. The [worker](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/27)
  and [matrix](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/28)
  still await macOS CI. The latest verified official SDK is held 1.312.0.
  The M5s agent is paused on a quota error. Coordination is unacknowledged.
- A private SDK change at `65dd17a769d0b68cd704de28ecd67f2f583ae786`
  addresses two additional Astra findings. It checks the CLI's nested
  development marker and walks path ancestors under legacy CMake policy.
  The M3 repair run reported 131 Python tests and 92 bundle contract checks
  passing. Independent gates and review are in progress. The verified
  3,966-byte transfer bundle SHA-256 is
  `c458f0c6b43e7f5a2d4fc48bfc23a1fdc94f678059c827b328ff572a5384a92e`.
- At private TONE3000 commit `5045dc842fc36205246bd8d5367b62cb14228681`,
  experimental A1 arithmetic mode 391 ran 24 trials on the pinned 48 kHz
  input. All 15 lanes met A/A and −95 dBFS parity. The worst peaks were
  −100.8326 and −100.5075 dBFS for one and four instances. GPU latency
  was 384 frames with zero fallback. The strict run failed at 1 × 32.
  In a separate diagnostic collection of 424,424 callbacks only two cells
  had no deadline misses across all four trials. Rows were recomputed
  against the original scheduled deadlines. This is not release evidence.
  Renderer (8,455,176 bytes) SHA-256
  `bdcd968143576575c44a7d2a69ff8b63180788bc1c89356498241276d7884594`.
  Report (83,733 bytes) SHA-256
  `f52b53d3bac838cc0dba7b40bd3a8a6343851ce4d1aa3b6d720161caea365639`.

| Independent instances × frames | Maximum CPU / GPU p95 (µs) | Deadline misses CPU / GPU / GPU / CPU |
| --- | --- | --- |
| 1 × 32 | 142.59 / 8.42 | 277 / 2 / 1 / 0 |
| 1 × 64 | 138.38 / 11.08 | 0 / 5 / 37 / 1 |
| 1 × 128 | 511.46 / 11.54 | 0 / 0 / 0 / 0 |
| 4 × 32 | 252.54 / 33.84 | 4 / 0 / 0 / 4 |
| 4 × 64 | 475.58 / 48.42 | 0 / 0 / 0 / 0 |
| 4 × 128 | 894.40 / 115.25 | 0 / 0 / 0 / 1 |

- Fresh processors restored real state at all three rates with the original
  model removed in a private diagnostic at `089764b5d2bd65627551067e0e709c447fb9283e`.
  CPU state (407,749 bytes) SHA-256
  `5d4d70e0e5c04c9d301e548b786748b8f39f1b7811039f4eacac555eb9d03b7a`
  and GPU state (407,753 bytes) SHA-256
  `7070705ad7f74b832c959ee69f900378b78b129b50df1db536b3f87f55d06126`
  round-tripped byte for byte. Audio qualification failed. The restored
  CPU fade differed from serial GPU startup, 44.1 kHz missed deadlines
  and the first 96 kHz impulse at frame 9600 had no usable response.
  Retain both input phases in the regression. Repeat with an aligned CPU
  reference and verify the ordinary CPU fade independently.

### Earlier checkpoints

- The [Pulp release run](https://github.com/Generous-Corp/pulp/actions/runs/51901337354)
  is pending. The official archive, source, lock, linked provider and final
  payload still need verification. The [build-info repair](https://github.com/Generous-Corp/pulp/pull/14279)
  has a private successor at `5662e2bd3fc6dfdf809ec70a193a0fd3e76a947b`.
  Correcting the missing Vellum flag in development markers passed 24 development
  and 78 release tests. Log SHA-256 values are
  `5d78f6ddb47657ed1a7e11112c4c8392df008785176e22f251c706f3dbdad926` and
  `08a1a853f25c6b0d67ba9c4d4f4c1c35e4dc581295ef03af5f26787e0334d003`.
  Development and source installs remain ineligible.
- At Pulp private commit `a2f6714a778d9adec73a7dd01540e758af3a1b57`,
  the single-stream A2 session passed 32 assertions in three cases. The
  11,084,296-byte test executable has SHA-256
  `4c4ea4debbdb65897fa0696e325955f988c40f38a4deb686a84999e8afa8cf09`.
  Astra found a later successful completion could deliver output after a
  failed block, and reset work could escape the drain barrier. Repair and
  retest those cases. The API is non-realtime and is absent from the product.
- [Matrix PR 28](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/28)
  now [charges start delay once](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/c34802f8b30c35a21970fcf8797e2bf583a2d805).
  All 26 tests passed on Python 3.9.6, 3.12.13 and 3.14.6. Astra cleared
  the revised source. CI and standing review remain separate.
- The paced worker diagnostic at private TONE3000 commit
  `0a0fc9aafd2dca2b65f1331e41410e7e77191010` matched 5,880 timing rows
  across CPU and GPU at 44.1, 48 and 96 kHz. Recalculation found zero early
  starts, deadline misses, overruns or fallback blocks. Summary SHA-256
  `85bd6382052102d54d937ce3c364fe8db42291af82669263b9688f6a95c4b825`.
  The earlier early-return pacing experiment is invalid. The rate harness
  must restore saved state into the renderer, measure the actual impulse
  response and check full tails before any rate qualifies.
- Host manifest tests reproduced moved output directories and changed input
  bundles. The remaining fixes include safe failure cleanup, missing host
  path aliases and avoiding lexical normalization across symbolic links.
  Prepared inventories never count as live DAW results.

## Recovery and next actions

- A static scan checked 33 active markers on each of four diagnostic
  executables and their four Vellum 0.2.13 providers. All eight passed.
  Six older providers each triggered six markers. The diagnostic source install
  does not qualify as an official SDK. The 42,662-byte scan report SHA-256 is
  `69ee6a8588396017a9264fda58525f3958fb271ef36c993485e31d73ff50e17a`.
- A host-manifest test replaced executables during signing identity lookup.
  All five formats could still report the prior digest after an in-place
  write. Recheck every file after identity lookup and reject missing,
  nonregular or invalid bundle metadata before using the results.
- The [A1 worker change](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/27)
  built with the macOS CI SDK, Pulp 1.302.0. The 8,284,024-byte renderer has
  SHA-256 `ada90c7691fa586f5ce69469299adbf08454f87f8cff840c15e27b9adfe73dff`.
  In two diagnostic runs, 44.1 kHz missed one deadline each for CPU and GPU.
  At 48 and 96 kHz both paths reported no misses. Recheck the partial buffer,
  all impulses, full tail and state restoration before qualifying a rate.
  The two diagnostic JSON reports have SHA-256
  `8eabede3a04492408f6f5a453891fe5c7b44ee928b413112a0133002b7e63938`
  and `802231cde6b1a2ca5b25475845077da39a719e803173ecf8b7ad0e73f8a928da`.

- The [Pulp 1.313.0 version update](https://github.com/Generous-Corp/pulp/pull/14283)
  [merged](https://github.com/Generous-Corp/pulp/commit/d7d72625dba68845680594aa26109bf8af814ce5)
  with [this lock](https://github.com/Generous-Corp/pulp/blob/d7d72625dba68845680594aa26109bf8af814ce5/pulp.lock)
  pinning Vellum 0.2.13. The lock SHA-256 was
  `208860e54180a17b7e3e72b3a6e64e4e8cbb4e3e20592dbc9720da547f1b7083`.
  No 1.313.0 release archive has
  been verified. The M5s Claude session paused on a provider quota error.
  Vellum editor and grouped execution ownership remains with M5s.
- The public v0.0.3 installer and checksum were downloaded again. The bytes
  matched the published hash. `pkgutil --check-signature` reported trusted
  notarization, `xcrun stapler validate` passed and Gatekeeper accepted the
  installer. Transcript SHA-256
  `3ecc230449976b7ac0c8e6c5e3d679a84445fcd5fda60cdf7c273eca17493bb2`.
  This is a recovery reference only. It lacks PACE wrapping.
- A short M3 worker-shadow diagnostic at 48 kHz reported 384 frames of
  latency, 30 GPU deliveries and no fallbacks. The GPU WAV SHA-256 was
  `20459cb07d8184ec5a73a524280c165fa7ac482dcb888adfcd358189422b38ee`.
  This 4,096-frame test does not qualify a full recording or a live host.

- The A2 importer rejected missing root weights and raw NUL suffixes after both
  defects reproduced. The CPU loader also rejected the trailing data after
  repair, with a byte-identical valid control. At the [importer revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/c205d99635bc6644493607e89b57096813acf6d0) in
  [the draft](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/26), the importer passed 119 synthetic cases and
  ten checks each on 24 local Lite/Full pairs. They included 20 unique factory
  models from nine presets. Binary size 392,528 bytes, SHA-256
  `b3ecd75702d4f239e56405f578421078183f0122ff398451fc25f408f09c5b1d`.
  Local receipt SHA-256 `8b1b6612e19f9565f281ae174adccc5b8bc01bc0566f0860c50c1b7adb6ca230`.
  This tests model selection and weights only. A2 remains disabled for GPU audio.
- The local Pulp provider now rejects a mismatched token slot before encoding.
  Reversed buffer allocation is covered by a regression test. The locally
  modified 11,332,000-byte test binary has SHA-256
  `41a93c1602e046b8486c6f4a534d41d39bf840dcc96f3b2054f56c93f64c0c19`.
  These changes still require independent review and admission.
- The local host inventory tools passed 25 tests on each of two Python versions.
  Five earlier prepared manifests used four diagnostic bundles and one older
  installed AAX. The checksum list hashes to
  `80e94561b598d45ca66a70ffea45f5cebf1cd68b5594859f7c218abe522ede2f`.
  No live playback was tested. The release must use a single qualified build.
- The [installer validation repair](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/20#issuecomment-8084270220)
  passed 38 native tests. It rejects the PACE signature link and nested
  metadata in the expected AAX layout. The [PACE follow-up](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/e939f65cf284cd81d9e861a7b691a584269d3964) passed 49 local tests of the expected layout.
  It still requires independent admission and verification on the final AAX. A [Pulp build-info repair](https://github.com/Generous-Corp/pulp/pull/14279)
  has a local successor at `34b30657f73835934cd3190ba42c68aa931395a1`.
  It rejected mismatched UI modes and non-boolean markers after the old code
  accepted a false marker with Vellum enabled. Four generated records passed. The original downloaded archive must
  be hashed externally, since its own digest cannot be embedded in it.
- The checklist repair separates the required independent build evidence
  from the later validation, host and publication steps. Configuration must
  still prove which imported libraries, headers and provider were used.

### M3 independent matrix, 48 kHz

This is historical, pre-change evidence from local builds, independent of
the status document's commit. The diagnostic used the pinned inputs below.
The renderer came from local TONE3000 commit
`05c290769885cfd94fbfb5630b404dba57eec26f`. The local diagnostic driver
(SHA-256 `6abc9c916a8dd326d945e4b8f23aaf1bf60b4ee6c229c13b0a994ced33ffdfa5`)
collected failures without producing a qualifying matrix summary. It used
the comparison and parity helpers from local TONE3000 commit
`c4e073f3765ed3180a3df6f3c52f3a62395b3909`. The non-distributable Pulp
source install recorded `fd38d5e0cc9c08c0d4eba7002eba9f2d1130338b` and
Vellum 0.2.13.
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

The same-backend repeats were byte-identical on every lane. GPU runs
reported 7,576 delivered blocks for one instance or 30,304 in aggregate
for four, zero fallback blocks and 384 frames of latency. The aggregate
cannot establish equal delivery on each lane. Over 969,722 aligned frames the peak residuals were −90.70,
−90.19, −85.82 and −89.37 dBFS for lanes 1 through 4 at all buffer sizes.
Lane 1 also reached −90.70 dBFS alone. The four 64-frame lanes exceeded
the limit on 298, 408, 560 and 648 samples. Investigate model arithmetic and
callback cost separately. All six
cells failed the −95 dBFS criterion. None qualifies for release.

### Recheck or repeat the historical diagnostic

The M3 evidence directory is
`$HOME/Library/Logs/tone3000-release/matrix-pacer-0350`. Keep its audio private.
In that directory, verify the saved receipt and each driver, input, executable
and library it names. This checks the original evidence without launching a host.

```sh
set -eu
cd "$HOME/Library/Logs/tone3000-release/matrix-pacer-0350"
printf '%s  %s\n' f0b5eb5573e8b109188a02e6d8720ef0dfc7f2fc657ff4dfb11f44dfb1464cfb diagnostic/diagnostic-results.json | shasum -a 256 -c -
python3 - <<'PYTHON'
import hashlib, json, pathlib
p = pathlib.Path
record = json.loads(p("diagnostic/diagnostic-results.json").read_text())
for name, expected in record["inputs"].items():
    if hashlib.sha256(p(name).read_bytes()).hexdigest() != expected:
        raise SystemExit(f"Changed input {name}")
for cell in record["cells"]:
    runs = cell["trials"]
    print(cell["instances"], cell["block"], [round(t["p95_us"]) for t in runs],
          [t["misses"] for t in runs], [t["gpu_blocks"] for t in runs],
          [t["fallbacks"] for t in runs], [round(x["peak_db"], 2) for x in cell["lanes"]])
PYTHON
```

To rerun with reserved host capacity, start in the same verified directory.
The driver needs a fresh output directory. It launches the renderer in the
order shown above, records each argument vector and saves failed cells.
Keep the original receipt. Timings and absolute paths will change on a new run.

```sh
set -eu
run=$(mktemp -d "$HOME/Library/Logs/tone3000-release/repeat.XXXXXXXX")
cp tone3000-render-model libvellum-skia-dawn-provider-d7578929598a.dylib \
   wavenet_a1_standard.nam input.wav check-gpu-parity.py compare-hosted-gpu.py \
   diagnose-matrix.py "$run/"
cd "$run"
DYLD_LIBRARY_PATH="$PWD" python3 -B diagnose-matrix.py > run.log 2>&1
python3 - <<'PYTHON'
import json, pathlib
data = json.loads(pathlib.Path("diagnostic/diagnostic-results.json").read_text())
cells = data["cells"]
expected = [(n, b) for n in (1, 4) for b in (32, 64, 128)]
if (data["scope"] != "diagnostic_only" or data["frames"] != 970106 or
        [(c["instances"], c["block"]) for c in cells] != expected):
    raise SystemExit("Unexpected diagnostic matrix")
for cell in cells:
    runs, lanes = cell["trials"], cell["lanes"]
    count = cell["instances"]
    if ([(r["trial"], r["mode"]) for r in runs] !=
            list(enumerate(("cpu", "gpu", "gpu", "cpu"), 1)) or
            [x["lane"] for x in lanes] != list(range(1, count + 1)) or
            any("error" in row for row in [cell, *runs, *lanes])):
        raise SystemExit("Missing or failed trials or lanes")
    for r in runs:
        if (r["returncode"] != 0 or len(r["waves"]) != count or
                r["callbacks"] != (data["frames"] + cell["block"] - 1) // cell["block"]):
            raise SystemExit("Incomplete renderer evidence")
        print(r["mode"], r["p95_us"], r["misses"], r["gpu_blocks"], r["fallbacks"])
    for lane in lanes:
        if lane["compared_frames"] != 969722:
            raise SystemExit("Incomplete waveform comparison")
        print(lane["lane"], lane["cpu_AA"], lane["gpu_AA"],
              lane["peak_db"], lane["above_threshold"])
PYTHON
shasum -a 256 diagnostic/diagnostic-results.json
```

### Isolating the waveform error

A separate CPU replay reproduced all 3,862,544 history-valid captured
samples byte for byte. Against a double-precision reference, the CPU
peak error was −98.634 dBFS and the GPU peak was −86.877 dBFS. The CPU
was closer on all 960 frames where CPU and GPU differed by more than
−95 dBFS. The replay report SHA-256 was
`d54d603ae5a58c86dec66e634a8f0ed7819d649af93822920229ee1f96365670`.
Compare accumulation order and activation accuracy on device before
changing the provider. Host arithmetic alone cannot qualify a GPU kernel.

A separate four-instance diagnostic at 128 frames compared the aligned CPU
shadow and GPU signals before output filtering. All four rendered files
matched the earlier GPU WAV hashes. The worst raw peak was −85.85 dBFS
on lane 3 at frame 845,113. There were 27 missed deadlines and zero fallback
blocks. The error is already present at the model output. Measure activation
and accumulation precision independently using those exact model inputs.

The local TONE3000 diagnostic commit was
`1dc0c9e26b45ecbaae1848374a051ee589eacd4c`. The instrumented renderer was
8,200,312 bytes, SHA-256
`64185667f39906d695e7d7a11823893b9db58f6876c614db782128d308be5365`.
The private 47,529,216-byte capture had SHA-256
`abe92107d3fa4596201d05b8c2e96a009704440a29b29863dd15be82b054783d`.
The alignment record had SHA-256
`832ed3a8eca34c3122fe5ba79c49a5ae45451977f462c11a1fe53146dcfa2375`.

### A1 arithmetic on Metal

Private headless experiments at 48 kHz, four independent instances and
128 frames retained the input, CPU shadow, per-lane delivery and 384-frame
alignment checks. The unchanged control reproduced the earlier capture
and four WAV files byte for byte. Across the four stereo files, changing
tap reduction and bias order reduced the count above −95 dBFS from 1,914
to 626. The best peak was still −91.21 dBFS. The first series report was
25,129 bytes, SHA-256
`4b41f0e09110c7086fedff95b25f82b225f67bb3738bc5fd297eeee378001a0e`.

At private diagnostic commit `32c293f0f99829a45bcd6b2b3a317b6f7069f4f0`,
the 8,315,912-byte renderer had SHA-256
`2b0275efbd2669405b482e5920b84236927c3fb593720c2781c8c3699253d279`.
Variant 127 combined the changed order with explicit fused multiply-add,
a separate condition product, a piecewise tanh approximation and a
reordered output projection. Peaks were −102.01, −101.07, −101.63 and
−100.81 dBFS with zero samples above the limit. There were **23 missed
deadlines**. The 2,993-byte per-run receipt SHA-256 is
`a6c71829a7f8749ecf37c1c4f0627332f350e60586bde764bfdb06d5fbdc2698`.
This is a private experiment. Isolate the smallest effective change,
coordinate the shared kernel with its owner, and repeat the entire matrix
on the landed implementation with the approved SDK.

A second private implementation at `8fb43283394c3a854a3a186b4fbadcef0a1fe8e3`
used a compact refined activation and reordered arithmetic. Variant 391
produced zero samples above the limit across four lanes with a worst peak of
−100.508 dBFS, but missed 49 deadlines. The 21,943-byte series report has
SHA-256 `cc80a4cfe1c3a9f89693bbf7c1749f64391085ad7be0447bbb189089504ab34f`.

The private worker, pacing and arithmetic projection
`5045dc842fc36205246bd8d5367b62cb14228681` produced an 8,455,176-byte
renderer, SHA-256 `bdcd968143576575c44a7d2a69ff8b63180788bc1c89356498241276d7884594`.
The first strict run stopped at one instance and 32 frames. The second GPU
trial delivered 7,576 blocks with zero fallbacks. Callback 21,616 (one-based)
started 19,500 ns late and ran 872,042 ns against a 666,666 ns budget.
It missed by 224,876 ns. Deadline log SHA-256
`2a41696906e06a1bc7307eec0cfbe69be81275e148fabb00858faaa3fb7c3d01`.
Preserve the failed run separately from follow-up data collection.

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
