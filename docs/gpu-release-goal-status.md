# TONE3000 GPU release status

## 2027-01-01 v0.0.5 requires measured A2 Lite and Full delivery

The [current product source](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/f476168535e338b0d624845b0cec4ae95c1a4986/native/src/A2Host.hpp#L175-L204)
contains this sequence in `native/src/A2Host.hpp` at revision
`f476168535e338b0d624845b0cec4ae95c1a4986` (lines 183 to 204, excerpt):

```cpp
    if (const auto held = priorFailure(id); held != TimingSelectionReason::selected)
      return refuse(timingSelectionReasonName(held));
    const auto approved = approvedDigest(id);
    if (id.empty() || approved.empty()) return refuse("no_record");
    const auto record = loadA2CalibrationResource(kind);
    if (record.status == A2CalibrationResourceStatus::Absent) return refuse("no_record");
    if (record.status != A2CalibrationResourceStatus::Loaded || record.recordId != id ||
        pulp::runtime::sha256_hex(reinterpret_cast<const std::uint8_t*>(record.bytes.data()),
                                  record.bytes.size()) != approved)
      return refuse("unreadable_record");
    const auto calibration = read_gpu_a2_calibration(record.bytes);
    if (calibration.refusal != GpuA2Refusal::None)
      return refuse(gpu_a2_refusal_name(calibration.refusal));
    if (!calibration.calibration) return refuse("unreadable_record");
    // Both CPU opt-in and GPU preparation require the same approved bytes,
    // tier kind and measured schedule. No model bytes are needed for selection.
    const std::string_view tierId = kind == A2CalibrationKind::Lite ? "lite" : "full";
    const auto selected = selectApprovedTiming(measuredTimingApprovals(), id, approved, tierId,
                                               rate, prepared.host_block_frames, runtime.lead);
    if (!selected) return refuse(timingSelectionReasonName(selected.reason));
    GpuA2HostSetup setup{};
    if (!selected.timing.applyTo(setup)) return refuse("no_callback_timing");
```

In that excerpt, a recorded prior failure is checked before the approval, and
a missing approval or absent resource returns `no_record` before
`read_gpu_a2_calibration` is called. Lines 200 to 204 then require an approved
measured timing selection and callback timing before GPU setup. This entry
does not claim that these paths were executed; runtime ordering and GPU
admission on a release target remain pending verification. The
[timing input schema](a2-measured-timing-input-schema.md) records the earlier
MacBookPro18,4 / 26C62 tier refusal.

The next step is to run the [Pulp 1.333.0 calibrator](https://github.com/Generous-Corp/pulp/blob/ea830d94af0ac49c5d88d86804153b318785a8be/tools/gpu_a2_calibrate/main.cpp)
on the release target for each tier. Retain every failure. Each tier needs
12 passing calibration cells and 18 plugin trials covering one and four
independent processors at 44.1, 48 and 96 kHz with 32, 64 and 128 frames.
Follow the [timing evidence requirements](a2-measured-timing-input-schema.md).
The five-format diagnostic build and private blocking probe provide no
release qualification. Live receipts, signing and publication remain open.

The [AAX sign-only policy](aax-copy-protection.md) requires PACE verification.
Three tests passed on the source above with
`PYTHONPATH=tools/release python3 -B -m unittest -v tools.release.test_validate_v004 -k sign_only`.
The [transcript](release-evidence/receipts/v005-sign-only-policy-20270101.log)
is 572 bytes, SHA-256
`b7d218cf67921f28fef20f86b1030036dec361b603ab84508f67aa0e9fa3a4ab`, and
records only the three test names and their pass results. Which vendor-output
inputs those tests exercise is not established here and remains pending
verification against the test bodies.
Verify the PACE signature on the staged AAX bundle and again on the
expanded package payload. Sign the installer with Developer ID Installer.

## 2027-01-01 benchmark verdict diagnostics repaired

The benchmark diagnostic repair was steward-merged through PR 292 at exact
PR head `75ec7895e778236a629008c231470cd7d4754127` as merge commit
`35534de138634f2793dfb8eea7684434adb0965b`, onto base
`874439dace9efd6124c56d4b70c5a3de0bd57d71`. The initial implementation was
`0e1f8dc6ef235ff8fa78c684b80e4a3eb52c0126`; the merged head also accepts
optional renderer GPU timing telemetry. `native/tools/compare-hosted-gpu.py`
now writes schema version 2 verdict data for every completed one/four-instance
and 32/64/128-frame cell, including explicit `GPU useful`, `GPU not useful` or
`inconclusive` decisions, exact reasons, process CPU/RSS deltas, callback
p95/p99/max, latency delta, scope, host identity and source-commit metadata.
Positive `GPU useful` requires passing aligned audio/A-A, deadline/fallback,
latency, aggregate CPU and measured GPU execution-time gates. Model load count
and model sharing remain explicitly unmeasured.

Malformed or failed cells remain fail-closed and abort without a summary. Zero,
negative, missing, boolean, string or float process metrics reject the run. The
focused suite passed 38 tests and the VST3 comparison suite passed 26 tests.
Astra returned exact-head PASS after the fail-closed repair. File SHA-256 values
are `7c8df13a1884b094f44564e2679930cf0aff4bf9b3b1d97b19ad575a894be7c7` for
`docs/gpu-evaluation.md`,
`88f2175d3629ad3a71bebd036a6ea748651671bb327184202a5a755f1365747d` for
`native/tools/compare-hosted-gpu.py`, and
`b949b7eafa473bb2c75812cbb63976eb40c4cb6ff8997ae3fa663e9c1aef8f44` for
`native/tools/test-compare-hosted-gpu.py`. This is merged diagnostic tooling.
It does not establish A2 realtime support, live DAW behavior, shared-model
reuse, signing, notarization or publication.

## 2027-01-01 clean release-preflight suite

On clean `origin/main` at `4b65c588dc63409661141938b3bc2d9df93da97e`, the
release preflight command
`PYTHONPATH=tools/release python3 -B -m unittest -v test_a2_provider test_distribution_resources test_stage_v004 test_verify_v004_publication`
passed 121 tests with one documented native-BOM skip. The exact transcript is
`docs/release-evidence/receipts/t3k-release-preflight-20270101.log`, 19,279 bytes,
SHA-256 `83850d4be4f7f47a6c7d3c9dd6dbe4453cf87d8939666483e7fd5251c1462915`.
This proves local staging, refusal and publication-verifier behavior only. It
does not provide A2 calibration, signing credentials, live-host receipts or
publication authority.

## 2027-01-01 PR288 merged and matrix metrics made fail-closed

PR 288 was reviewed at exact repaired head
`0b1586e48c38b43452a414558564e2ce951546d3` and merged by the steward as
`16dc496d547bd59f66401114b70485647834a326`. It adds process-level CPU and RSS
fields to every paced CPU/GPU matrix trial by invoking the existing renderer
`--metrics` output. Missing, malformed, boolean, non-integer and negative
metrics now reject the run before `summary.json` is written. The focused
synthetic suite passed 32 tests, and all seven required CI checks were green.

The reviewed files are `native/tools/compare-hosted-gpu.py` at SHA-256
`4e7a21e52d3d886095e8c1522f0ebec899f5a19ebda4faaadadb17ab1e0c034e`,
`native/tools/test-compare-hosted-gpu.py` at
`f7e2b0f91920219c82b7d204bb2441ed7b426dc68419c0479de65e6f01840ae3`, and
`docs/gpu-evaluation.md` at
`84927e37e3f6e295eb3df3634d1736e06815b3c132c10bc7d0e734e4d3fab318`.
Astra returned an exact-head PASS after the repair. This improves future
workload decisions but does not establish A2 realtime support, shared-model
reuse, signing, live-host behavior or publication.

## 2027-01-01 bounded external-dependency sweep

The read-only M5s/Pulp/PACE sweep found no active TONE3000 A2 build and no
corrected A2 provider, calibration or timing handoff. The M5s pilot checkout is
detached at `ba85fe0f135f9ae1ce0d5c12af4df890ddf0a9cd`; its README still limits
GPU support to compatible A1 WaveNet captures, with A2 NAM, cabinets and IRs on
CPU. Keep A2 realtime unclaimed.

Pulp v1.333.0 is public. Its annotated tag object is
`4d070ade1d352c016be08ec62a8dcc372606e658` and it points to source
`ea830d94af0ac49c5d88d86804153b318785a8be`. The earlier sweep identified
[the calibration reader](https://github.com/Generous-Corp/pulp/pull/14330)
but did not note the reader call in `A2Host.hpp` quoted above. The SDK also contains the
[A2 streaming backend](https://github.com/Generous-Corp/pulp/blob/ea830d94af0ac49c5d88d86804153b318785a8be/core/gpu_audio/src/detail/a2_streaming_backend.hpp).
Availability of these interfaces alone does not prove delivery.

The earlier signing check only tested one local credential location.
The signing owner must verify the established sign-only route using the
approved credential source. Fusion configuration is unnecessary.

## 2026-12-31 PR284 merged and benchmark harness rerun

The steward merged PR284 at exact reviewed source head
`b46e1ed3f555e106cd634f3113f61f3f5424426f` as merge commit
`3d864f14b587d642cb1e375cd56d86e2bcdf47b8`. Astra returned an exact-head
PASS, and all seven required checks were green before admission.

From that merged source, the reusable benchmark harness passed 35 benchmark
checks, 64 GPU-rate checks and 29 hosted-GPU comparison checks. The retained
transcript is
`docs/release-evidence/receipts/v005-postmerge-benchmark-20261231.log`,
481 bytes, SHA-256
`f66742f18a4e491a531627735bf15b48879826f71595fc907bc3b5ab04889b3d`.
These are harness checks only. They do not establish a same-host product
performance claim, A2 realtime GPU support, signing, live DAW behavior or
publication.

## 2026-12-31 provenance and diagnostics repairs in flight

The five-format diagnostic receipt was repaired at source head `ba9eb6a67529d03b2aae924911e07f5917eb2ea3`.
The current PR284 ledger head is `e922f4db` and includes the merged timing-label
repair record below. The previous ledger-only head was `88aa9832`. It now binds Vellum 0.2.16 to source commit
`7e34218e2b8d48c04fedac31e7374fee9d87382c` and metadata SHA-256
`b5f4b64c470f77e331f8a9c874b54d5163aadc351634d5ae47bc3452a9e2a546`.
The receipt SHA-256 is `4651f6daac1f5107a6595e3afad5ae0183f7798fae94602752b33b06427489bc`. The receipt also records annotated tag object
`df2b614b72f2be1d24d3c6ad560aae1fd1f303e9`.
This remains unsigned diagnostic evidence and does not establish A2 realtime
support or release readiness.

PR 286 separately repairs ambiguous callback timing labels at exact head
`7b22d233026f5251a1cc0b070f455225b5cb7cc3`. Its governed test executable
SHA-256 is `acd420c9ee127945dbd03d7f0fc9ebb40533d622d512f484fde67416ed676c85`,
and its output log SHA-256 is
`61e234976e353544343e95adce081c4c727d42b7fa0266a7fb9b1f22b532cfed`.
The test passed all nine rate/block cells. The output now distinguishes
`shortest_gap_callbacks` from `max_blocks_per_callback`, so callback-gap and
block-count measurements cannot be misread as one range. The standing reviewer
approved the exact head, and the steward merged PR 286 as
`40075969301b04e9237805043bdf43b32a36207c`.

## 2026-12-31 Astra receipt for PR284 head 64d138a3

Astra returned an exact-head PASS for PR284 at head
`64d138a3949e5cafc00c2d1de516d721d8639a1c`. The receipt is
`docs/release-evidence/reviews/pr284-astra-exact-head-pass-64d138a3.md`,
1,051 bytes, SHA-256 `5c53b8b75ca53cfed516a7e6b2eaa10f7b3d0e9210f879d8f602e1fe60f0808d`. It verified the four-format receipt and
found no actionable HOLD. A fresh exact-head review is required for the later
head that adds the five-format diagnostic receipt below.

## 2026-12-31 five-format AAX diagnostic build

A governed arm64 Release build also completed with the locally available AAX
SDK at `/Users/danielraffel/SDKs/avid/aax-sdk/current`. Standalone, AUv2, VST3,
CLAP and AAX bundles passed the build relocatability checks. The retained
receipt is
`docs/release-evidence/receipts/v005-corrected-five-format-build-20261231/receipt.md`,
1,821 bytes, SHA-256
`4651f6daac1f5107a6595e3afad5ae0183f7798fae94602752b33b06427489bc`. The
receipt now binds Vellum 0.2.16 to source commit
`7e34218e2b8d48c04fedac31e7374fee9d87382c` and records the release metadata
hash. This is unsigned diagnostic evidence. It has no PACE or Apple signature, no Fusion or
wraptool processing, no calibration or timing approval, no live-host receipt
and no publication authority.

## 2026-12-31 corrected SDK four-format diagnostic build

From merged source `e01c67d3fafb1c953b8cf7a7327c3e78d75e5306`, a governed arm64
Release build completed for Standalone, AUv2, VST3 and CLAP with Pulp 1.333.0
and Vellum 0.2.16. The retained receipt is
`docs/release-evidence/receipts/v005-corrected-four-format-build-20261231/receipt.md`,
1,557 bytes, SHA-256
`e021742081416d21ac253b614a16badb515b72c0b2ba0e8cabaca807b03a338f`. Its
build log, control-scan log, focused-test log, four-format manifest and SDK
preflight log retain the exact hashes and executable hashes. This is unsigned
diagnostic evidence with no AAX bundle, no calibration or timing approval, no
live-host receipt and no publication authority.

## 2026-12-31 Astra receipt for PR284

Astra returned an exact-head PASS for draft PR284 at head
`a17053bc125253fec0d278f2af804a9cdc3f1f90`. The review checked the recorded
PR281 and PR282 heads, their merge commits and seven green checks. It found no
actionable HOLD and confirmed that the ledger makes no A2 realtime, live-host,
signing, notarization or publication claim. The local receipt is
`docs/release-evidence/reviews/pr284-astra-exact-head-pass.md`, 1,030 bytes,
SHA-256 `097c58c8fbab2c1a527a450b9647ab824f54966b8f04da3b0cb552c0286d3ae2`.
The PR remains draft and unarmed pending the standing reviewer and steward.


[Public v0.0.4](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/tag/v0.0.4)
is still the latest release. The existing v0.0.5 tag object `2b21ab860e1b4472e01f8bab202349fa197058fc`
points at [an earlier candidate](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/c5f4044e73f998a5589a87d6ec03b9e3b1c6d42f).
It predates the account and Settings repairs. Keep its receipts separate.
A successor needs a distinct, reviewed source reference and new signing,
notarization, stapling, Gatekeeper and live Logic, REAPER and Pro Tools checks
against the same installed bytes. No v0.0.5 publication is recorded.

### 2026-12-31 exact-head review and worker-plan checks

Merged [PR 281](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/281)
was reviewed at exact head
[`6b28b86eef68c1de8b9e20bb88bd4ffef7caaa6f`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/6b28b86eef68c1de8b9e20bb88bd4ffef7caaa6f)
for the long-IR scheduling repair. All seven CI checks are green, including
native macOS acceptance, Linux, Windows and the three static-analysis jobs.
The standing reviewer admitted that exact head and the steward merged it as
`60a0e5f9f50b6aeae69cce5cfc819faf324449d4`. An independent C++23 check of the
36-cell worker plan passed with
the message `A2 worker trial plan checked 36 cells, priority order, rounding,
phase, and bounds`. Its test executable SHA-256 is
`9d816ea40c6db721e93d1110c5bad7ddc712dce4a32662046c81ce188269cc66` and its
one-line output SHA-256 is
`a6a4c4fa70107976a1dde81b19a2d1b457291c550d18b4bb75059969ff84f669`.
A fresh Codex exact-head review reported no actionable findings. The review
transcript SHA-256 is
`6619a292e0386fcde9f00f672e783fdf55edaeda738bfb0fc813544010721b87`.
Astra also returned an exact-head PASS for this revision. Its review receipt
SHA-256 is
`3f0267c71f5ac96b29d4645134b5d06fb07319e4e8e28ac28b8100cbb0c3d918`.

The initial [PR 282](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/282)
head
[`f6ef108682419757c4bd181907ed70b7b19332a0`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/f6ef108682419757c4bd181907ed70b7b19332a0)
for the bytes-only A2 worker-review verifier was superseded by the coverage
repair recorded below. Its focused command
`PYTHONPATH=tools python3 -B -m unittest -v tools.release.test_a2_worker_review tools.release.test_a2_measured_timing tools.release.test_stage_a2_timing tools.release.test_verify_v004_publication`
ran 121 tests with one documented incremental-build skip and no failures.
The transcript SHA-256 is
`94e41cee3567c19009988523ce4dd00296b98496fe8bdf7667e7bc47ea3950e5`.
The initial Astra review receipt SHA-256 is
`ffa8df73afcbc9bf3e6b5d3d007ed82309a0726c2c7c109b38d807d264794319`.
The repaired head's exact verifier receipt SHA-256 is
`01ca3b12642a97ad79145e0524ae22ea061ed928ed454fcb822eb22461c0bba4`, its
expanded test receipt SHA-256 is
`11b9f899f94fa1dbf81d6c3c821393b7753787fb157307db98bffaedc866385e`, and
the governed build log SHA-256 is
`9c2b7155333d9df11dc4a14f725ab29bbf52bcafe5b082c6b5fc92b9374cb0de`.
PR 282 was merged after the repaired exact-head review as recorded below.
These plan and verifier tests are
provenance and fail-closed checks only. They do not provide calibration bytes,
admit a realtime GPU stream, or establish A2 realtime support, live-host
behavior, signing, notarization or publication.

### 2026-12-31 PR 282 coverage repair and exact-head review

PR 282's blocking review finding was repaired at exact head
[`178f39b4b1821a4122b1b903c666e3d62b670339`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/178f39b4b1821a4122b1b903c666e3d62b670339),
with `origin/main` merged as parent `aa9dbb47fe8ed1586d9ad3587bebc166cc406653`.
The verifier now independently requires all nine rate/block windows, both lane
records, all nine four-instance calibration cells and the three 128-frame
single-instance baselines for each tier. The focused worker and release suite
ran 123 tests with one documented incremental-build skip and no failures. Its
transcript SHA-256 is
`c4d47f9388daa5ee2161593d5591482cb5c59c3e06c70cc7241b872b770ab489`.

Astra returned an exact-head PASS for `178f39b4b1821a4122b1b903c666e3d62b670339`.
The Astra receipt SHA-256 is
`1aaa3ae5de68e327660fb9a08aa730d9f3550345e6ef25ed9fcf54b5f24d3bcb`.
At this update, CodeQL, native macOS, Linux, Python, C/C++ and Actions checks
are green. Windows x64 acceptance has now completed successfully, so all seven
checks are green. The standing reviewer has now APPROVE exact head
`178f39b4b1821a4122b1b903c666e3d62b670339`, and the required `review-verdict`
is successful. The steward merged PR 282 at
`e01c67d3fafb1c953b8cf7a7327c3e78d75e5306` on 2026-12-31 21:59 UTC. The
reviewed worker repair is now on `origin/main`. This repair
strengthens evidence validation only and does not provide calibration bytes,
admit a realtime GPU stream, or establish A2 realtime support, signing,
notarization or publication.

### Rebuilt all five formats from merged main at 14:43 UTC

The governed arm64 build on M3 completed 249 steps at the
[merged source](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/9bb8972284f5794a14313f635fc7e246dcad710c).
Pulp 1.333.0, Vellum 0.2.16 and the registered catalog configuration passed
preflight. Each executable passed the marker and client checks. The
test build is unsigned, without calibration records or timing approvals.

| Product | Executable bytes | SHA-256 |
| --- | ---: | --- |
| Standalone | 8,608,568 | `00bdde4981a438ecefee9205a7ef3abdbcb6cb31d02cf51b752ef12bce7c1905` |
| AUv2 | 6,655,352 | `1e527cba64620a3ad6b42a6fcaf66c645ded424abee641d9ec4dd392f9801165` |
| VST3 | 6,694,296 | `5474e5136b66fb455410c6b0a80f18decb32ad889d44a40ee04fcadf43c3ce3d` |
| CLAP | 6,731,880 | `e3195d87c9976a38852d8822c5ce72e0cce86b542d308e038000d89ce7c19f88` |
| AAX | 7,678,728 | `79bfd794bcef1d7f7e3a659eeda98e7763165ee7ad08c1b1818b144d153a0161` |

All 28 follow-up tests passed, including remembered account restore,
catalog navigation and retry, Settings, Escape, SPREAD, lifecycle,
eligibility, the CPU matrix and protection after GPU misses.
Executable hashes matched before and after. Build log SHA-256
`0a759e606bfdab03241291e88ec436ea1df734f2c3a335575f2d03156e6d8d22`.
Acceptance log SHA-256
`b44c36c3f7dd81e95058d863dbd012a4cbc6197bc2f949be3be9e1a3993d6860`.

The original app PNG has SHA-256
`26a3b85d670cf9327a65ad75dd6a9ff45037f7352b8f47c0822285473b74ac85`.
The new Standalone, AU, VST3 and CLAP icon files match the installed
Standalone icon, SHA-256
`89956d9e94353a6f91d4bb44376dc74d6a82c6e6b3e4daea7435bf304e31742c`.
macOS showed the same file icons as upstream v0.0.14 for all five
formats. The original CLAP embeds CLAP artwork, and its AAX contains
T3K artwork. The preview embeds T3K artwork in CLAP and leaves the
AAX icon to Pro Tools. The running app's Dock icon remains unverified.

### Merged SDK and provider refusal checks at 14:38 UTC

The [Pulp 1.333.0 approval](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/9bb8972284f5794a14313f635fc7e246dcad710c)
passed all seven checks and merged. Each of its five files matches the
reviewed revision. Both files in the [Dawn harness merge](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/358446001311e480a87580579f02c3492fd4618f)
also match the reviewed contents.

M3 built the private worker test with the official SDK. The SDK and the
product adapter both reported `no_record` for the missing calibration.
The SDK rejected an unreadable record. Missing files also failed.
The 1,670,016-byte executable had SHA-256
`c5307695ee228fbbdb90c0d468786e5b0223a479399f09692939f0102d34b63b`.
Log SHA-256 `a16b45b7218ff87aa3c74e745022794162ffc1113739948dedf1b6f3ed740eaf`.
The refusal tests exercised no admitted GPU stream. Both real calibration
records are required before the worker can produce usable measurements.

The [shared Standalone callback proposal](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/277)
passed Astra review at the [tested revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/abdd9027fb3a6a74aebb4260923c55edbfed93ac).
The [minimum supported SDK](https://github.com/Generous-Corp/pulp/blob/v1.300.3/core/audio/include/pulp/audio/buffer.hpp#L74)
supports the channel check. After adding null array and null channel
tests, all 36 CPU comparisons passed again. The 4,811,488-byte executable
had SHA-256 `b01803f9147db5ad6c894deea20098ebe8129fd2e7017917ce6a7ff27e109d53`.
Log SHA-256 `ccdb07a55d5a363de7dbd0e9c5f05edf4b9e7ec1293a86bb8e58adf980d86a23`.
The helper has no live audio-device receipt. The M5 interval ending at
14:34 UTC never reached the agreed load threshold. No job was paused.

### Shared callback and SDK review at 14:26 UTC

The [SDK proposal](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/276)
passed Astra review at the [tested revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/632158fb87cb57b4a8581a27ab5ff7599b6962cf).
All 39 publication tests passed. The new regression regenerates both
calibration files, timing, staging and installer hashes for a substituted
Dawn revision and requires rejection before GitHub access. Log SHA-256
`7c5c225135f5bcaf7ddeaf94478f8c555dd789abf29f6a8d438051118e2d15ad`.
The editor harness change passed all seven checks and is ready for the
standing reviewer.

M3 passed 36 headless CPU controls for the proposed shared Standalone
callback. Four processors loaded the same A2 model. Each output matched
its independently rendered reference to within 0.000001 for Lite and Full
at 44.1, 48 and 96 kHz, at 32, 64, 128, 256, 512 and 1024 frames.
The 4,811,488-byte test executable had SHA-256
`e320f90ea22b1818d7ce941d918fb570a4303647560014fc4b8e72f284f65b60`.
Log SHA-256 `8a15f531908c17514f3dc203aa095ec6f9d8b311334c5ebe32b493acb0eb2644`.
An audio device, the installed app and GPU execution remain unverified.

Astra held the private worker observer because the tests exercised only
its synthetic events. The next test must link the SDK transport and
exercise both refused and admitted streams. Both tiers on MacBookPro18,4
build 26C62 remain evidence-only under the [selection rules](../native/src/A2TimingSelection.hpp).
A quiet interval on that machine cannot qualify another target.

### Five-format diagnostic build and callback capture at 14:16 UTC

M3 completed 249 of 249 governed build steps with the registered catalog
configuration, Pulp 1.333.0 and Vellum 0.2.16. The client configuration
matched all five previously signed v0.0.4 products. The build used the
proposed [SDK pins](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/b4408b350c0cfa64bceac59ce13e0107ce622bb8).
It predates the callback changes below. These are executable hashes for an
unsigned, uncalibrated integration test. Do not distribute these binaries.

| Format | Bytes | SHA-256 |
| --- | ---: | --- |
| Standalone | 8,607,608 | `3324b47819d25b06838b06f87d19cb9f641aff5f137c0cc3bc205f7f0a46dd27` |
| AUv2 | 6,654,968 | `e2c99955be52527abae56fadabd7a3f3cd590a849a6a513f2257f95d4caf35d5` |
| VST3 | 6,693,912 | `cc1c20961eb69208cbdf8f18adf526241a8a149f0351dc7c78b0f5e2c90d143b` |
| CLAP | 6,731,496 | `4910162489f719624dc0368ce19ee1488e7eb458e1768d846d32a73d3f478707` |
| AAX | 7,677,672 | `28fb7cfedc5e64750eb0e73d4f139ad289da5d0876a535725699b0e7c1918d49` |

All five executables passed the configuration and marker checks. The 28
follow-up cases covered catalog restore and retry, Settings and Escape,
SPREAD, registration of the HTTPS transport, state and fallback. These
automated checks do not establish a live sign-in in a DAW. The release
suites ran 507 tests with four skips. All four passed separately.

| Check | Log SHA-256 |
| --- | --- |
| Integration | `ef5eb4207497aeb98fbe4d2fd5bef6fb05773f349c27edb558d2e50c7da66544` |
| Follow-up | `69802c4829edf7f7c1150de61b9eaff8260973df535f553481a6d41e5e5fdbaa` |
| Release suites | `79275197b9639a16de8694c7554ca9a4cd0071d37caec23232960df7b72cad4b` |
| Four skipped checks | `db739f28c856de11cc2edf8d585c1e26ff202fb617a9fbd01dd402d900786576` |

The [processor callback capture](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/274)
passed Astra review and all seven CI checks. The
[merge](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/163ea15a9f552d20478ff485683d0f49cf900e4d)
preserved all five reviewed files. The [editor harness fix](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/275)
imports the shared Dawn provider and passed the Lite, Full and Settings
checks on both SDKs without the original warning. The 1.333.0 and 1.321.0
logs have SHA-256 `423e0e264df4041d87f70bd033ce1b26e3721c9130d53f3f338838cd627a1781`
and `161da44af0c02328e5a8e8fab7dd293bf05c8fa37b7ed1a963b60bbf033a40c8`.

M3 also passed the first private worker observer tests in Release mode
and under ThreadSanitizer, including 512 concurrent publications. Log
SHA-256 `ba5ef5644ffc55b3d2f6708d93315486417d366526fcd766d97aff5f7310e552`.
Those tests used synthetic times. The target still needs real Lite and Full
calibration, 36 worker trials, and live receipts on the signed products.

### Verified SDK inputs and capture work at 13:58 UTC

[Pulp 1.333.0](https://github.com/Generous-Corp/pulp/releases/tag/v1.333.0)
was published at 13:47:44 UTC. The
[official macOS arm64 SDK](https://github.com/Generous-Corp/pulp/releases/download/v1.333.0/pulp-sdk-darwin-arm64.tar.gz)
has 213,253,275 bytes and SHA-256
`0727fa699459c67834e62dc4644e01f1c6a196af6c943f77989f1987258dedb2`.
It matches the tarball in the [CI ZIP](https://github.com/Generous-Corp/pulp/actions/runs/52964455228/artifacts/18330929147).
The ZIP has 212,092,028 bytes and SHA-256
`80fcd6f4b70d02e7b37c552ec72ec3a49ec6692ffd44c4c9828bf55eb0233735`.
All 128 Pulp libraries passed the marker scan. The GPU library carries the
[release source](https://github.com/Generous-Corp/pulp/commit/ea830d94af0ac49c5d88d86804153b318785a8be)
and Dawn revision `34b40be8613254ef6e726db2c1f856707f9fbfb5`. The provider
matches the Vellum 0.2.16 archive below. The SDK reports a shared provider
and convolver with `exact_provider_proof=false`. The SDK check alone
establishes no realtime support.

The M5 tagged-source preflight passed with the proposed pins. Its log
SHA-256 was `94d3b8475de6dc54c5eaf96f3220930c1d28afe7e011ff0805b562514d3e44ec`.
The two new pin tests failed before the change. All 47 focused tests passed
afterward, log SHA-256 `e0cfb252020f1ab3fdd75ccb090a25cc4177c16ad5107095d7ea1239429fcd58`.
On M3 use a clean tagged checkout without generated external SDK links and
extract in a private parent with `tar -xzpf` to preserve archive modes.
The verifier rejected both problems.

The steward merged the [callback recorder](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/5bc1354f7192465bdb56686554ad6e9880c4560b),
[host preflight](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/998385bb591c4be822d55c06ed43da201aad2c68)
and [GPU actions](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/cb9a5e460b29b3ba20904cbca45ffd7dd419d3cf).
Each merge preserved the reviewed files. In the editor harness on 1.321.0
both tier-action checks emitted Dawn initialization warnings. In the
processor and loaded VST3 the same A1 input and the standard fixture produced
no such warnings, scheduled misses or overruns at 48 kHz and 128 frames.
This was a hosted diagnostic. Log SHA-256
`7ba2af71e3bcae4fbf3408c4756af5c417901c401aa604be68dd9dbd66804e95`.

During review of the processor integration, tests reproduced four issues
before repair. Host release and preparation retained previous timing,
oversized callbacks looked valid and a prior protected CPU block masked
subsequent live delivery. The M3 simulated transport suite passed on the
1.333.0 SDK after the repairs. Its 5,213,632-byte test executable had SHA-256
`0e1e8f608cae67b990406b8644625cc1be2695edf66d0a0c10bd965532ac80f5`.
These tests used simulated admission and delayed CPU audio.

| Test run | Log SHA-256 |
| --- | --- |
| Three host boundary failures | `0bcae5a943fdb460e260918180bf4cb96a17031aa072ebfcfd207a8a0792ddec` |
| Historical protection failure | `97dd115df2f995afef69ece0eab55991f959c071fb637cfd65f851be4c4d0e31` |
| Repaired callback and handoff tests | `b811a89f097ea856d0d522a3a0e83ae0cfe0415a58a1aeac0d2722407af3f7b2` |

Pulp owns the source-built Lite and Full calibration records. TONE3000
owns the separate 36 worker trials, including one and four independent
processors. No target has a complete accepted pair yet. The M5 check
ending at 13:54 UTC saw a minimum load of 43.66 and started no additional
private measurements. No other jobs were paused.

### Callback measurements at 13:30 UTC

The [stereo IR tests merged](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/ac80e0869cb9951d391838bd5e57c36d723bf79a).
The test source matches the reviewed revision. All seven CI checks passed.

Astra reviewed the [timing recorder](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/271)
at the [tested revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/21bed91115ada7f38989baddfe5cd29168682089).
The M3 arm64 component checks passed with the 1.321.0 fixture configuration,
both normally and with ThreadSanitizer. The tests cover four independent
windows at all nine host settings. They cancel a pending start, rearm
and read the completed entry before joining the writer.

| Timing test | Executable bytes | Executable SHA-256 | Log SHA-256 |
| --- | ---: | --- | --- |
| Release configuration | 1,741,216 | `a24f28f058d85f819a24b0bd94e4b0ee4a1d40b473b1fc908765e0c4cba537de` | `a13d4830052f68f87e8b6537eb5a8b8502fa7a9f750ece413f2aaaa167b4eab8` |
| ThreadSanitizer | 1,774,768 | `7bebf434995f2c88b7343bac7a5f024d9060a3cf4f5457d8312a391c9e467a65` | `21c4c49b58ea24d9fd5590cebb865c458af74e0752b322586130d39a4c4d7d03` |

The [account lease](a2-gpu-lease.md) allows only one process to own the
GPU. Four open copies of Standalone can prove one GPU and three CPU
instances for the baseline. The explicit Lite and Full captures each need
four independent GPU processors in one process. Nine cells per tier need
that route. All 90 cells in each of the three collections remain required.
After the preflight repairs the four release-tool suites passed 175 tests,
log SHA-256 `1b2f4df1ef02b209cc16d7c7909d2c23e04d8580fb51d16ce323f021042a5ba7`.
These checks use synthetic evidence. No live host receipt has been issued.

The M5 low-load check that ended at 13:27 UTC saw a minimum load of 53.20.
It started no further Lite measurements and interrupted no other work.
Pulp 1.333.0 completed the CLI builds and entered smoke testing.
The public SDK archive, both approved calibration records and the measured
timing handoff still need verification.

### Calibration and host verification at 13:06 UTC

The [configuration check](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/5fe7964132f35b86ef743fb009af117d5bca80db)
and [calibration change](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/025424757c09249a7c8ef75662da4b4cc324443f)
merged with the reviewed files intact. CMake and the direct staging tool
now select the installer SDK approval by product version. Four negative
cases reproduced the old behavior. The [reviewed fix](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/0f98f8a4fefdb05e7b339baa98333e7fd9c6f718)
passed five focused checks, Astra review and all seven CI checks. The
v0.0.5 approval remains unset.

An earlier M5 run timed out in three governed builds. All three passed
on M3 with the reviewed revision. The nine offline suites ran 505 tests
in 256.561 seconds with four skips and no failures. All four skipped
checks then passed separately. The tagged verifier used synthetic fixture
data and the actual verifier scripts at each tag.

| Check | Log SHA-256 |
| --- | --- |
| M3 suites | `19553fb4491f39de0112500a06144d9a03319be5749b8a2ac17ebfa14b049d1c` |
| M3 native installer tests | `33bd265cef694a2789547aa6c71ed973b29caa69046e7fb4b88972ea80b5d1a3` |
| Pulp 1.321.0 verifier fixture | `8c553b2aa00a0643b1c9f3245a08cc55eecff70f2eaab80b2f0c32679593a3ba` |
| Pulp 1.333.0 verifier fixture | `02e12ebb2db2d33e4e0b69f6fc63ec533500b9e2fc08cfda6015c74fe18cfe5c` |

The [stereo tail tests](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/270)
passed on M3 at −100 dBFS. A second build omitting the filter's two-sample
feedforward term failed the 96 kHz assertion as expected. The [reviewed
test source](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/60804f9f80c59aba4426dce3dfc314503d254938)
changes no production DSP. The combined log SHA-256 was
`cb16142abd9d3179de30dd83ab61706adf1632e06e486d32441387d584094ef8`.

Two of five requested four-lane M5 A2 Lite diagnostics at 44.1 kHz and
128 frames completed without a callback refusal or missed deadline. Their
3,600-callback output hashes were
`9b5df70a57c8d0407c4741d1416b163264b3ea9d274dd64902cadcccdea6da65`
and `9c3e8b4772c5a0f100adc1f6c8827cf5946f1a0de5971038c45e87747521932a`.
The next run paused before measurement when load rose. These private
observations cannot supply the required provider or live host evidence.

The [live verifier](../tools/release/live_a2_capture.py) checks per-lane
measurements. The shipped processor still needs a way to retain the
original callback times and delivery counters. Preserve recordings and
the actual host schedule independently. A reconstructed timeline from
receipt fields cannot qualify a cell.

### Corrected build and SDK inputs at 12:35 UTC

The [publication change](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/262),
[tuner fix](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/263),
[staging version check](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/265)
and [release tag fix](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/266)
merged. Each merge preserved all changed files from its reviewed head.
The [tag fix](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/9ccdda90db316741a35ad302122fda899dda288d)
reserves `v0.0.5-r1` for the corrected release and keeps the installer version
at `0.0.5`. The publication, live receipt and checklist suites passed 152 tests.
Log SHA-256 `2aa36c30060bffd9db6e08eda9c84c40bd840df94a1493239623d033887beed3`.

The [A2 configuration check](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/267)
passed all seven CI checks and Astra review at the
[reviewed revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/1e2adb344e530431a63ff955eec0a409ad403d0d).
The staging and SDK suites ran 122 tests with two skips and no failures.
Log SHA-256 `f47ab35d6233b370594995851bbd501ac921ec65bf60a9909c079933efed9f83`.
The compile probe checks interface availability only.

The [Pulp 1.333.0 source](https://github.com/Generous-Corp/pulp/commit/ea830d94af0ac49c5d88d86804153b318785a8be)
includes the HTTPS repair and [locks Vellum 0.2.16](https://github.com/Generous-Corp/pulp/blob/ea830d94af0ac49c5d88d86804153b318785a8be/pulp.lock).
The Vellum SDK and GPU runtime archives matched the lock and upstream checksums.
All 38 SDK libraries and four runtime libraries passed the forbidden-marker scan.

| Vellum input | Bytes | SHA-256 |
| --- | ---: | --- |
| [arm64 SDK](https://github.com/Generous-Corp/vellum/releases/download/v0.2.16/vellum-sdk-0.2.16-darwin-arm64.tar.gz) | 91,077,179 | `446ed864392c89651d533dcb76edd68bfee3b1ae9480d417003b9f45104de242` |
| [GPU runtime](https://github.com/Generous-Corp/vellum/releases/download/v0.2.16/vellum-gpu-runtime-0.2.16-darwin-arm64.tar.gz) | 11,191,395 | `a820f274e017794ee381b30657ed336f562dfee5c68e2e093ed4948f2e0663d3` |
| Vellum shared provider | 40,055,760 | `8f432d776a792df6b7cf531d880c59147ea20457cac13dbfe576fe0eb7a68f86` |

The [Pulp release workflow](https://github.com/Generous-Corp/pulp/actions/runs/52964455228)
was still pending. Compare its macOS arm64 tarball with the public archive.
Verify the source, provider, Dawn stamp and markers before proposing a new SDK pin.

### Four-instance A2 Lite follow-up

The [busy-system diagnostic](release-evidence/receipts/v005-20261231-busy-lite.log)
has SHA-256 `9ee3145d02c5c99c986f52d9210ebdd6ab3d8a9f0cecac201d8d0dbbba8367b6`.
Each of four lanes refused one late result in 3,600 synthetic callbacks at
44.1 kHz and 128 frames. The one-minute load rose from 49.52 to 55.58.
The run had zero missed callback deadlines and zero dropout blocks, with
204 CPU substitutions and 11,260 protected CPU blocks. No GPU intervals were
recorded. The earlier SDK and five-block lead remain diagnostic only.

### Release branches

Keep ongoing work on [main](https://github.com/Generous-Corp/tone3000-on-pulp-native/tree/main).
[Stable](https://github.com/Generous-Corp/tone3000-on-pulp-native/tree/stable)
matches the [public v0.0.4 source](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/ddde6fd3e75fee6523d4854cf436ae772aa7c78a).
At each release, have the steward advance stable to the exact reviewed source
after publication. Verify that stable, the release tag and the installer
receipt agree. Preserve earlier tags and keep drafts off stable.

The 12:26 UTC audit recorded 239 remote branches before cleanup and 229 after.
The ten removed tips were second parents of merges into main. No removed
branch or tip matched the open PRs or worktree inventories checked at cleanup.
All remaining refs retained the same commits. Creating stable then brought
the count to 230.

| Removed branch and merged PR | Merged tip |
| --- | --- |
| [`fix/host-receipt-publication`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/36) | [`6589b70e14e08dc104daf85a5e59fd9631fd47a7`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/6589b70e14e08dc104daf85a5e59fd9631fd47a7) |
| [`fix/hold-format-sdk-0709`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/38) | [`f88c7c50dc99efb189fc077c3f9906490677cc6e`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/f88c7c50dc99efb189fc077c3f9906490677cc6e) |
| [`fix/v004-plist-identity`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/39) | [`e7748ba4420d4a7cd8f3c28dd6a3c3363636f07e`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/e7748ba4420d4a7cd8f3c28dd6a3c3363636f07e) |
| [`ci/t3k-eligibility-workflow-1030`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/45) | [`bdefe8fd2979d010c381101e8f61a26df6861528`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/bdefe8fd2979d010c381101e8f61a26df6861528) |
| [`fix/t3k-footer-main-1058`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/46) | [`2ddd159aa70728033c2dacea4dd07762f9762a7a`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/2ddd159aa70728033c2dacea4dd07762f9762a7a) |
| [`fix/t3k-sdk-marker-1111`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/47) | [`878dd1477097cb0b430f482d898a97b646434b1f`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/878dd1477097cb0b430f482d898a97b646434b1f) |
| [`docs/release-validation-1545`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/50) | [`cabfbfba154e50d58be51e1eb96a98b552235f90`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/cabfbfba154e50d58be51e1eb96a98b552235f90) |
| [`fix/t3k-hold-13170-1628`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/84) | [`231cebb1c07a9e2c9a73f8dff9ce4fc83694662e`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/231cebb1c07a9e2c9a73f8dff9ce4fc83694662e) |
| [`docs/t3k-ledger-v004-1631`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/85) | [`29431796e531820ace484325cfe64f52c7ac7b9d`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/29431796e531820ace484325cfe64f52c7ac7b9d) |
| [`test/t3k-a2-consumer-boundary-1636`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/86) | [`8822e87d2ac0c820c0f95cbf8dda362d9381cda8`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/8822e87d2ac0c820c0f95cbf8dda362d9381cda8) |

### Installer checks and outstanding inputs

The [version-specific installer checks](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/259)
[merged](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/e555c137869d80acdc2d9f4d82e529638fdd4e38).
All nine release-tool files match the [reviewed head](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/97a03b8bc454c2e1613954853875a5d7930134bc).
The offline suite ran 599 tests with seven skips and no failures. The log
SHA-256 was `1ceeec900c2c9f13c495b70b8b24e78256e9af988af6bd1af26b7a835da38cc8`.
The verifier requires a separately approved SDK, calibration for both A2
tiers, measured timing and 90 cells per live collection. The v0.0.5 SDK
pin is unset. [Pulp 1.332.0](https://github.com/Generous-Corp/pulp/releases/tag/v1.332.0)
predates the HTTPS repair. Check the next official archive for that merge,
its locked Vellum release, provider identity and forbidden markers.

The [publication verifier](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/262) passed all seven checks and
Astra review on the [reviewed revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/31e5d725961600e4f7fcfc157300baa466da871c).
The publication, live receipt and checklist suites passed 150 tests. Log
SHA-256 `5a68acfad320e4a1b552a3ff42e2370b876c9169ea3c53a8738e9d8c587b33f0`.
The installer, repository release, source, public assets and baseline,
Lite and Full host collections must agree. The SDK and Dawn approval
are still open. [Pulp's next version change](https://github.com/Generous-Corp/pulp/pull/14612)
alone cannot qualify an SDK.

### Comparison with the original

The [benchmark checks](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/260) [merged](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/b7ccbc2fca4be3c1d01bbe659d3ea13fb3a2d207).
All four files match the [reviewed revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/d13494a110f2a2b5f44a94664ddef74f1a75bc88).
Each comparison checks CPU mode, instance counts and repeatable offline
references. The time budget uses the actual length of each callback.
Each four-instance run needs a passing one-instance result first.

The [stereo input change](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/261) takes the left channel before
the head for newly converted stereo branches. Unflagged saved rigs retain
their original average. The [reviewed revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/ac7bf4afc4f0588413d62fccbe0c8d7543bd9e23)
passed Astra review, all seven CI checks, 249 governed build steps, two
scans of 117 SDK libraries, registered client checks and native input,
meter and state tests at 44.1, 48 and 96 kHz. The four Python suites
passed 3, 26, 35 and 31 tests. Build and test log SHA-256 values were
`cbbc7596e7bae189566fc9e24a4f5232292412c07291892165b8975819c36c67` and
`71547f4fdaf4a8ffd6e28cea8ddeac7fd6c5aeeed938f5999cfb71ad537da451`.
The five rehearsal [stereo executables](release-evidence/receipts/v005-20261231-stereo-executables.log) have manifest SHA-256
`cd2121d7c6bc2ea60fde9a4840ee96a1eb16cd6c5fb414c4e7652f1b9cc11575`.

The separate [factory comparison](release-evidence/receipts/v005-20261231-factory-comparison.log) has SHA-256
`ce778ee05b85f8f6c84ce6801c537745856eb879862448e0cd1a1ea6ebfe08ea`.
Two CPU-only M3 runs compared the original v0.0.14 VST3 with an
[earlier build](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/5dc2b9f26aeec3f80803b11ff0c9e2521ac2cca1)
with identical DSP source on the rehearsal SDK. The eight deterministic
presets passed the −95 dBFS offline limit in both runs. Dumble Spread uses
independent Wobble modulation and was excluded. At 48 kHz and 128 frames
the port used less median render CPU in all 24 paced comparisons, but
missed deadlines in both runs. Solo checks passed for both builds on
three of eight rigs, then five of eight. None of the eight subsequent
four-instance comparisons cleared timing on both builds.

| Instances | Comparisons | Original missed deadlines | Port missed deadlines |
| --- | ---: | ---: | ---: |
| One | 16 | 11 | 29 |
| Four | 8 | 152 | 88 |

The [callback phases](release-evidence/receipts/v005-20261231-callback-phases.log) receipt has SHA-256
`82fcb53be24a64357499cb471aef407766bda9226531586eac592d06df2a70da`.
Across 320 files and 240,000 callbacks, three rigs showed a repeating
cost every fourth block. In paced solo runs the ratio of that median to
the other blocks was 7.80 for Stereo Crunch Verb, 3.57 for Marshall
Bluesbreaker and 2.30 for Dual Orange Merge. The original ratios were
1.02, 1.01 and 1.00. Compare long impulse response schedules and verify
full tails before attributing the cause or claiming an improvement.

### Catalog and package checks

The registered client configuration matched all five signed v0.0.4
executables. The clean [validation source](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/3c5fd81f3b60875f2a23f32dc126608a5cc3c0ab)
passed the pinned SDK preflight and all 117 library marker checks. Pulp
1.321.0 came from [the approved commit](https://github.com/Generous-Corp/pulp/commit/235132f6f963a7aed8a2f1f8505a7eb780dca90f)
with archive SHA-256 `6a31b32f0846da7576731eba28e23fc060f18947820a7c9f9c9bc90d0f457624`.
The Vellum 0.2.13 archive SHA-256 was
`9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`.
The preflight log SHA-256 was `450aa60213d37250d51373fcd476b71881624ae4bb3516d74055035755060bfe`.

[The account menu repair](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/253)
restores the original Login and Logout labels and fills the open menu after
the account check returns. On the parent with only the new tests applied,
catalog restore, delayed menu navigation, presets and Block Info each exited 1.
The full-index test diff SHA-256 was `9c36e3fbd070710a1e4476146ea280971196ccb0e2fa1c6d86d68bd9723b5978`.
The [first repair](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/aafcb89906fc05f15fa6e9ef8d41ae390dd00704)
passed the governed arm64 M3 build, side-effect guard, catalog restore and
11 editor checks. The before and after logs had SHA-256
`a2216f641f4f60891c84b1af78b38defcfdbbe34a03b5c73c41bd79076e46880` and
`0b1a085553343c99dea232081fe88b2dc2b683c06be0c0b31862ebef1c92bc61`.
The [second repair](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/33b7548fc36ee0fc76c1a4fa68bb58e161b00710)
isolated the offline editor client from the product definition and guarded
stale actions after another instance changes the shared session. All seven
CI checks passed on this revision. The [next test](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/6199a5321ed48ed681cf95a6bd76c9937e7ec601)
clicked the actual account menu before the next editor refresh. A peer signed
in or out after the row appeared. Each stale click dismissed the menu without
starting authorization, opening the catalog or signing out. Both governed
M3 runs passed the catalog guard, restore and 11 editor checks. Their log
SHA-256 values were `e50f2ee9048fdd8428e70f152b2adb359e321baffff3b8b645606a433598d2e5`
and `3cf5e17884a9a9744e5c4ab7d40368963fc1c1d4fe9a772580b8e05b7434d7b0`.
These runs used an offline test client. Check a retained account in a fresh
host process before publication.

The [account changes merged](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/5b54c5c962a9ec8de0f12689f1a1b0a72bf7350e)
with all seven checks passing and the reviewed source tree intact. For the
successor, use the first official macOS SDK containing the
[Pulp HTTPS response and upload fixes](https://github.com/Generous-Corp/pulp/pull/14603).
The [HTTPS repair merged](https://github.com/Generous-Corp/pulp/commit/16fed7f2ddaf5bcabd67dcea30472857bf0cc19a)
at 10:07:57 UTC. Its source lock selects Vellum 0.2.15.
Repeat the archive, provider, marker and provenance checks on that SDK and
its own locked Vellum release. Treat the earlier 1.321.0 run as a rehearsal.

### macOS artwork

The [bundle icon repair](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/254)
binds both optional AUv3 targets and checks the icon declaration in each
shipped format that supplies its own artwork. The [reviewed source](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/b4d33a8dd12c5fd13ee5f088a13d23c6246456d8)
passed Astra review. The original [macOS artwork](https://github.com/tone-3000/tone3000-plugin/blob/39e00606870ef0532c8020a029fde9e1d922106f/plugin/icon/icon-macos.png)
and native PNG have SHA-256 `26a3b85d670cf9327a65ad75dd6a9ff45037f7352b8f47c0822285473b74ac85`.
The v0.0.4 installer and installed v0.0.5 candidate already contain matching
99,863-byte ICNS files in Standalone, AUv2, VST3 and CLAP, with SHA-256
`89956d9e94353a6f91d4bb44376dc74d6a82c6e6b3e4daea7435bf304e31742c`.
AAX leaves the file icon to Pro Tools. macOS resolved the expected icon for the
standalone and a generic one for an older v0.0.1 AUv3 test host lacking both
the resource and the declaration.

The [upstream v0.0.14 installer](https://github.com/tone-3000/tone3000-plugin/releases/tag/v0.0.14)
had 82,972,750 bytes and SHA-256
`803cbf97d9aca03a72e710a9a0836678328a4d048c5acd7d04585ccf1ea22cf0`.
The two standalone icons contain byte-identical 1024-pixel images with
SHA-256 `52bd49ee7cb6681c03e37a2dabff3765514eb6d5a4eb467f4e7f93e63f71e816`.
Their 512-pixel images differ. The upstream CLAP includes CLAP artwork and
its AAX includes TONE3000 artwork. Our CLAP carries the app icon and AAX
has an empty icon declaration. Despite those packaging differences, the
five icons returned by macOS on M5 matched the corresponding JUCE icons
pixel for pixel. Both show T3K for the app, generic documents for AUv2,
VST3 and CLAP, and the Pro Tools icon for AAX. The editor's T3K SVG also
matches the [original](https://github.com/tone-3000/tone3000-plugin/blob/39e00606870ef0532c8020a029fde9e1d922106f/plugin/ui/assets/t3k.svg),
SHA-256 `9d1f34399f91a6a99f0b9182fac8f068714e79a57d638ed72ea651731db2f35b`.

The governed M3 AUv3 build completed 81 of 81 steps. The app and embedded
extension resolved the same ICNS. The build log SHA-256 was
`ed8b04f6fa7f243b05f6a66a664b86e226b74b431660ea34621020fbaad804ab`.
The offline distribution, staging and validation suite ran 234 tests with
three skips and zero failures. Log SHA-256
`5212323722ddb6190679e40f668b362e5a151a3488d310eafdc3474d1fc97261`.
The five-format release excludes this optional AUv3 preview.
The [merged change](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/4503be9843e8da65560c8ab688fd216441aa213a)
has the same patch as the reviewed branch.

### GPU status and worker lifetime

[CPU status](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/255)
keeps the passive A2 footer neutral when the provider API is unavailable.
Audio Stats retains the reason. The editor assertion failed before the
repair and passed on the [reviewed head](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/c716322302d9ff0b87494fbe79b065b338059135).
The [merge](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/6b99d0faefda01aa1bd3376a4587ae9e87077c19)
preserves the same patch. The before and after logs had SHA-256
`06cf47169dbc892a657f9554150317789efa620ec38d6c1d64126ad959a84dad` and
`3be828a07b38ab2d2a77dff0f836dd0af3b3e8b3982881d7e1a0cb39ba8e0edb`.

The [worker shutdown repair](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/256)
joins the worker before destroying the members its last pump can use.
Direct reset previously reached member destruction with the worker running.
The [reviewed change](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/c517ff79109c59cfd0fc0f618d0dc9d7d35925c3)
passed both worker and adapter checks under ThreadSanitizer, including
2,048 lifecycle iterations and nine CPU timing cases. Before and after
log SHA-256 values were
`6947fcc82140ff8f9dbc8de6dd1d62e462545f2b227134592b715cb7ab0003f9` and
`41ae222bb53645f928fa9bc39c2494cf68370fc6b6e304f29d0af8cd21bf9769`.
The [merged patch](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/b3ec7fb61b0a4ec7c1f6b80be67ad5c6426d1232)
matches the reviewed patch. These checks do not reproduce a host crash or
qualify GPU playback.

### Five-format integration rehearsal

The [integration receipt](release-evidence/receipts/v005-20261231-integration.log)
(SHA-256 `b028a7a5bb739798c8943a3ca26542dd2b8309c4be38350409edd201b12fe5b2`) covers
that merge on Mac15,14 with macOS 27.3.1 build 26C91, Pulp 1.321.0 and
Vellum 0.2.13. The governed build completed 249 steps. The first receipt
script looked for the standalone in a subdirectory. After correcting that
path, all five executables passed the registered client and marker checks.
Their hashes matched before and after 32 checks. These included Settings,
Escape, SPREAD, offline account restoration, CLAP and VST3 state restoration,
and A2 Lite and Full CPU restoration at 44.1, 48 and 96 kHz. The GPU
double-miss test exercises deliberate faults. Live DAW checks, signing and
release qualification remain open.

### A2 delivery remains unqualified

The diagnostic session API and the calibrated realtime node have different
contracts. The SDK flag `exact_provider_proof` selects a separate proof test.
Neither that flag nor a private probe establishes delivery in a plugin.
The release still needs reviewed calibration and timing evidence for each
enabled target, the full runtime matrix and live plugin results. Keep CPU as
the default and do not advertise A2 GPU.

A private 48 kHz, 128-frame, four-instance smoke passed both tiers for 256
callbacks. Its manifest SHA-256 was `d87125e321c5978c26412687d5671a4be36fa4267aa0332b0323479f8833836f`.
A [separate loaded-system diagnostic](release-evidence/receipts/v005-20261231-loaded-smoke.log)
on Mac17,7 with macOS build 26C62 passed 24 of 36 short cells. Twelve cells
reported GPU deadline refusals. Two had dropouts. The lane sums were 21
dropouts and 1,671 fallback blocks despite zero synthetic host callback
overruns. These runs used a diagnostic gap of one second. They cannot qualify
a timing table or identify the cause of the failures. Preserve all failed
cells and distinguish worker timing from host callback time in the next run.

A [second loaded-system run](release-evidence/receipts/v005-20261231-loaded-delivery.log)
on the same earlier product with additional counters passed 23 of 36 cells.
Of 90 lanes, 30 reported a missing result at callback start. Each affected
lane had three more submissions than recorded worker enqueues. Across the
run, 26,395 recorded enqueues were accepted, zero were rejected, and none
of the late reports came from the worker. The totals were 119 dropout
blocks, 1,294 fallback blocks and zero synthetic callback overruns. The
one-minute load average at cell start ranged from 150.82 to 200.43.

The callback reported a missing result despite zero recorded enqueue
rejections. The counters cannot separate GPU execution time from delays in
collecting or publishing a result. Following
review, the diagnostic rejects contradictory pairing counts and impossible
enqueue timings even during a disturbance. The offline suite passed 103 tests
(log SHA-256 `819d16d9ac5d470cbb05088660e1df894b016a6e118fa66829b8cbcd8830e974`).
Rechecking every captured row preserved all 13 failures. Further review found that a disturbance could mask malformed counts in a
different lane. Validating the original counts before classifying the delay
passed 105 tests and the quiet guards, retaining all 13 failures on replay
(log SHA-256 `d44e6113a9314d42a9b63d4ba139b0ec99edc23dea63afd17b8cdbed017238e6`).
Independent review of that follow-up is pending. Neither short run can replace a qualified 36-cell measurement
on the target build.

The [lane counts](release-evidence/receipts/v005-20261231-loaded-protected.log)
(SHA-256 `7c85bf7c36f8a14c656eeb5a403eea43290d48515da85f9d5038312ec35ba3c8`) show
5,032 protected CPU blocks in the first run and 5,862 in the second. Of the 43 lanes with exactly 51 fallback
blocks across both runs, 42 entered protected CPU processing. Fallback
counts alone understate the time spent off the GPU. Failure in the same
test case does not establish simultaneous refusal across instances.

### A2 callback timing on a busy Mac

The [per-lane receipt](release-evidence/receipts/v005-20261231-loaded-origins.log)
has SHA-256 `122742073a9e65c6288c92e01c1f5b2fc7ba47bd26699a3a2881148a19cd859e`.
Three short runs used the same earlier product, provider, model and five-block
lead on a Mac17,7. Each covered Lite and Full at 44.1, 48 and 96 kHz with
one and four instances at 32, 64 and 128 frames. All 108 cell hashes and
the associated stderr and kit hashes were checked. Each run used synthetic
callbacks with a one-second diagnostic gap.

| Run | Cells passed | Lanes with a late result | Fallback blocks | Protected CPU blocks | Dropout blocks |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1 | 32/36 | 11 | 537 | 1,386 | 0 |
| 2 | 24/36 | 25 | 1,208 | 5,279 | 3 |
| 3 | 35/36 | 4 | 204 | 1,196 | 0 |

No synthetic host callback overran its deadline. In all 40 affected lanes
the host had observed the result three sequences earlier before attempting
to enqueue the due block. The third run also captured the original callback.
All four Full lanes at 96 kHz and 128 frames reached the worker check within
15.959–20.375 µs of that callback. Enqueue returned 13.238–13.281 ms before
the callback that needed the result. The host observed each result
16.375–3,361.208 µs after refusal. These are host observations. Separating
GPU execution from completion delivery requires an independent Metal trace.
The changing number of failures across runs does not establish improvement.

The first harness read shadow counters before joining the worker. Subsequent
runs joined first. Adversarial review also found contradictory intervals
and an invalid rejection of leading warmup markers. The warmup regression
test failed before the correction, then passed with the other native tests
and 107 Python tests. The before and after log SHA-256 values were
`7dfc7dde4bf9702682521e376dde494729a34b955074f4479b8a74e198bdb6e6` and
`b14396b7280c26cfbe127075f556d4c4e9eaef6cdbe09a327ffb014af0096cd8`.
The harness fixes leave the measured failures in the record.

### A2 Metal trace

An interrupted 44.1 kHz capture did not yield a readable trace. The
shorter Lite run at 48 kHz, 64 frames and four lanes recorded no refusal.
The target wrote no stdout. Its signposts and the [metal observations](release-evidence/receipts/v005-20261231-metal-observations.log)
(SHA-256 `0ca321fd22290683a78150e6f89535494812480f82a0ae3e8fa3020f3ffbba15`)
matched 2,518 of 2,700 post-warmup submissions to GPU intervals.
The other 182 were ambiguous or missing. Median times in the matched
subset were 346.333 µs from submit to GPU start, 83.958 µs for GPU work
and 399.125 µs from GPU end to host receipt. The longest observed
submit-to-receipt time was 7.460 ms. This explains no specific refusal.
The private interval digest was
`4f523169ad19179c273cbb6af4b7ceaa13dcf00c6821412a8edecbb91ed7d6af`.

A later harness revision fixed the first refusal sequence calculation
when warmup markers precede live input. Its regression test failed before
the fix, then passed alongside 107 Python tests. The red and green build
log SHA-256 values were
`0cc6b54e2d31e970f5241abdf1882caec0ba82efa603b9e71754f49d08c2b1f7` and
`f8f01684171e8aca84ac60b4c48fb9a70f7934d983468c98520f43a9ce025578`.
The corrected diagnostic kit manifest had SHA-256
`4ac4cb206f7c9a630b0e66a8cd18b9eec95a1c69dc5fc5ea0dc1f24c4d8f0136`.
The provider owner requested five untraced Lite runs at 44.1 kHz and
128 frames with four lanes once the one-minute load falls below 30.
Trace that case only after a refusal. Keep the provider, five-block
lead and slot count unchanged. Neither the trace nor the synthetic
callbacks qualify A2 for release.

## 2026-12-31 public v0.0.4 reconciliation

TONE3000 v0.0.4 is publicly published at https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/tag/v0.0.4. The exact macOS arm64 installer is `TONE3000-0.0.4.pkg`, 95,230,327 bytes, SHA-256 `b3621b8f67873eb8407c5ae2ed6b4aabba7a09a2590efd3f1b9805bf59a977ae`, built from source `ddde6fd3e75fee6523d4854cf436ae772aa7c78a` with Pulp SDK 1.321.0 and Vellum 0.2.13. The release package contains Standalone, AUv2, VST3, CLAP and AAX. Apple notarization and stapling passed, and the AAX carries the PACE signature without Fusion copy protection. Exact metadata is retained in `docs/release-evidence/receipts/v004-public-reconciliation-20261231.log`.

The public release scope is A2 on CPU and optional A1 GPU with CPU fallback. A2 realtime GPU delivery lacks the required calibration, timing and host receipts. The release notes report a Logic hand-check and the automated CPU matrix. They do not report manual REAPER, Pro Tools or Standalone checks. The current-main diagnostic build and later workflow repair are follow-up work and must not be confused with the published v0.0.4 bytes.

## 2026-12-31 current-main validation and PR249

The validation source head was `0261d8a2a58a959105c0d459bac25a46f4c7686a`. Its focused staging suite passed 76 tests with one documented skip, and the release-validation command passed 168 tests with two documented skips. PR249 then merged the same repair into current `origin/main` at merge commit `91142de8d114237a7436602c9ebe410221c69c69`. The exact command output is retained in `docs/release-evidence/receipts/v005-cycle-20261231.log`.

PR249 merged at exact reviewed head `6fe181aeaff17b59a4a7ee6261316a7497f26096`. It repairs AUv2 release-version packing to Pulp's `major*65536 + minor*256 + patch` representation and adds direct `1.2.3 => 66051` coverage. Astra passed the exact head. The standing reviewer approved the code, while macOS and Windows checks were still running when recorded. The steward merged the approved green head. No self-merge was performed.

A governed v0.0.4 format and test build was started from the pre-merge validation source with an explicitly non-registered `local-development` catalog identifier for diagnostic compilation only. It is not a shippable build and no completion artifact is reported yet. A registered-client rebuild from current main is still required. The public Pulp 1.332.0 preflight alone cannot establish A2 realtime delivery. Corrected-head signing, notarization, stapling, Gatekeeper verification, exact-byte Logic/REAPER/Pro Tools receipts and publication remain open.

## 2026-12-31 public Pulp 1.332.0 A2 preflight

Pulp v1.332.0 was published at 2026-12-31T06:57:35Z. The Darwin arm64
archive was downloaded read-only and matched its `SHA256SUMS` entry. The
archive is 197,663,002 bytes with SHA-256
`06d02fd96575b429745ebe386a3cccfb2e3dfd1fa6b363628e1be7b398ff26d9` and is
from source commit `4526689db5f9a031493c60088a3fdc69ff5a1e8f`. Its
`sdk-provenance.json` is 1,295 bytes with SHA-256 `bc39ebe604b9e7de568d53a16b34091b86ff741e9fc41be4096096b848091ce1`. It records
`distribution_eligible=true`, `source_git_dirty=false`, and
`shared_provider=true`, but `exact_provider_proof=false`.

The installed `PulpConfig.cmake` keeps
`PULP_GPU_AUDIO_EXACT_PROVIDER_PROOF_ENABLED` set to `OFF`. The public
`gpu_a2.hpp` still labels `GpuA2Session` **DIAGNOSTIC AND UNCALIBRATED** and
describes a serialized non-realtime one-stream session. No corrected A2
calibration, measured timing table, or host-delivery proof is present. The
reusable receipt is
`docs/release-evidence/receipts/v005-a2-sdk-1332-preflight-20261231/preflight.log`,
1,167 bytes, SHA-256 `d9bbce9b94917f2cf76195008681a41e4b48268f054cdedf97482f83ad637d33`. This SDK was not used for a TONE3000 build or
publication. It does not qualify A2 realtime GPU support.

## 2026-12-31 merged PR240 retained-account restore repair

PR240 (`fix/t3k-retained-tone-restore-race-20261231`) merged through the
steward at `00cd6f70b859b4271f8d50958fe6016278ab2837`. Its reviewed source
head was `7e3ef8bcaf8ae1777b492c20948726afab075b31`. The repair keeps a
catalog tone queued while a retained saved sign-in is still restoring, then
preserves the existing refusal path after restoration has stopped. The
pre-repair parent `1465a1b486d2fc99cc2d826f5ad725034676b53f` was rebuilt in a
separate arm64 worktree with the same governed inputs. The runtime source parent
was clean, while the assertion build used an explicitly recorded test-only
overlay. The new retained-
refresh assertion failed as expected with exit code 1 and
`Manual sign-in tone: retained catalog tone was lost during saved-sign-in
restore`. The assertion was built from the pre-repair parent in an isolated worktree with
the test-only `native/tools/capture-main.cpp` overlay left uncommitted. Its
worktree was therefore intentionally dirty. The exact overlay is identified
by the retained patch
`docs/release-evidence/receipts/t3k-auth-race-pre-repair-overlay-20261231.patch`,
843 bytes, SHA-256
`883e5e3e776a83756a63b58ddc2ef03ae25ef687cb2fcd607387264cd5398b76`. This is
a context-bearing Git patch with no trailing whitespace. It applies cleanly to
the recorded parent and reconstructs the overlay file hash
`2712e12569faf4616b14181466683d23a25dd1c4`.
The raw worktree diff identity remains
`51019a1f5d30e6eb340616681cd712c7f904df2d0c0884bc86325b08f4ef5d0e`.
Its governed build transcript is
`t3k-pre-repair-assertion-build.log`, 21,889 bytes,
SHA-256
`b278f772bd1259713b32cedba256a419891d537f6a5ec041e8a87b65e4b3ce93`.
The repaired exact head passed that assertion with exit code 0.

The corrected governed receipt is
`docs/release-evidence/receipts/t3k-auth-race-repair-20261231-v2.log`, 4,723
bytes, SHA-256
`7dec44274092be1412560ad1978197d98b4aff2ec8455de821838acc17d59d58`.
It records the pre-repair failure log and binary hash, repaired binary hashes,
explicit exit codes, an explicit `PASS: catalog footer stayed fixed` result,
and the complete source and SDK identities. The repaired capture executable is
10,920,472 bytes with SHA-256
`08a053ae2f2ad6674a8c7fb06ca675743adffd10cdf0567acbf188742f028219`. The
restore executable is 1,658,560 bytes with SHA-256
`d7d4c79c6d8342887f5add80fe91ff04c1336ef4d4df77e7f47cc6662f8954a0`.

The governed build used Pulp SDK 1.321.0 from source commit
`235132f6f963a7aed8a2f1f8505a7eb780dca90f`, archive SHA-256
`6a31b32f0846da7576731eba28e23fc060f18947820a7c9f9c9bc90d0f457624`, with
`source_git_dirty=false` and `distribution_eligible=true`. It used Vellum SDK
0.2.13, archive SHA-256
`9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`, lock
manifest SHA-256
`79860fa1d7b0374f761690a20fd4faad02076189cec6d501306adaafa72dc788`, and
`verified=true`. The build transcript is 9,945 bytes with SHA-256
`ce108da2e998a5b857c2d300813fe20192d7ab4e42ce42717b39ff8b76e8006e` and the
CMake cache SHA-256 is
`f37ef4c807c2742c17085aecbc9bf1d26d959901a40161139775079286471f81`.

Focused repaired checks passed with exit code 0 for manual sign-in tone,
sign-in retry, Settings Escape, catalog navigation, and the catalog restore
harness. The catalog navigation line now has an explicit PASS marker. These
checks preserve the literal original `Sign In` / `Sign Out` interaction and
CPU-default behavior. They are diagnostic UX evidence only. They do not
qualify A2 realtime GPU support, package signing, notarization, live-host
verification or publication.

Astra exact-head review found no actionable regressions on PR240. The complete
review log is
`astra-pr240-review-7e3ef8bcaf8ae1777b492c20948726afab075b31.log`,
227,255 bytes, SHA-256
`691575f79af49ef0dfd78d2257b29469e254a371ba1e33ed0581de5406c7b3dc`.

## 2026-12-31 merged-main non-provider checks

The clean `origin/main` source head `4ffe470d34697db3f642bed619ea70e9feb10701`
passed the host-independent validator and benchmark checks. The release
validator ran 334 tests in 277.628 seconds with two documented skips and exit
code 0. The benchmark harness ran 35 tests in 1.832 seconds with exit code 0,
and the hosted-GPU comparison harness ran 29 tests in 7.800 seconds with exit
code 0. The retained combined receipt is the external artifact
`artifacts/nonprovider-check-20261231/validator.log`, 4,438 bytes, SHA-256
`ef10d048025c4b8c46be44103c5a81f8e0a4d52925c20523f05888cf8c27b342`.
These are validator, benchmark and host-independent checks only. They do not
provide an admitted A2 provider, realtime GPU support, live-host behavior,
signing, notarization or publication evidence.

The clean-main UX and bundle-hash harnesses also passed without making live
claims. `test_prepare_live_host_verification.py` passed 52 tests and
`test_tone3000_bundle_hash.py` passed 15 tests. Its manifest is explicitly
`prepared_only` with `live_host_verification=false` and `realtime_a2=false`.
The retained external receipt is
`artifacts/nonprovider-check-20261231/ux-harness.log`, 9,492 bytes, SHA-256
`254cbea2f146a1d79b68ebfac827b486a8961ab6230b39cbb7f4a45426c52aee`. It
records inventory and a test matrix only. It does not launch Logic, REAPER or
Pro Tools, render audio, or qualify A2 realtime support.

## 2026-12-31 PR235 and PR236 exact-head admission

PR236 (`fix/t3k-manual-signin-preserve`) is merged. Its original exact reviewed
head was `e12c97904eefc947399ee7c48edabd56671c9048`, and its merge commit on
`origin/main` is `e736a8cd2f2294fe95c8433fd3c455f403848a38`. The focused
governed capture proof reported `--check-editor-manual-sign-in-tone PASS`,
`--check-editor-sign-in-retry PASS`, `--check-editor-settings-escape PASS`,
and `--check-editor-catalog-navigation PASS`. The capture binary used for that
proof was SHA-256
`ada7aac3cb0fa2fc44b49b4bb070edbb40b81e7b6b7c5cce711ef2f7f0700456`.

The follow-up repair was PR238 (`Stop retrying refused saved catalog sign-in`)
at exact head `54a8d1b2e88c052eab96ddae9266783b9bae55bf`. It removes the
idle-pass requeue and extends the focused test to successful refresh, Back
cancellation and refusal. The steward merged it at
`4ffe470d34697db3f642bed619ea70e9feb10701`. The earlier PR236 head and merge
remain historical provenance for the initial manual-sign-in behavior. These
changes preserve the literal `Sign In` / `Sign Out` interaction and make no A2
realtime claim.

PR235 (`docs/t3k-a2-policy-rerun-repair-20261231`) was merged at
`34a7813d6e973b53cd83f159bcf912f8455023b8` from exact reviewed head
`95242f1b2405fee50630740bcf17e30e027ab22e`. Its committed receipt
`docs/release-evidence/receipts/v005-a2-policy-tests-20261231.log` is 35,753
bytes with SHA-256
`c67adadb97a80c6986b2c1f05af5c6b6a5cf338aab805eed64372ab2b8a70820` and
records 261 tests in 117.176 seconds with four documented skips and exit code
0. The standing reviewer posted `APPROVE` for that exact head. No Astra
exact-head verdict is present in the PR's review or issue-comment records, so
this ledger does not record an Astra verdict for PR235. Its evidence remains
policy and validator evidence only and does not qualify A2 realtime GPU
support, signing, notarization or publication.

## 2026-12-31 merged-main A2 policy and release-validator rerun

The clean merged source head `23fd2ecc73250b9aa742bcf1eac07f83dd186e23`
passed the verbose A2 policy and release-validator suite with exit code 0. The
clean worktree was at the exact merged source head. The command and named skip
reasons are retained in the receipt. It ran 261 tests with 257 passes and 4
skips in 117.176 seconds. The retained receipt is
`docs/release-evidence/receipts/v005-a2-policy-tests-20261231.log`, SHA-256
`c67adadb97a80c6986b2c1f05af5c6b6a5cf338aab805eed64372ab2b8a70820`.
These tests verify the fail-closed A2 policy and evidence validators only.
They do not provide an admitted provider, realtime GPU support, live-host
behavior, signing, notarization or publication evidence.

## 2026-12-31 bounded A2 provider status sweep

A bounded read-only sweep of M5, M5s and public Pulp found no newer admitted
A2 calibration or measured-timing handoff. The latest public Pulp release is
v1.331.0, published at 2026-12-31T00:29:31Z, with Darwin arm64 asset digest
`sha256:4649274062832e76a13a3bb969804704bfbcfaaf7dda00f0aa6ecccbe8eef153`.
Its release notes contain no A2/provider/calibration change, and the bounded
open-PR title scan found zero matching Pulp PRs. The owner remains the
M5s/Pulp provider coordinator. The next required artifact is a corrected
SDK/provider handoff containing an admitted calibration record, measured timing
table and host-delivery proof. No ETA is recorded. The 6,386-byte receipt is
`docs/release-evidence/receipts/v005-a2-provider-status-sweep-20261231.log`,
SHA-256 `0b7c5f2f7b47cac4875cac7d1f0c07aee210bf68273fe216d91ecfbbcdb75ee3`.
This sweep does not qualify A2 realtime GPU support.

## 2026-12-31 merged-main benchmark harness rerun

The reusable benchmark harness was rerun from source
`f21a351cbdbf86f176996d595a38b5b589a90168`. `native/tools/test-benchmark-checks.py`
passed 35 tests in 0.945 seconds,
`native/tools/test-check-gpu-rates.py` passed 64 tests in 78.417 seconds, and
`native/tools/test-compare-hosted-gpu.py` passed 29 tests in 7.995 seconds.
All commands returned exit code 0. The 540-byte receipt is
`docs/release-evidence/receipts/v005-current-main-benchmark-20261231.log`,
SHA-256 `c9f87b5cbd28f328263de136e7facab74b66730266c4f7ee7ab43a588b8ea9e9`.
These are reusable harness checks only. They do not establish a same-host
product performance claim, A2 realtime GPU support, a signed package, live DAW
behavior or publication.

## 2026-12-31 merged-main release validation rerun

The release validation suite was rerun from the exact merged source head
`f21a351cbdbf86f176996d595a38b5b589a90168`, after the retained-account and
public SDK evidence merges. The governed-independent validator command was
`PYTHONPATH=tools/release /usr/bin/python3 -m unittest
tools.release.test_verify_v004_publication tools.release.test_verify_sdk_v004
tools.release.test_v004_checklist tools.release.test_stage_v004
tools.release.test_live_host_preflight`. It ran 165 tests in 324.940 seconds,
with 2 documented skips, and returned `OK`. The 577-byte receipt is
`docs/release-evidence/receipts/v005-current-main-validation-20261231.log`,
SHA-256 `4828d816d003dc0e1e8b62fb3eb07dccbc5ed2366884bc38f89d6d6913d17f3c`.
This is validator evidence only. It does not establish a native build, A2
realtime GPU support, package provenance, signing, notarization, live-host
behavior or publication.

## 2026-12-31 public Pulp 1.331.0 A2 preflight

The public Pulp v1.331.0 Darwin arm64 SDK was inspected without using it for a
TONE3000 build or publication. The archive is 197,620,857 bytes with SHA-256
`a93ca1911e207836b4ad5705f437e85686c3d0e6bcd1ee1f15f18ceda2d36135` and is
from source commit
`fea47dece38bdcf15feada15d20718e798d45e4e`. Its `sdk-provenance.json` is
1,295 bytes, SHA-256
`7e809b2c0370004b06a28920b015f5c7dccdf198a63a1fee0962c32ba1bb3f22`, with
`distribution_eligible=true`, `source_git_dirty=false`, and
`shared_provider=true`, but `exact_provider_proof=false`. The reusable receipt
is `docs/release-evidence/receipts/v005-a2-sdk-1331-preflight-20261231.log`,
SHA-256 `e8ba16c2e9b27ee6fc4dc870ac3ad2f35e5737e57495f06af23c39f64bc2322d`.

The SDK's `gpu_a2.hpp` is SHA-256
`ad0bed368f4474c9f0ffa413ce9b4fc256f9db260be1a5473393f2ff12d91034`. The
provider comments and Pulp's blocker document classify `GpuA2Session` as
diagnostic and uncalibrated, with a non-realtime session and dispatcher. No
calibration records or host delivery proof are present. This is a clean public
SDK preflight only. It does not qualify A2 realtime GPU support and it was not
used for a release build or publication.

## 2026-12-31 retained account action and silent restore repair

The account controls now expose no action until the saved-account probe answers.
After that check, a saved refresh grant is shown as `Sign Out` even before an
access token is loaded, during silent restore, or while offline. A missing grant
shows `Sign In`. `Sign Out` cancels pending restore work, erases the saved grant,
and returns all editors to `Sign In`. Opening the catalog performs the allowed
silent restore. If the first request showed Trending while restore was pending,
the editor reissues the catalog request after the shared session becomes
signed in, so browsing continues authenticated.

Source commit `e5a48c0e4a5a36d03308e953519ec4592a2e4d71` was created after
merging `origin/main` with `rerere` disabled. It has no A2/GPU provider change.
The governed build passed with exit code 0. The build transcript is
`docs/release-evidence/receipts/tone3000-account-saved-state-build-20261231.log`,
SHA-256 `5c15b98c5f7ca0d657045f2775c792d069c2e3e31b543b189baafbab58df13b8`.
The capture binary is 10,925,672 bytes, SHA-256
`e5a14a2ebc7d96ece394a886663f95272a3a594541cc28e3a99c0d671fe70d09`.
The restore binary is 1,680,560 bytes, SHA-256
`b49be0c9c79936ab6f5318b119f20f45a6b8c25682fb42d0b947829db2571616`.

Capture checks passed with exit code 0 for presets, EQ, catalog navigation,
Settings Escape, tier accessibility, and restored tier actions. Restore checks
passed with exit code 0 for shared labels, offline retained refresh, and network
recovery. The test receipt is
`docs/release-evidence/receipts/tone3000-account-saved-state-tests-20261231.log`,
SHA-256 `4ada77047c30a630f5709894903ec9b82941f42819dbf99ce3ee2f8436d3d943`. The
individual capture and restore receipts are committed as
`docs/release-evidence/receipts/account-capture-e5a48c0e.log` (SHA-256
`8feccd9a93fa9d00a8ae03c05d68f9cb088aa1e5a448d68144cb75f4407374ce`) and
`docs/release-evidence/receipts/account-restore-e5a48c0e.log` (SHA-256
`1c40153856fb65950d012ebf46078edaade508cccb30a0d588198180709b9f50`).
This evidence does not qualify A2 realtime GPU support, live-host behavior,
package provenance, signing, notarization, or publication.

## 2026-12-31 superseded retained-refresh-token review

The earlier Astra HOLD proposed keeping `Sign In` until an access token was
available. That behavior is superseded by the retained-account repair above.
The current product requirement is `Sign Out` whenever a saved account exists,
including while offline or while restore is pending. The prior review artifacts
remain historical evidence only and are not a release verdict for source
commits before `e5a48c0e4a5a36d03308e953519ec4592a2e4d71`. A fresh Astra exact-head
review is required for the retained-account state machine.

## 2026-12-30 diagnostic A2 provider adapter evidence

An isolated governed arm64 build checked the current A2 consumer against the
Pulp GPU provider API. The build used source head
`eb5234991d9b38e5d84fd44149a2e3316953c39f`, Pulp SDK 1.330.0 from source
`4cecd5753c73022ff79d78e05cd6b81bcb584ed1` (archive SHA-256
`e7cd70812ffde20404ec6ba63435abc5e3e8bb2869d1137490c31c9b42a1c050`), and
Vellum 0.2.15 (archive SHA-256
`fbadf81bcfe043f301a6212d7ea6dce6d4cfd24db620c11cf1e47cd5f133ec1a`). The
SDK exposed `T3K_HAS_A2_PROVIDER_API=1`, but no admitted calibration or
measured timing approval was supplied.

The governed command completed all 28 build steps. The executable used for
this run was 4,848,120 bytes, SHA-256
`c18829d6c4395a24508aefa3709ff696c58401a56d727509b70150568162cf59`, and
exited 0. The executable is retained as an external build artifact and is
intentionally not committed to this repository. Its transcript is 4,032 bytes,
SHA-256 `aa1801fcd47e99a69ff97fe4d0e7ae99c2829a794188eaf14a7449330811d5bb`.
The machine-readable receipt at
`docs/release-evidence/receipts/v005-a2-adapter-20261230/receipt.json` is 2,470 bytes,
SHA-256 `186763862dda6fad4cb4705b8d14fb08e53a3a9ac984e013e50fd91d29a63dae`.

The adapter covered 44.1, 48 and 96 kHz at 32, 64 and 128 frames with four
coincident CPU instances. Lite and Full provider construction refused with
`no_record` or `unreadable_record`. The final line was
`PASS CPU-only adapter and timed transport observer. No GPU admission.` This is
diagnostic CPU and API-wiring evidence only. It does not qualify A2 realtime
GPU support, live-host behavior, package provenance or publication.

## 2026-12-31 A2 adapter evidence split merged

The standing reviewer quarantined the original aggregate PR because its packet
included a prebuilt executable. It was split into [PR226](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/226),
the 2,470-byte receipt, and [PR227](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/227),
the text transcript and this ledger entry. PR226 merged at
`0a6add58dda72db6c01b8259b7e04ad8b0a1c144` from reviewed head
`f55aa76a9c76464f238c7dd71d39e47415966f7d`. PR227 merged at
`01c06b6bffe74d5db1b61c49bab399bb3524546c` from reviewed head
`e1a74eced86df5194f470abe7e06d77ad12dd6d3`. The executable remains an
external build artifact and is not committed to Git. These merges preserve
diagnostic CPU/API-wiring evidence only. They do not qualify A2 realtime GPU,
live-host behavior, package provenance, signing, notarization or publication.

## 2026-12-31 public SDK A2 capability scan

The public Pulp v1.330.0 Darwin arm64 SDK archive was independently downloaded
and matched its `SHA256SUMS` entry. The archive is 197,587,551 bytes with
SHA-256 `e7cd70812ffde20404ec6ba63435abc5e3e8bb2869d1137490c31c9b42a1c050`.
A bounded `strings` scan of `libpulp-gpu-audio.a` found `GpuA2Session`,
`GpuA2CalibrationResult`, `A2StreamingBackend`, calibration-refusal, provider
identity and A2 status symbols. The reusable transcript is
`docs/release-evidence/receipts/v005-a2-sdk-1330-symbol-scan-20261231/sdk-symbol-scan.log`,
1,547 bytes, SHA-256
`71697e496ac2ec911b10f0c00517aad1c3b701afb195d9f58f89987cd4d56d62`.
This confirms SDK capability and archive identity only. It does not establish
calibration admission, realtime deadlines, GPU model execution, live hosts,
signing, notarization or publication. Do not use it to claim A2 realtime
support.

## 2026-12-30 live preflight and restore test merged

The steward merged [the preflight and test repair](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/221)
at 23:46:02 UTC. The [merge](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/3a5d91cbf7dec81e08e2ac3d779b768dca6d225d)
has the [reviewed head](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/96d0556a2053935fed8b15837f52ac3ef36251a2)
as its second parent and an identical tree. All seven checks passed,
including the [macOS rerun](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52862849401/job/163648495470).
The [standing reviewer](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/221#issuecomment-8238355366)
approved that head. Astra returned an advisory PASS for the same head
after the test repair. Its private M5 report
`fleet-preflight-v005-ujc4U9qo/astra-repair-review.md` is 830 bytes,
SHA-256 `6af797bf0d914f86f47347d3d7cffa1348b433a1506dd69ec86f3957f8cfe131`.

The earlier installer predates the account and Settings changes. A new
signed, notarized installer needs fresh checks of all five installed bundles
and live receipts from Standalone, Logic (AU), separate REAPER sessions
(VST3 and CLAP) and Pro Tools (AAX). Verify saved sign-in and Settings
keyboard handling in the updated editor. No earlier host receipt transfers.
Realtime A2 GPU remains unverified. It needs paced Lite and Full runs with
one and four independent instances at 44.1, 48 and 96 kHz and 32, 64 and
128 frames, followed by observations in the live hosts.

### 2026-12-31 M3 preparation for the replacement installer

At 00:13 UTC M3 had no TONE3000 installation. It verified the 22 files in
the private test kit, checked REAPER's signature and confirmed a second
runner could not acquire the same lock. The 124 local checks covered
isolated project handling (52),
the runner and private output files (23), simulated module mappings (30)
and invalid installer inputs (19). Astra's final advisory PASS covered the
repaired failure reporting and configuration checks. No host was launched.
VST3 and CLAP still need separate live sessions after verification and
installation of the replacement package.

The private M5 receipts are listed below.

| Private receipt | Bytes | SHA-256 |
| --- | ---: | --- |
| `m3-kit-3/SHA256SUMS` | 2,061 | `11e106ab4f78587cdffd1f70c148220761f087e6b6bd874e9a3c12972900802d` |
| `m3-kit-review3.md` | 799 | `0c2ecf00eb3751bb103c9ee7282e6b3acedd9d498dc07fcdfd4fced757286212` |
| `m3-kit-transfer3.log` | 898 | `01abe967c80338f591cb7895a94ec5aed76b5d0d22e1d6ccec6f294a9612abf7` |
| `reaper-reference/test-capture-3.log` | 79 | `e656e197d4cd024e83d549554db8995db52374eae51990beb6574c6aac40f20e` |
| `reaper-reference/test-load-3.log` | 69 | `2404d0c111e3a00cc2b9e0d31b3e3eded2994c3458549a0486309529aaaff1d6` |
| `reaper-reference/test-package-proof-3.log` | 467 | `040f5c97a6551d2b0bdf9b17a49fff46f34ece152c8cdfbfb0af70063447e4d9` |
| `reaper-reference/test-session-3.log` | 79 | `e8b1262bb1ec27e9634e795506a0c05e3a8a5b76e6e1c194fdfd79256a328afd` |
| `branch-hygiene-0010/verified.json` | 2,145 | `7a69c903eaf72a12c1567b3786a9a0c7adaf5ecd3571701b809821c7a49a1af1` |

### 2026-12-31 merged branch cleanup

At 00:12 UTC, the remote had 209 branches before cleanup and 199 after.
[Main](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/9e9189ac43967f71860e295e80520e96f16340ee) stayed at the
[reviewed ledger merge](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/222).
Each removed tip was the second parent of a merge into main. The audit
excluded open PRs, release branches and every branch or tip checked out
in either local TONE3000 clone. A fresh remote inventory after pruning
confirmed that only the following ten refs disappeared.

| Removed remote branch | Merged tip |
| --- | --- |
| [`lane/t3k-ios-engine`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/14) | [`c3ef57c5efa1a95ca8686f75442f901b6515fcc0`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/c3ef57c5efa1a95ca8686f75442f901b6515fcc0) |
| [`fix/catalog-keychain-session`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/15) | [`91b6e754546257ef28e9dfffdfb398415b363537`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/91b6e754546257ef28e9dfffdfb398415b363537) |
| [`feat/gpu-eligibility-ui`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/16) | [`d82ecf308da3728fb8d6beaf44893032d0f113c5`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/d82ecf308da3728fb8d6beaf44893032d0f113c5) |
| [`feat/a2-container-validation`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/26) | [`c205d99635bc6644493607e89b57096813acf6d0`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/c205d99635bc6644493607e89b57096813acf6d0) |
| [`fix/tone-v004-pace-policy`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/25) | [`e939f65cf284cd81d9e861a7b691a584269d3964`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/e939f65cf284cd81d9e861a7b691a584269d3964) |
| [`fix/bundle-descriptor-reads`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/29) | [`43ea8ca3d08ecacf5b1325f9f96002f111d00440`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/43ea8ca3d08ecacf5b1325f9f96002f111d00440) |
| [`fix/t3k-96-phase`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/33) | [`3662f001802a7c32434796bc9dda3218a62453b2`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/3662f001802a7c32434796bc9dda3218a62453b2) |
| [`fix/v004-arm64-command-walker`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/34) | [`3e9cd0bba41d1d557fe54b15eff1c7bd3280d701`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/3e9cd0bba41d1d557fe54b15eff1c7bd3280d701) |
| [`fix/restore-canonical-0605`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/35) | [`0c7e0f9cc6b556f1020b5f1e926990d2652c81ad`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/0c7e0f9cc6b556f1020b5f1e926990d2652c81ad) |
| [`docs/gpu-recovery-0604`](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/37) | [`f8e4214d76dbdbac6ff24e987de0a99264221f25`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/f8e4214d76dbdbac6ff24e987de0a99264221f25) |

## 2026-12-30 v0.0.5 installed-bundle preflight on M5

The preflight previously rejected all five v0.0.5 inputs as an invalid
installer receipt. With `--release-version 0.0.5`, it checked the pinned
receipt `11cc0c7b6967b2d8322f5ad477d614cdba8f6c6b4bddf65a745e84d31b5fe48c`
against the installed Standalone, AU, VST3, CLAP and AAX bundles. All five
returned `ready_for_manual_observation`. The default v0.0.4 check still
rejects those inputs. All ten CPU A2 live cells remain pending in these
reports. They make no realtime A2 claim.

M5 retains all five reports privately. Their verified index
`after.SHA256SUMS` is 413 bytes, SHA-256
`5508a8332a74e1683f44cf844f13518138e9d26f424b2c5a268edae1d1b54a3b`.
The 18 focused checks passed on Python 3.9.6. The broader Python 3.14.6
run completed 411 tests in 438.447 seconds, with 408 passes and three skips.
The three native packaging tests passed separately over clean SSH with
`/usr/bin/python3`. The logs in the same directory are `validation-suite.log`
(SHA-256 `9f88a681048b5b13afb3b7ee7d6fa0e10d8b31b3c0b0ff76b018b52710bd939a`)
and `apple-packaging-39.log`
(SHA-256 `b3931d5d78fa4e24cdf6a9144f005d9dff4f42c960a6ecf8791584fb64e804fd`).

The initial [preflight change](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/048ab9afdeea225c59e8148e667fcbcab5039bd4)
received an advisory Astra PASS. Its `astra-review.md` is 1,165 bytes,
SHA-256 `4856e85dd68af3e90e9926228d46355edc1a1efce93c67ccf58ceaf709a49a6a`.
That review predates the test repair. The [macOS run](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52861332449/job/163643341029)
failed with `missing restore status`. M5 reproduced the failure on attempt
five. The isolated loop showed that an empty lookup had already finished
when the test checked for progress. The test now holds each unsuccessful
lookup until Login is queued, then checks that Login proceeds exactly once.
The product sign-in code is unchanged. The governed arm64 test executable
(1,650,176 bytes, SHA-256 `98807277a7ecce7aaa7eede8ed9622d45b05028a227cea4630560a07bb09ef30`)
passed ten consecutive runs. In the same directory, `catalog-fixed.log`
is 2,261 bytes, SHA-256
`95c2301f28f57821135419ade6c5a380b70a9d0b90d153d3ae678c0dc939188e`.

## 2026-12-30 follow-up for the account menu and Settings

The [UI source](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/7d134ce11e14933de93000cdad468ade0a8093f7)
recognizes a saved catalog entry without reading its password or renewing a
token on startup. **Saved sign-in** identifies an entry. **Sign Out** appears
after restoration. A plain Escape offered to the editor closes visible
Settings. Embedded macOS delivery still needs live verification. The editor
leaves keyboard ownership with the DAW.

The governed arm64 Release checks used Pulp 1.321.0, Vellum 0.2.13 and an
offline catalog fixture. The shared-session harness passed 10/10 runs
and the recorded replay.
The account-menu guard, preset and Settings controls, sign-in retry, catalog
navigation and two-editor Escape routing all passed. These test executables
are separate from the signed v0.0.5 package below. Its source and hashes
are unchanged.

The [focused test transcript](release-evidence/receipts/v005-ux-20261230/editor-checks.log)
contains the commands, outputs, exit codes, build log hash and Settings
fixture hash. It is 1,884 bytes, SHA-256
`e367735ad158a0389a1a68ab36c25efaf621a92973f6aec947b7d3bb9056585f`.
The lead's independent replay also passed. Its `focused-tests.log` is
919 bytes, SHA-256
`d609525bb677930e6e6c327e54d945eedcf4706970b52e3d8aa4d3e7f4d0f73f`.

| Test executable | Bytes | SHA-256 |
| --- | ---: | --- |
| `tone3000-test-catalog-restore` | 1,650,176 | `cb7f7d6e5dd81eb5770b674e424edfc30a132ad3add35a5c4d7f3224e2349682` |
| `tone3000-capture-main` | 10,895,160 | `8a88e639afbbdadba3507c1ccd7298b32ead239d5b696a25680f012bec1d94e3` |

## 2026-12-30 v0.0.5 signed package and publication state

The corrected v0.0.5 source is `c5f4044e73f998a5589a87d6ec03b9e3b1c6d42f`.
The governed package uses Pulp SDK 1.321.0 from source
`235132f6f963a7aed8a2f1f8505a7eb780dca90f` with archive SHA-256
`6a31b32f0846da7576731eba28e23fc060f18947820a7c9f9c9bc90d0f457624`, and
Vellum 0.2.13 with archive SHA-256
`9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`.

The exact five-format installer is
`TONE3000-0.0.5.pkg`, 95,324,063 bytes, SHA-256
`ca4bf9f9f94d199cf42ae76f7fa52d94c954ecf7dfa6192316459f4c7a529a6a`.
PACE sign-only verification passed with copy protection disabled. Apple
Developer ID Installer signing, notarization acceptance, stapling, Gatekeeper
assessment and strict codesign passed for Standalone, AUv2, VST3, CLAP and AAX.
The receipt JSON is SHA-256
`11cc0c7b6967b2d8322f5ad477d614cdba8f6c6b4bddf65a745e84d31b5fe48c`.
A draft GitHub release is prepared at
https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/tag/untagged-aaa5f25f0fadf53025a7
with the package, checksum and receipt assets. The v0.0.5 tag points to the
exact source commit above.

Live host verification is still open. The initial non-disruptive inventory found
Logic and AUHostingService still mapped the pre-install AU inode `1588333502`.
A recheck at 2026-12-30 21:33:38 UTC confirmed that Logic and the old helper were
closed, with no stale TONE3000 module mapped. The installed v0.0.5 AU remains
inode `1589300041`, with bundle SHA-256
`163d78e0474ef7a6a9f735c44ed7f90c3c397fc2d4a2c8fc8eaa9c531e909fc3` and main
executable SHA-256 `220d8752f901dfeb851d1f210663b5a4dd5034f39a3ae8a06695bf1e97cf5ac1`.
The recheck identity receipt is
`identity.json`
with SHA-256 `2a0d70e858f7b1a0b28742cb7eb4bbd06f6b2fd68762d0ff7eb5640ded1638dc`.
Fresh installed-byte validators also pass. AUVal succeeded with receipt
`recheck-mqgYnEcR/auval-v005.log` at SHA-256
`7c75fa237c46c510dede8d92571692ece7e2549e2e01ed44437c16954067b916`, and the
CLAP validator reported 16 passed, 0 failed, 5 skipped and 0 warnings in
`recheck-mqgYnEcR/clap-validator-v005.log` at SHA-256
`16fb055f6014761ae1f5631538b7a9bcf27d69034c3f535cab67902ef0cfc282`.

At 22:09:56 UTC Logic Pro loaded the installed AU and provider. Both mapped
modules matched their installed files. The live receipt
`recheck-mqgYnEcR/logic-v005-live-receipt.json` is 1,941 bytes, SHA-256
`ceb97308831f8008fb7bba0b8499ddb69f58595f7d7206d3cdf76496bb3b21c4`.
It records `host_verification=true` for the signed v0.0.5 package. REAPER and
Pro Tools still need independent live receipts before publication.

## 2026-12-30 private A2 worker preflight on M5

The signed package runs A2 on CPU. The private worker kit from
`37a9648d8c34f8fec1de1a212ecd965d8c2b947c` matched all 12 product
inputs. Pulp 1.321.0 calibration records matched all 12 Lite and 12 Full
cells on Mac17,7 with macOS build 26C62. At 22:42 UTC the plan verified
36 planned trials and logged active ninja, cmake and clang builds with a
load of 65.45. At 22:43:42 UTC the smoke check recorded load averages of
39.59, 54.87 and 47.33 and found Logic Pro open. The guard blocked both
48 kHz, 128-frame, four-instance trials before either ran. The manifest
records zero attempts. A2 realtime GPU support remains unclaimed.

M5 retains the following logs privately.

| Private M5 receipt | Bytes | SHA-256 |
| --- | ---: | --- |
| `kit/kit.json` | 3,249 | `1721f723302f0c8adf067eb728e86c14d1456dfa250722ad089884b132011c08` |
| `plan.log` | 1,248 | `fd2f193c76bd9fab4394564e53c0ef7ed1a36fd2a99c80577a76165ebe5d79ce` |
| `guards.log` | 1,990 | `2029dc91d44fd44d6aafce37267bea5d5179de84c5205086ad9b2b185ae13579` |
| `guarded-smoke.log` | 526 | `b394bffd3624a76cb64c9a61c8d4c224cdd5fef76a2c903cd1b98a53901b33ed` |
| `smoke/quiet.log` | 116 | `745bd57f29d10c309efa2f07cb021b06cd57768c45b51601e5220751883ecbfb` |
| `smoke/manifest.json` | 9,038 | `853b000ac68e6deea93624095537bbce6e62a6956eef680b9e75037b892b758a` |

## 2026-12-30 historical v0.0.5 exact-build package repair

This package-repair entry is historical and superseded by the retained signed, notarized package documented above. Its stage-only evidence remains useful for provenance history, but it is not the current release state.


The active release line is **v0.0.5**. The exact source head is
`c5f4044e73f998a5589a87d6ec03b9e3b1c6d42f`. The corrected governed arm64
release uses Pulp SDK `1.321.0` from source
`235132f6f963a7aed8a2f1f8505a7eb780dca90f` (archive SHA-256
`6a31b32f0846da7576731eba28e23fc060f18947820a7c9f9c9bc90d0f457624`) and
Vellum `0.2.13` (archive SHA-256
`9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`).
The governed arm64 build produced all five formats, each with bundle version
`0.0.5`, and M5 staging passed the corrected archive and forbidden-marker
preflight.

The earlier Pulp `1.330.0` / Vellum `0.2.15` package candidate and its
`95,073,498`-byte package hash are **held and superseded**. Its `pkgutil`
results are retained only as historical diagnostics and are not evidence for
this corrected release line. The historical receipt for this stage-only entry intentionally described the
stage tree before packaging. It predates the retained signed package documented
above and must not be used for publication.

The exact stage evidence is
`docs/release-evidence/v005-candidate-20261230/tone3000-v005-stage.bom` with
SHA-256 `b3ba6dfed7fda31d84436b554ea329f2ca6002576555546e200b4414c6176290`
and its full textual dump
`docs/release-evidence/v005-candidate-20261230/tone3000-v005-stage.bom.txt`.
The bundle path-to-main-executable mapping is
`docs/release-evidence/v005-candidate-20261230/bundle-path-hash-manifest.json`, plus the full regular-file path/hash manifest
`docs/release-evidence/v005-candidate-20261230/stage-path-hash-manifest.json`
(SHA-256 `ff684a86fb37352caec32e17712be67e5c092dfc0fb54efae3bfbca4dd9cae95`). The evidence receipt is
`docs/release-evidence/v005-package-repair-20261230.json` (SHA-256 `a9c19ff7a98881ae73f50f6e83eff23a39ab053d972601c327325274ec2f5a63`). This stage evidence remains unsigned and diagnostic. That statement applies only
to this historical stage tree. The retained v0.0.5 package above has already
passed the authorized PACE sign-only route, strict Apple signing, notarization,
stapling and Gatekeeper verification. Live Logic, REAPER and Pro Tools receipts
remain the current publication gate. A2 realtime GPU support remains unclaimed
until calibrated provider timing and live proof pass.

## 2026-12-30 post-merge v0.0.5 evidence

The candidate evidence PR merged through the steward at `58f2383643fdc7c471d9273bc2e77544434988ed`. The release lane remains v0.0.5. Its product bytes were built from source `c5f4044e73f998a5589a87d6ec03b9e3b1c6d42f`; the merge above adds the documentation receipts only.

The reusable benchmark harness passed on M5 from the merged tree. `native/tools/test-benchmark-checks.py` passed 35 tests, `native/tools/test-check-gpu-rates.py` passed 64 tests, and `native/tools/test-compare-hosted-gpu.py` passed 29 tests. Every command returned exit code 0. The 1,059-byte transcript is `docs/release-evidence/receipts/v005-candidate-20261230/benchmark-harness.log` with SHA-256 `f80882df1dceaf39e63ba9948e7f904a687268d836589e816dee5ff870da40d4`. These are reusable harness checks and do not establish a same-host product performance claim.

The clean unsigned diagnostic package contains all five format roots. `pkgutil --payload-files` found 166 payload entries and zero AppleDouble entries. The component receipt is `docs/release-evidence/receipts/v005-candidate-20261230/package-components.log` with SHA-256 `585fe3a9da61a96e93518570c7d9936d304387491f6b93d859a9ce93b6a1601a`. The package itself is 95,072,371 bytes with SHA-256 `e59f702b21cf8b54debb1228a84531dd32a89154ed49375d0b20d93b7a9997f3`, remains unsigned and diagnostic only, and is not eligible for publication.



## 2026-12-30 v0.0.5 candidate build and A2 boundary

The v0.0.5 candidate was built from merged `origin/main` at
`c5f4044e73f998a5589a87d6ec03b9e3b1c6d42f`, which includes PR 208's sign-in
retry fix, PR 209's version bump, PR 210's build-evidence ledger and PR 212's
catalog retry and token-renewal fix. The governed arm64 Release build used the
official Pulp v1.330.0 SDK archive, 197,587,551 bytes with SHA-256
`e7cd70812ffde20404ec6ba63435abc5e3e8bb2869d1137490c31c9b42a1c050`. Its
`sdk-provenance.json` is SHA-256
`4c7a2a76d6053440ba7268156562390b3b6d9133d9cfc204c311942f9ef60f15` and
records `sdk_version=1.330.0`, `source_git_sha=4cecd5753c73022ff79d78e05cd6b81bcb584ed1`,
`source_git_dirty=false`, `distribution_eligible=true` and
`exact_provider_proof=false`. The configure used `T3K_BUILD_VERSION=0.0.5`,
`T3K_REQUIRE_A2_PROVIDER=ON`, and the local `offline-test` catalog client.
CMake defined `T3K_HAS_A2_PROVIDER_API=1`.

The fresh four-format bundles are local validation bytes. Their main
executables and whole-bundle fingerprints are:

| Format | Main executable bytes | Main executable SHA-256 | Whole-bundle SHA-256 |
| --- | ---: | --- | --- |
| Standalone | 8,514,376 | `887093d946d3b1c510047563b0e694902d8ed9f53446d8b1f587373dd7237f87` | `c7ea9fa913826c3c2ff381055048397bcad18f55a9668269ae9e311c17841e9b` |
| AUv2 | 6,562,680 | `39b5f7e96f7209e1dc9be4f147c0e9bb36dac78f13f08eb1deeed13509ee9a1b` | `42416439d239e96a906fdbc5d8e7baf47e61472294797bd5bbd9b55e0bdefe57` |
| VST3 | 6,619,384 | `e097b397a38afb567db51f25ec7cf44950ec14404413c152de6851f5cd742b3e` | `648619a00b074045be455504c5baeac469ef9e4a0d4cee2ecc7f72ddf3315ecf` |
| CLAP | 6,640,328 | `63834609840510b85ed5b035d3f4516c97b6d57a9719ef1fa2d9e9db38122794` | `e5c060a4c91895fd3e19603a9f411d47cb379d38c84319fdf7cff447baa8cc76` |

Focused test executables all returned exit code 0. Receipts are retained under
`docs/release-evidence/receipts/v005-candidate-20261230/` with these SHA-256 pins:

| Receipt | SHA-256 |
| --- | --- |
| `tone3000-test-catalog-restore.log` | `1c40153856fb65950d012ebf46078edaade508cccb30a0d588198180709b9f50` |
| `tone3000-test-a2-request.log` | `b5bf6945e6c7f2cc6e1f24117b4daa002f037ba45e6ccd535ee1e8868efcf4dd` |
| `tone3000-test-a2-adapter.log` | `9f700a3dade5ab7851230a0b5aff0d2d7b6eb571dcf32b5e3b3e879296b45aa2` |
| `tone3000-test-a2-worker.log` | `86678da36d3879091ea6bc87c7a1f9ffb712a7f5d3092ad0ddc2cb58440752df` |
| `tone3000-test-a2-multi-instance.log` | `8288aef4fbc045319c9df0309ae2a8df853ab3eb879d9145ea9461608e759213` |
| `tone3000-test-a2-callback-timing.log` | `1780a38a17dd8547bc765ad296deef3859d1ffe93405faa605d6ad82a0903e75` |
| `sdk-marker-scan.log` | `e91422c90c3fbb0f279a4dd2398416fc251f1f850844554f265d53d38fc8876e` |
| `bundle-marker-scan.log` | `3ffd7f9b523e14784c6fa8dbc5d063a45dd734519c0a89db5f48145e79d9b5a0` |

The catalog restore test passed the shared sign-in session and retry state
cases. The A2 request, adapter, worker, four-instance and callback-timing tests
cover 44.1, 48 and 96 kHz, 32 through 1024 frames, and four coincident CPU
instances. The adapter receipt explicitly says `PASS CPU-only adapter and timed
transport observer. No GPU admission.` These tests prove guarded API linkage,
CPU/fallback behavior, sample-rate handling and instance isolation only. They
do not qualify A2 realtime support. The private blocking-readback probe remains
excluded.

The local AAX configure and governed `Tone3000Native_AAX` build also
succeeded with the external Avid SDK supplied separately.
The candidate AAX bundle is 46 MiB with whole-bundle SHA-256
`f5481e134ad756fb6ea1073b4dd9e44ccf43530129389ac1caa8a7d8b03d7078` and its
main executable is 7,583,736 bytes with SHA-256
`6cdce65c35cbb49fff28033af564ae8390ef4f7a499b4607f3b4550469cd288b`. The
AAX preflight receipt is `aax-preflight.log`, SHA-256
`22824c7aedca7b48c1cb23903e5b98370e3c0875ace5508a15705c97c062c4c6`. It
records an ad-hoc linker signature and the expected strict-codesign failure
for unsigned validation bytes. The build uses the same non-registered
`offline-test` catalog client and is not a distributable release. No Apple
Developer ID or PACE signature is present. The first local five-format pkg was
rejected after `pkgutil --payload-files` found 331 entries including 165
AppleDouble members. Its final rejected hash was
`62466ea226e5d751c4a2dc2f7c87050382cfd3ae28592109370115f4163164ef`. A clean
diagnostic replacement `TONE3000-0.0.5-unsigned-clean.pkg` was rebuilt from
the expanded payload with those AppleDouble members removed. It has 166 payload
entries, zero AppleDouble members, is 95,072,371 bytes and has SHA-256
`e59f702b21cf8b54debb1228a84531dd32a89154ed49375d0b20d93b7a9997f3`. Its
preflight receipt is `package-preflight.log`, SHA-256
`f03d2ff38a99535b624964d01c7c644e995dce4e2c7c2fb0816d58f9a6dce7d2`. The
replacement remains unsigned and diagnostic only. Its BOM ownership and all
release signing, notarization, PACE and host gates still require the governed
release packaging path.

## 2026-12-30 official Pulp 1.328.0 SDK eligibility refresh

The newest official macOS arm64 SDK was downloaded directly from the tagged
Pulp v1.328.0 release and verified before any consumer build. The archive is
197,543,164 bytes with SHA-256
`cfb6c399d2595148ee1bbae583869565b983116df6d660b3b928b37ee5559b2f`.
Its provenance file is 1,295 bytes with SHA-256
`f8b15327db24f18f4a74ad5eaeca2e6b2aa33d8557c772a21524b7b2d902ac7d` and
records SDK `1.328.0`, source commit
`ffc0e4a0b82b343e713ed0b6dd24d6ebf386814f`, `source_git_dirty=false` and
`distribution_eligible=true`.

The archive contains `include/pulp/gpu_audio/gpu_a2.hpp` and
`lib/libpulp-gpu-audio.a`. The tracked library is 1,672,272 bytes with
SHA-256 `daa04e0930b10fe08c2d6367cec64e84c28da796500f26944618bcbbf2ce892d`.
The A2 header is 11,049 bytes with SHA-256
`ad0bed368f4474c9f0ffa413ce9b4fc2569fdb260be1a5473393f2ff12d91034`.
The SDK provenance reports `shared_provider=true` and
`exact_provider_proof=false`. The header labels `GpuA2Session` diagnostic and
uncalibrated, serialized non-realtime work. It explicitly requires a
non-realtime dispatcher and does not qualify a realtime deadline. This inspection did not verify the separate calibrated realtime node.
The SDK was not used to rebuild or publish v0.0.4. The private blocking-readback probe remains
non-qualifying evidence.

## 2026-12-30 post-merge admission and public-byte verification

The publication-verifier repair in PR 183 merged through the steward at
https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/3b2e884f76b1b4bf97bcfbe89a9c4cc220815437.
Its approved head was
https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/22e7f1594fd0325f7255c03172aa7434dc085795.
On the merged `origin/main` head, the focused publication suite passed 29/29
with `PYTHONPATH=tools/release python3 -m unittest
tools/release/test_verify_v004_publication.py`.

The public v0.0.4 package was downloaded again from the release URL. It is
95,230,327 bytes with SHA-256
`b3621b8f67873eb8407c5ae2ed6b4aabba7a09a2590efd3f1b9805bf59a977ae`.
The 85-byte public checksum asset has SHA-256
`ebf5a006d3c0bc16c5b8dbccb1a85b6171dd2c85652132e811b1ecbe4f64d981`.

The exact public package was installed on M5 through the
scoped installer wrapper. The private install and strict-codesign receipt is
`exact-package-install-codesign.log`,
990 bytes, SHA-256
`0fb6d0509f47204f457d76d008b3a930026ff2bc0113a1a5b7bb77f577222286`.
It records package version `0.0.4`, the public package hash above, and version
`0.0.4` for Standalone, AUv2, VST3, CLAP and AAX. Independent checks passed
`pkgutil --check-signature`, notarization trust, stapler validation, Gatekeeper
assessment and `codesign --verify --deep --strict` for all five installed
bundles.

AUVal was run from a headless SSH session and failed to find the component. The
unqualified diagnostic is recorded in
`auval-aufx-TnPv-Gnrs.log`,
511 bytes, SHA-256
`e41c9727e280e115dc7a59cc905e4d0488e72b7206eb8abaa96dc126e0993c06`.
No GUI host receipt was produced by that run, so it does not qualify live
Logic, REAPER or Pro Tools verification.

PR 202, the ledger and benchmark repair, is merged at
https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/bce4bd8f97405712b3c4ac5c5862e0cfa1bae828.
The merged ledger at that head had SHA-256
`4a563002c40b627f2d46d7eb67cfb5da081f0bc1b8036bf5d35fb8a075119919`.

PR 198 was steward-merged at
https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/ba1504c68b932dfe446b3018b814f36d0544376f
from approved head
https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/7c4ea72cddd8e57ac2c6b1e4106bc669b071ad35.
The exact-head steward handoff succeeded with status context
`shipyard/steward-handoff` at `2026-12-30T10:28:42Z`, description
`Managed handoff TONE3000-PR198`. GitHub issue events record the
`shipyard:managed` label at `2026-12-30T10:28:49Z`, removal of
`shipyard:unmanaged` at `2026-12-30T10:28:54Z`, and merge/close at
`2026-12-30T10:34:40Z`. The workflow change remains compile-time/build-guard
coverage only and does not qualify A2 realtime GPU support.

The remaining release follow-ups are the official corrected A2 provider and
SDK with calibrated realtime timing evidence, eligibility UX update, and
formal live Logic, REAPER and Pro Tools receipts against the exact public
bytes. The CPU matrix and the private blocking-readback probe do not qualify
A2 realtime GPU support.


## 2026-12-30 public v0.0.4 and benchmark status

Public v0.0.4 is published at
https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/tag/v0.0.4.
The tag points to source
https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/ddde6fd3e75fee6523d4854cf436ae772aa7c78a.
The published `TONE3000-0.0.4.pkg` is 95,230,327 bytes with SHA-256
`b3621b8f67873eb8407c5ae2ed6b4aabba7a09a2590efd3f1b9805bf59a977ae`.
Its public checksum asset has SHA-256
`ebf5a006d3c0bc16c5b8dbccb1a85b6171dd2c85652132e811b1ecbe4f64d981`.
The package receipt has SHA-256
`666ccd7c20a9d2cf3b55fe9f0140dd09968753d0051b5e24ae60f0875d8d891e` and
records Pulp SDK 1.321.0, Vellum 0.2.13, `pace_verified=true`,
`copy_protected=false` and `a2_execution=cpu`. PACE sign-only was used.
Fusion and wraptool were not used. The package signature, stapling and
Gatekeeper checks passed on the public download.

The benchmark update merged as
https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/199 at
https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/05dfcf8d82b2512e41bdda7fcda9fdd1a0639ab6.
The merged benchmark page
SHA-256 is `f3545789c6e864d3620742defad9d011843c394b57e55da03e5c069dfe7bdb37`.
The short 48 kHz, 128-frame VST3 comparison reports 28.8% lower render CPU
and 32.4% lower callback p95 for three qualifying one-instance presets. Two
presets also qualify with four serial instances at 24.8% lower render CPU and
15.9% lower callback p95. Marshall is excluded after its upstream solo gate
failed. Ampeg missed four-instance deadlines in both attempts. These figures
do not establish sustained DAW performance or GPU delivery.

https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/196 merged the
corrected A2 guard ledger at
https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/bf1e88e4be9bd85d61530a0ba6e43bddf97e4ed8.
https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/198 was
steward-merged at
https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/ba1504c68b932dfe446b3018b814f36d0544376f
from approved head
https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/7c4ea72cddd8e57ac2c6b1e4106bc669b071ad35.
The change remains a compile-time/build-guard follow-up. A2 realtime GPU
support remains unclaimed until the official corrected SDK and calibrated
runtime proof exist.

## 2026-12-30 A2 provider build-guard handoff

Source commit `45bf2df4fad04abbdfe1645c565ace2214017be1` (PR 195) is the
implementation reference for the A2 provider configure option and its CMake
probe. The implementation and its tests live in that source change; this
status ledger records the handoff and does not independently assert that those
guards enforce a release decision.

The PR 195 review packet records its isolated checks and native admission
transcript (`05d8b9c22238f94f38d8f515909fa06b77c729c9da3fd7142f2d17b57222c105`).
Those are review artifacts, not new verification performed by this document.

The macOS acceptance workflow follow-up was PR 198. Its workflow commit was
`5ee7ea2efef8d0a3383119bb7a768a40ad12fc70` and its approved exact head was
`7c4ea72cddd8e57ac2c6b1e4106bc669b071ad35`. It was steward-merged at
`ba1504c68b932dfe446b3018b814f36d0544376f`. Consult the merged workflow and
its current checks for the acceptance-build configuration. This ledger does
not claim an independent workflow or SDK result, and the change does not
claim A2 realtime support.

PR 197 was steward-merged as merge commit
`268555ceffe00d9d40c7f418963faf34c4bc7181`. Review and steward handoff
evidence remain outside this ledger, so an untracked receipt or historical
handoff message is not current admission proof.

These entries are compile-time handoff references only. They do not qualify A2
realtime GPU performance or authorize a GPU release claim. Any A2 GPU status or
eligibility copy remains withheld until calibrated timing and live-host proof
exist.

## 2026-12-30 corrected v0.0.4 package handoff

The corrected five-format installer is ready for live-host verification from the
merged source head `ddde6fd3e75fee6523d4854cf436ae772aa7c78a`. The exact private
package is `TONE3000-0.0.4.pkg` (private release artifact),
95,230,327 bytes, SHA-256
`b3621b8f67873eb8407c5ae2ed6b4aabba7a09a2590efd3f1b9805bf59a977ae`.
Its checksum file SHA-256 is
`ebf5a006d3c0bc16c5b8dbccb1a85b6171dd2c85652132e811b1ecbe4f64d981`.

The package receipt is
`receipt.json` (private release artifact),
SHA-256 `666ccd7c20a9d2cf3b55fe9f0140dd09968753d0051b5e24ae60f0875d8d891e`.
It records Pulp SDK `1.321.0`, Pulp source
`235132f6f963a7aed8a2f1f8505a7eb780dca90f`, SDK archive SHA-256
`6a31b32f0846da7576731eba28e23fc060f18947820a7c9f9c9bc90d0f457624`, Vellum
`0.2.13`, Vellum archive SHA-256
`9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`,
`pace_verified=true`, `copy_protected=false`, and `a2_execution=cpu`.

Apple notarization submission `1a213bb5-bcad-4f44-9c06-77e3d0b05cb8` was
accepted. The package was stapled and rechecked at
`2026-12-30T06:31:43Z`. The notarization record SHA-256 is
`fe33a03f59a64d3c705f6a8c8b7750b713eedee2cf47bbda1459c2613a3d2d5f`.
AAX uses the approved PACE sign-only flow. Fusion and wraptool copy-protection
workflows were not used.

The exact package was copied to M5s and installed through the scoped
`claude-install-pkg` wrapper. The installed executable hashes match the
package-expanded payload for Standalone, AUv2, VST3, CLAP and AAX. M5s has
Logic Pro and REAPER installed. Pro Tools is not present on M5s, so the AAX
host receipt still needs the M5 Pro Tools host.

The earlier frozen M5s A2 CPU check is historical evidence only. Its report SHA-256
`014440cd0cfd89bc508dac03acecfd81afdf5b20052a8535be13df5bfce240a8` and
check-program SHA-256
`faa1541efc0d9020ea2a7981bc191f8cc22b1fefcb7ade68661ec7092c2d4512` belong
to an older installer and cannot certify this package.

A fresh exact-package rerun started on M5s at 2026-12-30T06:32:39Z and ran
for 809 seconds. It covered all 108 settings across 44.1, 48 and 96 kHz,
32/64/128 frames, one/four instances and Lite/Full tiers. All 108 runs passed
with zero status or bundle problems. The report SHA-256 is
`7e8dd076206be040b2f0a4e618e8e467e5e0d5edb0426d8e4332fa86eb7db1c6`; the
runner SHA-256 is
`87a68965e56158f6bafc6ea5eca0333c578e313a9b16986792e65e309e07b2ae`. The
publication checker is bound to receipt SHA-256
`666ccd7c20a9d2cf3b55fe9f0140dd09968753d0051b5e24ae60f0875d8d891e`, package
SHA-256 `b3621b8f67873eb8407c5ae2ed6b4aabba7a09a2590efd3f1b9805bf59a977ae`,
and source `ddde6fd3e75fee6523d4854cf436ae772aa7c78a`. The matrix log SHA-256 is
`f0e8c7c1c18fdb9a9a5e50b741431aefec169902b71bef97b5ca66224ff6e25e`. This is CPU A2
evidence only. It does not qualify A2 GPU realtime support.

Public publication is complete. Remaining follow-ups are exact live receipts
for Standalone, Logic AUv2, REAPER VST3, REAPER CLAP and Pro Tools AAX,
including catalog sign-in, settings, model load, reopen and logout
observations, plus the official A2 GPU provider and SDK with calibrated timing
and eligibility evidence. A2 GPU realtime remains unclaimed. The CPU matrix is
evidence for the CPU path only.
The exact live UI wording remains part of host verification. When an approved
A2 GPU provider and calibrated timing records exist, update
the eligibility copy and release contract in a separate reviewed change.
M5s has also marked the private handoff open pending the owner decision on the
A1 opt-in and the fleet publication go. This is an ownership gate, not evidence
that the CPU matrix failed.


## Evidence through 00:01 UTC on 2026-12-28

**The five-format private installer passed signature and payload verification.** The public version
remains [v0.0.3](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/tag/v0.0.3).
The measured builds below are private diagnostics. A2 GPU playback is unqualified.

### Scope and ownership

v0.0.4 ships A2 Lite and Full on the CPU and A1 on the GPU. The next version
adds realtime A2 on the GPU for verified Mac configurations.
Its product matrix covers one and four independent instances at 44.1, 48 and
96 kHz with 32, 64 and 128 frames. Record each outcome. Only offer GPU
processing for a matching Mac model, GPU, macOS build, SDK and provider
revision with passing evidence for the selected tier and host configuration.
An untested or failed combination must use CPU and explain why. A missing
audio block fails that GPU case, including a miss by both the GPU and its
CPU substitute. New rigs start on CPU with GPU support built in.

M5s coordinates the provider and official SDK. M5 owns consumer
integration, the independent product matrix, packaging, live tests and
its own calibration window. The M1 Max and M3 Ultra are candidates for
additional measurements. No official A2 calibration result is recorded here.
The next SDK must be verified by tag, source revision, archive and provider
hashes, and a clean marker scan.

The current integration plan keeps Lite and Full calibration records in the
signed plug-in and application bundles. Pulp checks a record against the
running system. TONE3000 must supply host timing and count concurrent GPU
streams across hosts. A fifth stream, unavailable count or missing timing
must leave the new request on CPU. This contract still needs verification
against the official SDK.

### Official Pulp 1.330.0 SDK refresh (2026-12-30)

The official macOS arm64 SDK archive is
[`pulp-sdk-darwin-arm64.tar.gz`](https://github.com/Generous-Corp/pulp/releases/download/v1.330.0/pulp-sdk-darwin-arm64.tar.gz),
197,587,551 bytes, SHA-256
`e7cd70812ffde20404ec6ba63435abc5e3e8bb2869d1137490c31c9b42a1c050`.
Its release tag resolves to Pulp source commit
`4cecd5753c73022ff79d78e05cd6b81bcb584ed1`. The extracted
`sdk-provenance.json` has SHA-256
`4c7a2a76d6053440ba7268156562390b3b6d9133d9cfc204c311942f9ef60f15` and
records `sdk_version=1.330.0`, `source_git_ref=v1.330.0`,
`source_git_sha=4cecd5753c73022ff79d78e05cd6b81bcb584ed1`,
`distribution_eligible=true`, `platform=darwin-arm64`, and
`profile=official-release`.

The SDK provenance and `PulpConfig.cmake` report
`PULP_GPU_AUDIO_HAS_DAWN_SHARED_IO=TRUE`,
`PULP_GPU_AUDIO_SHARED_CONVOLVER_ENABLED=ON`, and
`PULP_GPU_AUDIO_EXACT_PROVIDER_PROOF_ENABLED=OFF`.
The shared-I/O flag is a producer capability only; it does not establish an
authenticated A2 provider, calibration, realtime scheduling, deadline
determinism, or live-host qualification. The A2 GPU gate therefore remains
closed, and v0.0.4 must continue to describe A2 as CPU-only until those
independent records exist.

### Package rehearsal

The [readable-resource repair](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/105)
landed with its reviewed head as the second parent of
[the source built here](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/972543464e185f7ac9dcd1fcdaf9db4bb850c09c).
The governed arm64 build completed all 196 steps with the official
[Pulp 1.319.0](https://github.com/Generous-Corp/pulp/commit/e3d16c0cebd363d1f00bffdcb79ac0c023924c36)
and [Vellum 0.2.13](https://github.com/Generous-Corp/vellum/commit/b3a316e926cab262e3c41890e8393b795f0bad4d)
inputs. The SDK archive hashes are recorded below under **Official archives and functional checks**.
The marker scan passed for 117 SDK libraries, five executables and five provider copies.
The dependency check traced 100 objects, 34 imported libraries and three generated
libraries. All 75 notice and receipt files matched source bytes and mode 0644.

All ten functional groups passed, including 207 eligibility checks, 44 A2 import
checks, Lite and Full CPU restore at 44.1, 48 and 96 kHz with both GPU preferences,
and hosted-format and state checks. The installer rehearsal matched
165 paths with zero AppleDouble members. The staged executables retained these hashes.

| Unsigned executable | Bytes | SHA-256 |
|---|---:|---|
| Standalone | 7,072,696 | `4d252fb74ccbcebbefab91454f420cf898398986078d96744397c384be3f037a` |
| AUv2 | 5,338,392 | `254351437a2979ebf474e6421e325205a1c1b62e0f0a0a99fe885336156ee87e` |
| VST3 | 5,405,944 | `8b248cc4bc41a5f490865ac85b3406022979483dc573d99f075e1d01e435a115` |
| CLAP | 5,399,640 | `a937918b1bf28c33153ee8065356ef49bfcc2f82a8f1200515a21124e5297fcc` |
| AAX | 6,153,176 | `ed8c833c40b4d4030cd5ea825dacc65ad64e0d76d404a405fd31bf25a8f5e4f1` |

### Signed bundles and Avid checks

The rehearsal used the same merged source and official SDK as the unsigned
build above. Each bundle passed strict Developer ID verification with the
expected certificate, timestamp and hardened runtime. The executable comparison
accounted for signing changes. The checks also covered the embedded provider,
resource contents and file permissions. AAX used PACE signing without copy
protection. A temporary helper preserved file permissions during copying and
required an unambiguous sign-only verification result.

| Signed executable | Bytes | SHA-256 |
|---|---:|---|
| Standalone | 7,049,920 | `66f596339050be258fac57e1f37d03aedcaaf8456278253743238f81fb42876c` |
| AUv2 | 5,325,696 | `6b0a2779402050a897d78457183c0220df19a3bdade5fe7e0d529286272383ae` |
| VST3 | 5,392,864 | `10f01813f7b733b820d3e57d714f8677662ee82a653160b9e01dbe69eb00371c` |
| CLAP | 5,386,592 | `d41e2026073010d2188b3a904d87fe705259762a081a99c8cad5007e5c56d825` |
| AAX | 6,135,744 | `e04418bbd98e1b66ed83a9f7c60843f8734235ce4a32472d541ceec8c784096d` |

The Avid validator passed description validation, load and unload, parameters,
data model and fast random parameter traversal. An independent check found
one complete result for each of the five tests. The AAX tree remained
`a595185d9b72470c6cb334b1c58d40fdb137149870c877c302dbc45da05777b2`.
The original run used a disk information adapter confined to DTT. The
same five tests then passed with stock disk tools after unmounting two
idle test images, `T3KTest` and `T3KRAM`. The AAX executable, bundle tree and
vendor tool hashes matched across runs. The installer receipt references the
first run. The stock rerun is independent supplemental evidence.

The combined installer passed Developer ID Installer certificate and team
checks with a trusted timestamp. Before and after signing, all 195 raw payload
entries matched the bills of materials with no AppleDouble members. All five
expanded bundles retained their verified trees. Negative tests rejected
19 changes to the Avid and signing records, substitution of another signed
bundle, a change during payload verification and a different certificate.

These results cover the signed rehearsal only. The build predates the A2
session work. It has no approval for distribution, notarization receipt or
live Pro Tools result.

### Merged changes

The [four-instance test](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/b4770f322e9453bbed64928b0fc9b4783b1ed0c2),
[live-host preflight](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/871897221eb5b3145e7badf57a9a4faf90916c1e),
[previous status](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/26e45d73170fdb3f28299eb9028b6468f6fda7a2) and
[six-buffer CPU test](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/504d53e873edd681126d9d05fa653619c364b3dc)
each landed with the reviewed commit as the second parent. The
[host checklist](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/871897221eb5b3145e7badf57a9a4faf90916c1e/docs/release-v0.0.4-live-host-15-minute.md)
covers 18 live observations per format. All 90 still need to be collected on
the approved release. Keep macOS first and continue checking shared changes
on Linux and Windows. Platform CI cannot establish live host support.

The [CPU evidence update](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/c3062c67c41b9d2ff2a40e2d1e43583e31c0ce87),
[sample-rate change during a restore fade](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/3855ce4184231b4da4bc78d104611793d2802393) and
[strict silent-track check](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/c25f5be6c28152ab3663a86f57e358736595cfbd) also landed with their reviewed
commits as second parents. The [CPU default and saved GPU preference checks](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/1f7185baf15b956f7e7eaa64096a35b2a757ee83)
landed with the reviewed commit as second parent. These changes postdate the
rehearsal source.

### Runtime evidence and limits

The [pacing change](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/f14d4cf0c0a64658e4422e68a5a1738ab0fcaa1d)
and [previous ledger](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/9a2900cd15c2f2409cac95e07d0cc9171f9cd6ec)
merged after the package source above. In separate A1 diagnostics with a 128-frame
model quantum, each run recorded 94 lanes across three host rates, three callback
sizes and one or four instances. The first three-block lead run in this set had
36 fallback blocks, four double misses, three recordings above the residual limit
and two overruns. Repeating with three blocks and then four gave zero for those
four counts and a worst residual of −98.16 dBFS. All three runs failed the load
and thermal checks. The diagnostics also recorded late callback starts and a
44.1 kHz impulse position or amplitude mismatch. No timing or reliability claim follows.

The [merged scheduling diagnostic](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/774bd92a52c3c707c023a3f81f56d21baf699859)
recorded the worker startup result and render-thread priority for one and four instances at 48 kHz
and 128 frames. Load and thermal conditions again excluded performance claims.
[The Pulp A2 session change](https://github.com/Generous-Corp/pulp/pull/14380)
merged. A separate private SDK probe used one or four CPU lanes with missing
or unreadable calibration and both model tiers. All eight runs reported zero
GPU blocks and zero measured error against delayed CPU controls. This did
not measure GPU performance or qualify a one-instance calibration cell.

### Private follow-up

A separate, unmerged A1 experiment used the same official SDK with CPU
selected for new rigs and GPU enabled at build time. The ten functional
groups and unsigned staging passed. A three-stage request reported 1,440
samples at 44.1 kHz and 1,536 at 48 kHz. At 88.2 and 96 kHz it kept the
preference on CPU with 42 and 76 samples of rate-conversion delay. The
48 kHz restore comparison measured zero peak difference. This narrower
policy has no release approval. The A1 tests do not establish realtime A2.

The updated private A2 probe reported zero peak error for 12 CPU fallback
cases. Eight reported `no_record` and four reported `unreadable_record`.
The separate sibling isolation control reported a peak difference of
0.236467. A fresh build from clean private source reproduced both test
executable hashes and all 12 cases. Each reported zero GPU blocks. The
private SDK is excluded from the release.

A subsequent private diagnostic passed 232 eligibility cases and 44 import
checks. It checked 72 combinations of setup metadata
with missing or unreadable records. The 12 audio comparisons used only the
48 kHz, 128-frame model quantum. They matched the CPU references with zero
GPU blocks. No valid machine record was applied. This covers refusal paths
only. The setup rows do not exercise the three host rates.

### Independent A2 CPU instances

[The four-instance regression](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/110)
passed on macOS at [this source revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/bd692cb0525cd19ced0f751b6e3046b2c679ec5c).
It checked 128-frame buffers at 44.1, 48 and 96 kHz with synthetic Lite and
Full models. The four instances kept separate histories and the surviving
instances continued to match their references after one was removed.
Changing just the delayed convolution tap or just the output scale changed
the result for each tier.

The merged regression extends that check to 32, 64, 128, 256, 512 and
1024 frames using a fixed 128-frame reference. All 36 CPU cases passed.
The largest reported restore difference was 1.58325e-07. Conversion latency
was 29, 0 and 76 host samples at the three rates, respectively. These
headless results concern CPU processing only.

### Local receipts

| Evidence | Bytes | SHA-256 |
|---|---:|---|
| Unsigned build | 1,769 | `3deefbfe4008e282a2a1f61f51fb114182ff5cdff9829faeff34c4bf5ff0e731` |
| Marker and binary inventory | 2,296 | `4f9ae3f742636d739c608ae63960b63bee69a6940cd79bbc72becc75dd03c6a9` |
| Resolved dependencies | 1,038,625 | `8434882575e122785ebd3ba4688866a00ccf56c23b511edbc1655bf976c6afa6` |
| Distribution resources | 16,192 | `f731856c08e040aa701f833dc5e42eb83fc57ff185d0be243915dd6b18eb1a10` |
| Ten functional groups | 3,481 | `1701fd967dbe9103f0297d89e742fbaeb135e958cbe353fbb6781f2cbcfc7e9b` |
| Staged payload | 1,629 | `589e2e691c3adbf68a28a445c17f7cea7d4e2b310020365748ebadd6a1bff8cf` |
| Installer rehearsal | 2,259 | `e57c575cef589be29631e087dc624682088cd79551b209c1781b32de4252887a` |
| Lead 3 under load | 120,573 | `f0f9e4c91f6150ed1cc00f8674b61ef59a3cfcb9ee2baa3c1dc707173f8f385e` |
| Lead 3 repeat | 120,349 | `530a6306617822dcc40a9fab66dd38c6de8ca77af5e979600730cc5059eaa256` |
| Lead 4 | 120,314 | `397366c1c8bdc28776181ba4033467cefe76d7f7e01c3d8df2b9a73a26f5369a` |
| A1 scheduling smoke test | 5,816 | `30068b3803ee35d1a9e89a057f18df2f17901e9a6f38b5dc3484ba06e54029ce` |
| Private A2 fallback | 1,872 | `c26a7a58a5f77841196c9f9a16433dec732b697612a2225757a654f3787a5be5` |
| Build and run metadata | 4,899 | `df0657e39e080acd1a740befff5a084c552a28ef7192795221122a6a8a8684e2` |
| Private opt-in build | 1,769 | `c9879d25e69d2c9a44cfd06796c3631a4cfdddbeacfd6a4ab24567c881466518` |
| Opt-in functional groups | 3,490 | `7228e44f25691e85aed60a4d36aae08748db094c2d2bf233b1e4c71e9322db10` |
| Opt-in rate decisions | 316 | `823cd74e571657a2a417acf10a6c795716c603584be11c5f31e19691bd561ed6` |
| Opt-in restore | 819 | `10fb89924a87f99fa4ea946265e8e0f051e4c2228ba9b66994b925f2f3ddc7cd` |
| Opt-in staging | 2,294 | `df89d15c5d975679b7aee97d4c905d854613e688a3d11b68f122b44ee0c80432` |
| Opt-in payload | 1,629 | `af01bd643794969fb939cfc7b62ca95cc4bc72788d49d0e94ccddd748d6bf7b8` |
| Revised A2 CPU probe | 2,836 | `26f7a4e3bfbf7fee7fdb74985b9c3e6f78e51b65f68f7d88fdda17a78e866195` |
| Staged resources against source | 26,542 | `526e83d7eb76969a0c3140ed4d328c6f4743391081c30725720b0c562d17104f` |
| Three-rate restore | 474 | `0ecb6be24c169a23d80347d636c1f4681ccd1c34d533ea82324a7f43c7ce7bbe` |
| Four-instance CPU test | 1,409 | `4af2b39cfa188339f150e8655027c5535f3959f62ca314805dd941438c9d5a9d` |
| Six buffer sizes on CPU | 7,445 | `1aced71334156aadf4856015ed767323032ad9e56179be98c1459c620dd19c94` |
| Private A2 rebuild | 997 | `67dfcf2ec411aecb0e65758999d729b5c333faac076f7afe86a7a05cc0eac2d7` |
| Private A2 rerun | 2,836 | `93c6ea6b782f0064107903692ee4416ff51ad2631b55f30c4077c361aa8b28de` |
| Signed bundle rehearsal | 3,893 | `3eca7b4418baa87b7fe6c66a3304d4e7fbff90f24943a77337c674b32ee3e8b5` |
| Avid result inventory | 2,676 | `179a0ea91d0a18b867d47e27429f5d1c9a2d4b12bc04f646f8f8aa932aeb249c` |
| Temporary signing helper | 3,764 | `afec074d01f33ed732772808d42f31e3c37071c1712fa70a53001d97dd617f82` |
| Avid runner | 6,033 | `1e799a67acb3f6102b2f0b2d67987d6e57217d4cd8fbfd190cc0779078a52682` |
| Stock Avid result inventory | 2,676 | `1d7fe0c8adfd9c925e022021637921eb04d6f3e9afed8030fb70f16f97cd01f6` |
| Stock Avid runner | 6,082 | `8127b8da32d2e48138139cb5411719b6d346759f1884cf6130bb37adf3bd7999` |
| Pre-signing package inspection | 1,424 | `d36221e17ba6502551212cdb3cac35679e5ac2f3429b35ad42a36f4c8e2ec131` |
| Private signed installer | 92,821,325 | `4db1b8615cec465f1be38ba692c0c64fad78cf6b8a20c68f78d53eb5b559d971` |
| Private installer receipt | 3,905 | `3a86a2c6d49e45bca3a1b00b3014483e8ac0f25e803135a75046f8c002d5d71e` |
| Private A2 refusal record | 3,586 | `ea491318a1074ce2779f4a570191cc4a98a1e670244fcd77b6819a4d746d2e62` |

### Remaining work

Rebuild from reviewed, merged release source and the official A2 SDK. Require
the full runtime matrix, PACE sign-only AAX validation, strict Apple signatures,
notarization, stapling, Gatekeeper and matching installed binaries in Logic,
REAPER and Pro Tools. Include editor, audio, sign-in, reopen and logout evidence
and a final independent release review before publication.

## 2026-12-27 at 21:17 UTC

**v0.0.4 is unpublished.** The public build is still
[v0.0.3](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/tag/v0.0.3).
The [diagnostics](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/13269d8628fd4909323e90a155a8d1a9a25411eb)
and [earlier status](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/b0bc40211469dd76b81949d40e33fd54ef33285f)
merged with the reviewed heads as their second parents. A2 GPU playback
still needs the provider, matching calibration and live verification.

### Build and package

The [SDK pin revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/568d6be987c6f8ccccd04021b9ef0e442ae5c78b)
built Standalone, AUv2, VST3, CLAP and AAX against the official
[Pulp 1.319.0 archive](https://github.com/Generous-Corp/pulp/releases/tag/v1.319.0)
and Vellum 0.2.13 identified below. The marker scan passed for 117 libraries,
all five executables and all five provider copies. Dependency verification
passed. **Do not ship this build.** Staging refused owner-only distribution
resources. The GPU restore check also failed, with peak sample difference
0.43977490585530177. The other nine functional groups passed.

The [packaging repair](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/105)
uses explicit readable build-tree copies of two receipts and thirteen notices.
[The draft head](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/d7c64133be5a2f1219fa9a29165ff5fdf2a56d6e)
passed focused tests on Python 3.9 and 3.12 and an advisory Astra review. A
negative control reproduced the duplicate Ninja rule for the upstream receipt.
All seven checks passed at that head, including macOS, Windows and Linux.
The draft moved to independent review. The fresh five-format rebuild and
staging check remained open at this checkpoint.

### A1 timing and fallback

These private M5 diagnostics used the same A1 fixture and SDK as above.
Each ran 108 commands, covered 44.1, 48 and 96 kHz, and included one and
four independent instances at 32, 64 and 128 host frames. The counts cover
94 GPU lane recordings per run, including direct and restored renders.
The CPU references include the corresponding model delay. The model runs at
48 kHz with 128-frame quanta. The adapter adds one quantum to the worker lead.

| Mode | Total model delay | Lease | CPU fallbacks | Both missed | Cells exceeding the 80% work limit |
|---|---:|---|---:|---:|---:|
| Inline | 384 samples, 8 ms | floor | 23,877 | 0 | 18/18 |
| Worker, lead 3 | 512 samples, 10.67 ms | share | 7 | 0 | 1/18 |
| Worker, lead 2, device workgroup | 384 samples, 8 ms | share | 133 | 0 | 1/18 |

The worst peak residual in each run was −98.16 dBFS. All three runs failed
qualification. Load and thermal checks failed and the scheduling classes
differed. At 96 kHz and 128 frames the single-instance lead 3 trial entered
callback 1293 (zero-based) 611,708 ns late relative to its scheduled start.
It spent 2,711,417 ns in the callback against a 1,333,333 ns budget. The
receipt cannot attribute that elapsed time to GPU computation. The private
lead 3 checker still expected the old three-stage latency, and its 44.1 kHz
impulse control also failed. Keep the original failures. The scoped workgroup
test reported membership in all 94 lane recordings. This headless test
does not prove a plug-in can safely change groups in a running host.

### Restore under scheduling pressure

Separate 8,193-frame runs at 48 kHz and 128 host frames used the floor lease.
Each direct and restored pair preserved identical state bytes. Each row
below compares 12 pairs, with CPU and GPU misses summed across 24 renders.
The ordinary renderer lacks the independent double-miss counter.

| Batch | Mode | Pairs over −95 dBFS | Both missed |
|---|---|---:|---:|
| First | Ordinary renderer | 12/12 | unavailable |
| First | Worker, lead 2 | 12/12 | 693 |
| First | Worker, lead 3 | 12/12 | 483 |
| First | Inline | 0/12 | 0 |
| Second | Worker, lead 2 | 12/12 | 743 |
| Second | Worker, lead 3 | 12/12 | 437 |
| Second | Worker, lead 2, device workgroup | 12/12 | 723 |

The workgroup joined in all 24 renders in its row. Neither the longer lead
nor the workgroup prevented audio errors in these stress tests.

A third batch repeated the second on a share lease (nice 10, QoS 0x21).
All 36 pairs passed. All 72 renders also stayed within tolerance against
the corresponding delayed CPU reference. The workgroup row used one CPU
fallback. No double misses were recorded. This difference warrants matching
process scheduling and load before comparing strategies. No timing policy
has qualified. Retain all late callbacks, including the partial final buffer.
Track [simultaneous misses](https://github.com/Generous-Corp/pulp/issues/14377)
and [workgroup changes](https://github.com/Generous-Corp/pulp/issues/14379)
with M5s. Keep CPU selected for new rigs.

### Next release gates

M5s owns the [A2 session](https://github.com/Generous-Corp/pulp/pull/14380),
grouped execution and editor coordination. The
[provider lifetime fix](https://github.com/Generous-Corp/pulp/commit/8b1b6c4c70273dfd335e88409f76d759011fdc5d)
landed in Pulp. Its presence on main does not change the released SDK.
M5 owns the consumer, latency checks, clean packaging and live-host receipts.
Require a corrected public SDK, A1 and A2 runtime evidence, verified host
latency and fallback, PACE signing without copy protection, strict Apple
signatures, accepted notarization, stapling and Gatekeeper. Verify the exact
installed bytes in Logic, REAPER and Pro Tools, including reopen, sign-in and
logout, before final independent review and publication.

The private diagnostic source revisions on M5 were
`cba2adf407d7f84aad409903f212f1fdcba0e827` (Inline),
`b9a7579a9a2a4978240f02932918f60f89aea756` (lead 3) and
`62bec4718e34b3ca41ed17c0f98ae74e51d999f9` (device workgroup).
The ordinary renderer came from the SDK pin revision. The instrumented
lead 2 renderer came from the [reviewed diagnostics](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/efc41ebd573d12af36aa6f6ea26a0581ba6a9d9e).

### Private receipts

Paths are relative to the M5 release log directory
`recovered-1227/lead-1705/`. Keep model files and saved rigs private.

| Receipt | Bytes | SHA-256 |
|---|---:|---|
| `sdk-main-2025/built.json` | 1,769 | `93f8bc94847cf53a2e9c986cad5d76f790b4b0199d8dae2c64599197156e4217` |
| `sdk-main-2025/scan.json` | 2,296 | `b183d3dabd013623a73cf251651423658f8da936ed17159047179da72d0fc636` |
| `sdk-main-2025/dependency/resolved.json` | 1,039,757 | `2134c28beb078657b9750842a76682fa5f4c319507174df209098af074e67b09` |
| `sdk-main-2025/checks.log` | 3,491 | `ddad221245fad89c7ef3fdb58d3c45c9650a5389a87a3dbe7c0a6abdd821efbd` |
| `sdk-main-2025/stage-1.log` | 1,342 | `998b233f169a8ed4501f972cecb2d1d015258fb1868741630197e8584c583e09` |
| `sdk-main-2025/restore.log` | 720 | `b78adeacb79fbdd0f762711367145b705e7562a65dc9f12013deeb2ec17c2f8f` |
| `inline-2036/matrix/diagnostic.json` | 1,007,742 | `5fcc92a6e8475aae57f30273b57eee8aa8b12e88c9f1c8b8220734f4e74dcbac` |
| `inline-2036/peak-report.json` | 122,288 | `4e612d5b69903760b937bf49e2ce4aa028b58fad040a0f69141d47c5eb61bc50` |
| `shadow-lead3-2049/matrix/diagnostic.json` | 1,220,375 | `02d87689eecf0b40e927c083d6f0f120405d22878dcfae45a9b78278da3f83e1` |
| `shadow-lead3-2049/peak-report.json` | 120,368 | `63ec82c9df76a281d46e30353df27fce177fbc1425d3c2a18a0a2815caa89d71` |
| `workgroup-2051/matrix/diagnostic.json` | 1,121,870 | `dd0d44943d8d0ab7202271f68d41e50d16ed1cb9f6df3dae4434242f5ea99008` |
| `workgroup-2051/peak-report.json` | 122,215 | `6c3735625851335d17166e923ee6aba10fc900ce1f3fcc3add8d3905b3f7e7b9` |
| `restore-2104/summary-0-12.json` | 226,502 | `c1e52c014eb944d16f5e835cc279e3da8645d115a2a0b92feb364752cb681e42` |
| `restore-2104/summary-12-24.json` | 174,874 | `5739be903e0e2aab595c7c36b72bdbcb6e8e0a4ae6ef46c82ee88d1e9e0791a6` |
| `restore-2104/scheduling-24.json` | 210 | `0046818fa1ce0b21f29488c13238845e8aa5deff8f8f1e903eca7d641ea017df` |
| `restore-2104/summary-24-36.json` | 173,507 | `4d2011b308cd0d3bb75a238c45bf996d6664405291244728db7f3bb33e6e12e9` |

## 2026-12-27 at 20:38 UTC

**v0.0.4 is unpublished. The A1 fallback failed under load at every target rate.**
The [public release](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/tag/v0.0.3)
is still v0.0.3. No A2 realtime path is qualified.

### Merged changes

- [GPU support stays in the build](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/de14461d6ddbbc4aae03afa4e9323fe52c09ca03).
  New rigs use CPU and saved GPU choices persist.
- [AAX signing guidance](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/0fd1eb28ea317e878d524ca8147f185685ffce3d)
  covers PACE signing without Fusion. [Saved sign-in lookup](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/7e2de2a0f782cfbaab0f85d64622484615376a23)
  now runs off the editor thread.
- [The official SDK pin](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/568d6be987c6f8ccccd04021b9ef0e442ae5c78b)
  passed the clean SDK and source preflight on M5.
- [Portable CPU checks](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/bf54fc1d7800f6023961930008ab898f5a780096)
  passed macOS, Linux and Windows CI at the reviewed head. Generated Linear,
  LSTM and ConvNet models respond to weight changes at 44.1, 48 and 96 kHz.
  At 48 kHz the test compares four scaled lanes with isolated renders, restores
  state and checks CPU fallback for a GPU request. These checks cover synthetic
  models. Catalog availability and GPU support require separate evidence.

### Official archives and functional checks

The [Pulp 1.319.0 macOS arm64 release](https://github.com/Generous-Corp/pulp/releases/tag/v1.319.0)
at [the tagged source](https://github.com/Generous-Corp/pulp/commit/e3d16c0cebd363d1f00bffdcb79ac0c023924c36)
measured 197,230,139 bytes with SHA-256
`345f6f49787806f93ee887b339220e9322266afdf10b85db0eda626fcca10fac`.
The matching [Vellum 0.2.13 source](https://github.com/Generous-Corp/vellum/commit/b3a316e926cab262e3c41890e8393b795f0bad4d)
has an SDK archive of 75,520,545 bytes with SHA-256
`9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`.

The first official-archive diagnostic used
[the CPU-default revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/de14461d6ddbbc4aae03afa4e9323fe52c09ca03).
All 117 SDK libraries, five executables and five bundled providers passed
the forbidden-marker check. Ten functional groups passed, including 205
eligibility cases, 44 A2 import cases, Lite and Full CPU restores at all
three rates with both GPU preferences, four-instance lifecycle and AUv2,
VST3 and CLAP restores. These bytes predate the background lookup change.

### Why the rate matrix failed

Both governed runs used A1 fixture SHA-256
`ceb53469a19ce278e2235da982ae676cb8d5451a8de22a7ecc7a2617d07224d1`
and retained 582 file hashes each. The first ran 108 commands with 91
reported errors. At 96 kHz, 12 of 36 GPU response sums missed tolerance.
A four-instance 32-frame trial exceeded the −95 dBFS residual limit on
every lane at frame 125,215. This run lacked worker counters.

A second run with [instrumented rendering](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/aff422f6d1bb48b69d8d951f9a58e5ba37ad6e4a)
ran 108 commands. All 582 files matched on replay. The 94 GPU lane recordings
include the direct seed and restored renders. Counters are snapshots after the
final callback, before teardown. No input drops or resyncs were observed.

| Host kHz | GPU fallbacks | CPU delivered | Both missed | Recordings over limit / total |
|---|---:|---:|---:|---:|
| 44.1 | 302 | 274 | 28 | 11 / 31 |
| 48 | 169 | 164 | 5 | 5 / 32 |
| 96 | 170 | 164 | 6 | 3 / 31 |

All 19 recordings with a double miss exceeded the limit. All 75 others
stayed within it. The largest difference was −19.15 dBFS at frame 97,055
in the third 96 kHz, 32-frame, single-instance trial. The counters identify
affected recordings, not the exact missed frames. The Mac failed load and
thermal checks. These measurements cannot establish speed.

[The diagnostic repair](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/103)
keeps independent delivery and timing errors visible alongside bad worker
counters. All 59 local rate tests and Astra review passed at the
[revised head](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/efc41ebd573d12af36aa6f6ea26a0581ba6a9d9e).
The published thresholds and product fallback policy are unchanged.

### Remaining release work

M5 is testing forced CPU fallback and peak Inline callback times for one
and four instances at 32, 64 and 128 frames. M5s owns the [A2 provider
sequence](https://github.com/Generous-Corp/pulp/pull/14372), grouped
execution and editor coordination. The private A1 arithmetic repair must
land in an official SDK before a new qualification run. Reject held and
unverified inputs. Rebuild all formats on merged source, repeat runtime
and marker checks, verify PACE and Apple signatures, notarize, staple and
verify Gatekeeper. Check the installed bytes in Logic, REAPER and Pro Tools
before final Astra review and publication.

Private evidence under the M5 release log directory
`recovered-1227/lead-1705/`

| Receipt | Bytes | SHA-256 |
|---|---:|---|
| `official-1951/built.json` | 1,305 | `03ae88a4f164fc389afb14a6145671926626a9f6d47b0208b9c797bfdac4c27b` |
| `official-1951/scan.json` | 2,296 | `0349d17aa58ac3c1a53bb9b366c2123684e8bce8af2fda739abba48f4b68ea88` |
| `official-1951/checks.log` | 3,486 | `ea843f3e4b5dbfd67728046e0a9a08c095ce2ad7ebcbe790b67fc441675896fb` |
| `official-1951/matrix/diagnostic.json` | 1,053,193 | `3b120a9b67f05d13f15c56407a6a75c32f4be7b1baa2dd353f2dbf2e94502606` |
| `official-1951/replay.json` | 268,964 | `7233983ccb6eccd24ad5630fa7c7a6ec7a1cc7dc6c2dd88e6cf4e3d1d252ae91` |
| `shadow-report-2018/matrix-1/diagnostic.json` | 1,020,543 | `b4bea505019bb65011c69e6cfa7245821883d7989937b10017c85f1f41e37764` |
| `shadow-report-2018/correlation-1.json` | 46,329 | `a75ee98607290b3574ffad2950f929246a2507e479b25a7f7dbad0b277cf779a` |
| `shadow-report-2018/rates-tests-2.log` | 7,727 | `5b30c99549b9c1c8937dd4e1463fc87200a1fe6bb0990c163af22c91e20844fb` |
| `shadow-report-2018/astra-2.md` | 1,128 | `1c0a6bb2224f9c0f4e942441972166d26ed2c80ef4bf95374dbb5a9596d79d0e` |
| `continuation-1948/pr102-ci-after.json` | 23,451 | `8e35ec4c92fcd42bd14bff63144934a7ba37c983fe9ce4b0766a998b2c7734af` |
| `ledger-2023/merge102.txt` | 662 | `f0a7f0ac780a454192c55f135d1e050fa22427d94aa96a8ba23bc4094cbb26b1` |
| `sdk-main-2025/568d6be987c6f8ccccd04021b9ef0e442ae5c78b-clean-preflight.log` | 546 | `216c59046fa3ee41336819867cf03a8c9c0eb966743828df404873f575350800` |
| `shadow-report-2018/bench-2022.json` | 543 | `41f8bbd8a4564ee98c9d5873c74c93a45622f5e76f90cccf668c1c54c94e66e0` |

## 2026-12-27 at 19:45 UTC

**Retail Pro Tools opened a PACE-signed diagnostic. v0.0.4 is unpublished.**
This was a reversible AAX-only test on M5 using held Pulp 1.318.0 and
Vellum 0.2.13. The [plug-in source](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/b42b8e394d8ad64b28524d52c18221466fcb1b72)
includes the login fix. The private M5s signing helper with SHA-256
`85b9703956b4a2408b6ce1b84e72262d1e9d6a7ddb73be5cc56f538148149747`
produced a verified AAX signature without copy protection. Developer ID
verification passed for the plug-in, provider and nested signature. All
five Avid tests passed. The old Apple-only rehearsal had failed with
`EdenDsigDataMissing` and `-7054`.

On a new stereo audio track at 48 kHz in Pro Tools Ultimate 2026.4.1
(build 26.4.1.179), the host instantiated TONE3000 Native Preview in
slot A. The empty editor showed CPU audio, GPU preferred and the A1
WaveNet requirement. The host log recorded the insert and DLL load.
PID 58101 mapped the signed executable and provider. Device, inode,
file size, path and SHA-256 matched. This test provides no final
installer, latency, realtime A2 or publication evidence.

The [Avid result check](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/96)
rejects a captured `E_ABORTED` despite an exit code of zero and a
PASSED banner. The [reviewed revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/3d646534107cc9c17c79f44a41ad428684355d7f)
passed Astra review, 248 local tests and seven CI checks.

### SDK and rate diagnostics

A governed arm64 build of [merged TONE3000](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/267e8c3554840b3c2f05a78125a68194128695d9)
used the [Pulp 1.319.0 CI artifact](https://github.com/Generous-Corp/pulp/actions/runs/52151613031/artifacts/17994551148)
from [the tagged source](https://github.com/Generous-Corp/pulp/commit/e3d16c0cebd363d1f00bffdcb79ac0c023924c36)
and Vellum 0.2.13. The temporary archive measured 197,230,139 bytes,
SHA-256 `345f6f49787806f93ee887b339220e9322266afdf10b85db0eda626fcca10fac`.
The TONE3000 forbidden byte check passed for all 117 SDK libraries,
five product executables and their five provider copies. Each format
reported the expected clean product and SDK sources. CI artifacts
are ineligible for publication.

Eligibility passed 205/205 cases, the A2 parser passed 44/44, and the
processor restored A2 Lite and Full on CPU at 44.1, 48 and 96 kHz with
both preferences. The four-instance unload and continuation test passed.
AUv2, VST3 and CLAP state restores produced identical samples.
The M5 environment check failed load and thermal limits. These functional
results do not establish realtime performance.

**Correction to the 17:33 UTC entry.** The 1.308.0 ordinary CPU restore
driver omitted the block size and ran at 128 frames for all six labels.
The separate timing driver did specify the block sizes. Disregard the
six-size claim for the original ordinary controls.

### Retail host, settings and sign-in

[The Avid result change merged](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/c659651a472477c94ea6492ac875f417d7a2aa0c)
with the reviewed files and reconstructed tree intact. The user confirmed
Pro Tools authentication on the private signed diagnostic. The editor
displayed a Fender Twin Reverb A2 model in CPU mode. The loaded AAX
executable measured 6,083,504 bytes with SHA-256
`6b14c35895bbbcd9ba23818ce644f8d9eecdae6a63b30c60feb4b4e4e25081b3`.
The loaded provider measured 40,068,080 bytes with SHA-256
`722cdc69757bd9a53c95ab2fd10fa884bb39b89d1680355a79d64d320aa8da1d`.
The diagnostic remains ineligible for distribution.

In all 91 main-thread samples during the catalog stall, opening the
catalog waited for a saved sign-in lookup. The control after OS approval
was back in the app event loop. An isolated offline test with a delayed
reader reproduced the synchronous wait. The new background reader
passed the same test, including Back, repeated Login, cancellation,
editor teardown and separate catalog traffic. OS authorization and
the existing save and erase behavior remain in effect. This test did
not read the user's account.

New instances now start on CPU. The [CPU preference change](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/97)
preserves explicit saved choices. [The tested revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/893ebca14c7f35c7e3c5dc8aea275ea44c6bc670)
passed ten local checks and Astra review. All five formats linked GPU
audio on the interim SDK with catalog login disabled. At 48 kHz the A1
test delivered 62 GPU blocks with no fallback, switched to CPU, removed
384 samples of delay and matched 16,384 CPU samples. The three updated
preference tests caught the previous default.

### Timing and numerical failures

The private A1 run attempted all 18 combinations of 44.1, 48 and 96 kHz,
32, 64 and 128 frames and one or four independent instances. It reported
82 errors. It does not qualify any release matrix. At 44.1 kHz, 26 of
35 final eight-frame callbacks were late before rendering started.
At 96 kHz, both direct controls reported no missed deadline or fallback.
Both paths had 844 effective frames of latency. The full waveform passed
the peak residual limit, but 12 of 36 GPU signed sums failed. The first
failure was frames 10,987 through 12,906. The sum was 13.183385833887826
against 13.183503 ± 0.000020. Keep the existing limit. Investigate the
render stages separately from the pacing failures.

On the same private CI build, a separate A2 CPU replay passed 648 renders
of Lite and Full at the three rates and 32, 64, 128, 256, 512 and 1024
frames. All 432 lanes in serial groups matched their isolated controls,
and 72 fresh restores matched. The held and interim SDK runs matched on
1,130 payloads. The first interim replay hit a process timeout. The retry
increased the wall timeout without changing the audio checks. It recorded
37,346 late calls and 871 duration overruns in 39,780 paced callbacks.
These comparisons do not prove concurrent execution or realtime delivery.

M5 owns the sign-in repair, CPU preference, matrix diagnosis, clean build,
installed-host verification and publication. M5s owns the official SDK,
shared A2 work and Vellum. Release still requires the official archive,
a reviewed SDK pin, passing runtime gates and the signed, notarized,
stapled and Gatekeeper-accepted package. Logic, REAPER and Pro Tools
must verify the final installed bytes before release review and publication.

### Changes after the first replay

The [CPU preference merge](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/de14461d6ddbbc4aae03afa4e9323fe52c09ca03)
has the reviewed head as its second parent and the same Git tree.
All seven checks passed. The Windows fixture request returned HTTP 503
on the first attempt and passed on the same source after retry.

The [AAX checklist](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/98)
and [asynchronous catalog restore](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/99)
are separate changes. The [reviewed sign-in revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/d9f3441ddb9b89208f741cfb2a025109b5826803)
built all five formats on the interim SDK. It passed 50 offline runs
and Astra review after two repairs. A worker startup failure still allows
manual login. A queued callback cannot open a prompt if submission fails
before returning its handle. Lookups within a module serialize, and
module unload can wait for a pending OS prompt.

A separate, deliberately slow diagnostic compared 96,000 identical
model input samples. The first aligned CPU and GPU outputs already
differed on silence. Substituting the recorded GPU model outputs into
the CPU signal chain reproduced the failing GPU WAV byte for byte.
This run recorded 748 GPU deliveries without fallback and missed all
1,500 scheduled deadlines. It isolates the waveform difference to the
model output boundary. It does not identify the arithmetic operation
responsible or measure realtime performance.

Private evidence under the M5 release log directory
`recovered-1227/lead-1705/`

| Receipt | Bytes | SHA-256 |
|---|---:|---|
| `diagnostic-five/pulp-sign-only/receipt.json` | 1,455 | `409e4d5ac5b96291f7e67ba5965c7c58aec1609c36452676f1c96b49355ca0bb` |
| `diagnostic-five/pulp-sign-only/avid-signed/result.json` | 2,417 | `6469ded300e2ef13254b8b257ac467cc9088038fbe6e27afbf0e58b391c97ef5` |
| `diagnostic-five/host-aax/activate.json` | 974 | `804b730b84241f153f34dfc4216aee3976b1ebd9e80e85a6e170cf98efbb6f04` |
| `diagnostic-five/host-aax/insert.json` | 4,588 | `9035ae1c1998f07e6b3c7c4d91b848035ad215ec4704f8c6a8cba3219e5f9fe3` |
| `diagnostic-five/repaired-astra.md` | 1,139 | `e54a17aed694cd202ca682e8ac071b8411018d08856aeec1f4c6b0aecded0365` |
| `avid-result/3d646534107cc9c17c79f44a41ad428684355d7f-astra.md` | 1,157 | `6f48a629550b6afd9473d8f26128d14cf322b4abc75b2263adbc01e49557bc6f` |
| `avid-result/3d646534107cc9c17c79f44a41ad428684355d7f-full-1850.log` | 28,036 | `bbf26cd513035ba28bda0118587fc9c4779fb008238def44137f4aa571622259` |
| `avid-result/ci-1902.json` | 23,402 | `370b69230779b74f4e7348fd6dc43b0c8b3b7e470f962c04032a780db0d69df4` |
| `ci1319-1902/built.json` | 1,279 | `adafe0b2a6f90cdc707937ddee4056a4bd39e0a4c2b463023697f42bce402a35` |
| `ci1319-1902/scan.json` | 2,274 | `2c347a79f74da945fc1c2867779b0e4ee3607b8f88a49ea78f80866192ebe356` |
| `ci1319-1902/test-inputs.sha256` | 1,349 | `39a09b0c2ebef9f1a285ab45ea7be6e2fd0fc95b0d8a7c7ba3b7cee62192c24a` |
| `ci1319-1902/checks.log` | 3,476 | `b5de54c5e97d385b11ad50761a1c86f5396792e4081519949643436d096e9f33` |
| `ci1319-1902/bench-host.json` | 542 | `00ac3d4e00398c9ffe16674db2044e579452d7f1dea3e6c3c14eed6bff2e448b` |
| `diagnostic-five/host-aax/model.json` | 4,587 | `d7e48189192c14d5e443b21ad1a8aa9f7079f1ebd036e61c32d0f557c75627fc` |
| `diagnostic-five/host-aax/pt-1907.sample.txt` | 411,374 | `804448f9d6f4d34aed6a5d94ea86dc60e7068de9f7b18a3fa15cbaab21bd814f` |
| `diagnostic-five/host-aax/pt-1908-control.sample.txt` | 449,343 | `e2f2bb89b031b7f7c276996e7fab07550315a3e41a84f1829c27a6637f17e629` |
| `catalog-restore-1912/red.log` | 44 | `d484681aaeff54bff1242ba58b35140504e07047fe9014328a4a4b442adb5b85` |
| `catalog-restore-1912/green.log` | 139 | `6647fc8979df2550d0cfe8ccc08dc8de3df948dc575405410af0f4e5d34bb824` |
| `default-cpu-1913/astra.md` | 1,498 | `e5f30281af9eeeea71f08148b45c92209d1e8bc92a844e919edf5d64ead747a4` |
| `default-cpu-1913/built.json` | 1,396 | `883510efcab4bb4909f66ae700275d2842476760c86d155abb8cfd19e0e9d0c7` |
| `default-cpu-1913/scan.json` | 2,274 | `0b941f088cfdb31e208584dafd41d0cc4ca992f8afe694d654a3b0d59c6742cb` |
| `default-cpu-1913/checks.log` | 3,665 | `275ddb37d4372575fc77ae56fc91ea494e83a6c07ed8e940d7977192fb4bd6d6` |
| `ci1319-1902/matrix/diagnostic.json` | 1,072,857 | `9b4ca5624c3e85928e73fa11a8cebee99ed091a5989d1a259f2c8fa30ef58c65` |
| `ledger-pt-1902/replay-v2.json` | 265,498 | `495d6da676d489c0c7e261098a02640f672bf49a7b1aa222cd2e49f929276fad` |
| `ledger-pt-1902/callback-decomposition.json` | 57,512 | `c774276a8c6471e8016da06f087cd0e785d8ce8d270caec06b62d32c54321977` |
| `ledger-pt-1902/review.md` | 1,228 | `3613089a92a056e8df4695ddd3d3d306a21ba3b116f28f09e55b6b1e792d9744` |
| `ledger-pt-1902/a2-ci-proof-index.json` | 16,883 | `5a940ec03b16910bab460aa1f75ca782b71032e2c792721f6076c667a53d0bb7` |
| `default-cpu-1913/merge.txt` | 164 | `b77266ac40a3041a49874e04bb81c3f6368c231922815ad900e8af0175652f24` |
| `default-cpu-1913/checks-latest.json` | 23,402 | `a00acf89695874e6b5b725d241d9056fa8cd57deedec3a85b19af8f090d8e879` |
| `catalog-restore-1912/retained-red.log` | 61 | `2b0c8cb2cd481095ee86679e7a7dd8665856825e0bbf0236e5549a5e1a691f63` |
| `catalog-restore-1912/third.md` | 1,043 | `8acdf6986138c8fb2c06f5b9c547d58f1879fbe88272c36849ca9886e0af0b5f` |
| `catalog-restore-1912/repeat.json` | 161 | `7826c0f32f79c167068af7d0613c44dab519c65d4381dcfabf2c70a62e515d93` |
| `ledger-pt-1902/spaced-analysis.json` | 18,306 | `aee7bd273c2eebd1ac2698a48859c0c4ac09f441205b6240a6d1fb045649616b` |

## 2026-12-27 at 18:35 UTC

**The login repair merged. v0.0.4 is unpublished.** The installed r3
rehearsal has a test catalog client and lacks a retail AAX signature.
Do not distribute it. The [new-build defaults](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/7c3a857caacd5f408dd780650d1207c9e03fb978)
prefer GPU on new rigs and retain legacy choices on restore. A2 uses
CPU. The [SDK hold](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/904f3d20ef33fe2c76e2ea2d2fe61a0da4568987)
includes 1.318.0. The [1.319.0 tag](https://github.com/Generous-Corp/pulp/commit/e3d16c0cebd363d1f00bffdcb79ac0c023924c36)
points at the merged version bump. Its Vellum 0.2.13 archive matched the
locked SHA-256. Admission still requires the published archive, matching source
and Vellum pins, shipping checks, marker scan and runtime evidence.

### Catalog sign-in

[The retry repair](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/92)
[merged](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/b42b8e394d8ad64b28524d52c18221466fcb1b72)
with the same stable patch ID as the [reviewed head](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/06dc0a696fd07b36f10f8594eedbf652b60c46a9).
All seven CI checks passed. The offline callback test improved from
11/18 to 18/18. Back now preserves a pending account restore. Repeated
clicks cannot replace an active request or a displayed code.

The documented build setting matched the signed v0.0.3 Standalone. It differed from the installed r3 fixture. A private
Standalone build of the reviewed login head used the earlier public
identifier. The signed executable was 7,001,488 bytes with SHA-256
`21dc6fe14c8b07730dfc2a3ca9c76b5725c3717b73d556b1bb805bdd367ef712`.
On M5, the release lead saw the catalog restore the saved account. The
editor loaded a Fender Twin Reverb A2 capture and a Mesa Oversized 4x12 V30 cabinet IR. The footer
reported CPU for A2. After quitting and launching again, the editor showed
both blocks and the catalog showed Sign Out. Both process observations
matched the signed executable and provider by path, device, inode, size and
SHA-256. This was **diagnostic only** on held 1.318.0 and Vellum 0.2.13.
The SDK provider and the copy before signing matched byte for byte. All
file-backed Mach-O section digests matched after signing. The signed app
contained the same public client literal as the signed v0.0.3 Standalone.
A separate native test of the merged login code on the same held SDK
received a fresh code and a valid HTTPS verification URL in a 450 ms run.
The test suppressed duplicate requests, dismissed the code and ignored a
stale retry. It stopped before exchanging the code. Fresh enrollment,
explicit logout and checks on final installed bytes remain open.

### Retail AAX

The Pro Tools scan recorded `EdenDsigDataMissing` and error `-7054`.
The affected executable was 6,062,592 bytes with SHA-256
`3d642e8b790e462c7d0d9e99d49fecf664247d694de14132891fea2a01776b7a`.
Apple signature verification passed. The
[AAX receipt change](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/93)
passed Astra review and seven CI checks on
[the submitted revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/d5a5759a640a7ad20bacaf1331a6215cd2210a27).
The [merge](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/b1b09f333fe43dd02f63bbea629ad2685e8eaf36)
matched the reconstructed merge tree and the reviewed stable patch ID.
The macOS suite ended with OK after 239 tests in 148.869 seconds.
The integrity mismatch line is the expected rejection of a stale GPU receipt.
This change requires a verified AAX digital signature and binds the signed bundle
tree to the installer receipt. Fusion copy protection remains off.
The new signature and a successful retail insert are still outstanding.

### Private five-format diagnostic

The [login merge](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/b42b8e394d8ad64b28524d52c18221466fcb1b72)
built for arm64 in all five formats on held 1.318.0. Each executable contained
the previous public client. The [staging guard](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/94)
is under review. Eligibility passed 205/205 cases. The A2 parser passed 44/44
checks with the [paired fixture](https://github.com/tone-3000/tone3000-plugin/blob/39e00606870ef0532c8020a029fde9e1d922106f/test/files/a2-amp-test.nam)
after the first invocation omitted its required stdin input. The fixture SHA-256 is
`0c09c293df07f6e0871b4215f6bfc788f57509bf08b0b5a5ed2bbac04fc70967`.
The processor tests matched A2 Lite and Full CPU restores at 44.1, 48 and
96 kHz with the GPU preference both on and off. In the four-instance
lifecycle test, unloading the model in instance two let the other three
continue. The hosted CLAP, VST3 and AU state checks reproduced identical
output samples. These tests establish neither deadline performance nor live DAW
verification. No output of this build is eligible for publication.

M5 owns rebuilding all five formats from merged source with the working
catalog configuration, measuring the one/four-instance matrix at all three
rates, signing and testing the exact installer in Logic, REAPER and Pro Tools.
M5s owns Pulp, Vellum and SDK release coordination. Keep A2 GPU claims
out of this release. The blocking-readback diagnostic cannot qualify it.

Private evidence below is relative to the M5 release log directory
`recovered-1227/lead-1705/`. The process receipts establish loaded image
identity. UI results above are direct observations. The combined record
summarizes the CI runs, Git history, callback results and host log extract.

| Receipt | Bytes | SHA-256 |
|---|---:|---|
| `login/merge-verified.txt` | 656 | `28a53f986b65920c7d5404726b54a6c34d77a30d5cfd8defdd4931fc6df40d6e` |
| `login/standalone/control.json` | 506 | `1ad991bad968ef5660f802541bea400a6e8dfd78fd235d69d4f5058bfb912e5b` |
| `login/standalone/private-app.json` | 471 | `0f78b7e5de229bac03e617a5ea12445e5082176407557519806d1ece8aaa876f` |
| `login/standalone/process-77915.json` | 1,028 | `32eff15d7968f2724c509b072e37fa3486c36b204d11be4c1cee45c7ccfd60c0` |
| `login/standalone/process-4006.json` | 1,027 | `f7d236522d8271910534bac445e790455e0ce08f058f96802455fc26f4435bf2` |
| `incident-1753/control-check.txt` | 399 | `2b597a0f662878edb8da9d4b5307d90d1e9fc45925f5cb3f32a17c62f2652163` |
| `retail-aax/d5a5759a640a7ad20bacaf1331a6215cd2210a27-macos-1.318.0.log` | 26,233 | `e39fb9ad1fda189e1c0417dc0fa03a3d1769860bd3951aa2868eb1edb0f3cb67` |
| `retail-aax/d5a5759a640a7ad20bacaf1331a6215cd2210a27-forward.md` | 1,295 | `4c61e400a02b01e84f8a00eee59853660ad7bcc76287a10cf135212e1e25a1dd` |
| `ledger-1810/combined-evidence.json` | 4,375 | `bb701ddb423f4f9baa336dcaee1a41861b6fc877d136ee1e290dcf8221955e96` |
| `login/issue-code/receipt.json` | 860 | `577517ddce46814d05ab71f687ecc3a0438061b810b8e396211f8d35db8f5ec7` |
| `ledger-1810/diagnostic-binding.json` | 2,497 | `0be7665d998d80a027a1e10be82d92d3c8fa27435e538178f78137fc377bef92` |
| `diagnostic-five/built.json` | 1,276 | `d4ebbd2b4826e74bc721462815250cb5c4cb5e98c53c63ae8089eacfb2b3f9c6` |
| `diagnostic-five/eligibility.log` | 38 | `33955cbabfc90ec667ec773d5d2a7bdc3178075a708dbb39c4b44e18a2a6e809` |
| `diagnostic-five/eligibility-a2-fixture.log` | 104 | `ccf7fa5be498fd6aafb32fcdcfbdccae0c6bdd442f580694ff711618e7f450bb` |
| `diagnostic-five/eligibility-real.log` | 474 | `0ecb6be24c169a23d80347d636c1f4681ccd1c34d533ea82324a7f43c7ce7bbe` |
| `diagnostic-five/lifecycle.log` | 283 | `c64e1cdd14867de1ec6cc0610476e6c28ddfab03eb571c8b618b791b07d2178b` |
| `diagnostic-five/rig.log` | 1,587 | `11eeee4f25ab8d8bbe9985fe04453859315ad5e0e1a01d053d2dc38b223ff0af` |
| `diagnostic-five/vst3.log` | 133 | `a4b97b75b71fbc0ff84312a5c5a7a9ec2dfa4c3027f80e651b381813261a9f7c` |

## 2026-12-27 at 17:33 UTC

**v0.0.4 remains unpublished.** The [previous ledger](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/85)
[merged](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/fa9bd7b8e3dc19249a2f07a80899409e295beb12)
with its [reviewed file](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/29431796e531820ace484325cfe64f52c7ac7b9d)
unchanged. The release coordinator relayed a CPU A2 scope for v0.0.4.
GPU A2 remains separate. Keep the [SDK holds](../tools/release/README.md)
in place pending an eligible official archive. The [A1 shader](https://github.com/Generous-Corp/pulp/blob/8901153de77a1ccf6147fc9acc21c53150859517/core/render/src/wavenet_layer_wgsl.hpp)
in 1.316.0 matches [1.317.0](https://github.com/Generous-Corp/pulp/blob/8b1b9422ff330b27eef47efd45978b03c2195ce4/core/render/src/wavenet_layer_wgsl.hpp)
byte for byte. SHA-256 is `7383170e9c34135107e641a547ecfc981f1c86aa057a4b6f6a0438ff76665b64`.
The [precision repair](https://github.com/Generous-Corp/pulp/pull/14362)
measured a raw 48 kHz peak residual of −92.43 dBFS on 1.317.0 and −101.11 dBFS
with a local shader overlay over 8,088 samples. The
[precision fix](https://github.com/Generous-Corp/pulp/commit/c33a810cfbfca1bbfcdee0ffd2680c5bbbd06ac7),
[program release quarantine](https://github.com/Generous-Corp/pulp/commit/61fb90ee92020e699fc6c4f24136b39e788553ae)
and [private Dawn A2 path](https://github.com/Generous-Corp/pulp/commit/1388386d4fabfccb100d4903001892f3262ed91f)
merged. The [version workflow](https://github.com/Generous-Corp/pulp/actions/runs/52144546208)
succeeded. The official SDK version and archive checksum remain unconfirmed.

The [direct A1 run](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/14de993f2715f8b194100c93fa3ef5c3e3fb6f20)
with the official 1.316.0 arm64 SDK failed at 96 kHz. Peak residual was
0.0013545552155846963 at frame 21,023 with 10,824 samples outside
tolerance. GPU mode recorded 745 GPU blocks, three fallbacks and eight
scheduled misses. The CPU run also finished late. The host failed the
load and thermal checks. This result cannot isolate shader accuracy
or establish realtime performance.

### A2 restore and provider diagnostics

The [CPU restore change](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/86)
received [standing approval](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/86#issuecomment-8125761211)
on [this head](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/8822e87d2ac0c820c0f95cbf8dda362d9381cda8)
and [merged](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/9b0ebcbcf0205e7215529939b1a2e4af183b0a31).
The seven changed files matched the approved revision.
Pulp 1.308.0 headless tests passed all 36 cells for the
[pinned A2 fixture](https://github.com/tone-3000/tone3000-plugin/blob/39e00606870ef0532c8020a029fde9e1d922106f/test/files/a2-amp-test.nam).
Lite and Full ran at 44.1, 48 and 96 kHz with 32 through 1,024 frames
in powers of two. Four serially driven instances with distinct inputs
matched 144 single-instance controls. Of 6,048 full callbacks in a
separate diagnostic run, 98 finished late and eight exceeded the duration
budget. All 36 partial callbacks finished late, including 12 over budget.
Those tests establish waveform behavior only.

A separate unpaced CPU test on held Pulp 1.317.0 exercised editorless
VST3 and CLAP across both A2 tiers, the same rates and six buffer sizes.
All 72 cells matched the single-instance controls across 288 lanes,
including four simultaneous threads and replacement of one slot.
The checker rejected 2,016 negative controls. These diagnostic bundles
used manual runtime staging. They cannot ship or prove live DAW behavior.

On M5 Max, a private Pulp integration build passed 4,860 assertions in 42
cases. Its short synthetic GPU run covered one and four streams at all
three rates with 32, 64 and 128 frames. Lite passed 18 cells. Full passed 17
and recorded nine missed quanta at 96 kHz, 128 frames and four streams.
Neither run produced an accepted calibration record. A public API consumer
correctly reported `no_record`. No realtime A2 claim follows from this
build or the older blocking readback probe.

### Mixed rigs

The [mixed-rig status change](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/87)
opened in draft at [the reviewed revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/7321ddeb7dc365c2f5e226df178d81eda9ae05dc).
Astra passed the complete change after repairs for model-specific availability,
fallback, priming and the active software adapter refusal. An A1 stage with
both GPU and fallback deliveries now reports selection only. Cumulative
totals cannot establish the most recent delivery. The Pulp 1.308.0
diagnostic passed 173 eligibility cases, 57 rate tests, 29 hosted parser
tests, CPU continuity, opt-out, restore and the four-instance lifecycle.
The widest summary in 740 Vellum measurements was 452.197 px, within
the 460 px minimum footer width. All seven CI checks passed on this
revision. Shipyard reported approval and assigned admission to the steward.

### Release work

M5 owns the GPU preference for new instances, legacy state compatibility,
the registered catalog build and the final runtime and host checks.
M5s owns the Pulp provider, SDK source stamp and official SDK release.
The r3 receipt reports a catalog fixture and holds all five formats.
The [r3 installer source](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/626220dd9cab0906cefc018c0b8a5246c021c8bf)
predates
[the editor startup fix](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/79).
Rebuild five formats together on M5. Verify the dependency trace, clean
payload, signatures, notarization, staple, Gatekeeper and loaded bytes
in Logic, REAPER and Pro Tools before release. Fusion is off.

Private receipts from the December 27 recovery

| Receipt | Bytes | SHA-256 |
|---|---:|---|
| `lead-1705/ledger/version-workflow-1733.json` | 344 | `4387ec1057429c9828313aeb1417d11fd121499b7689f21dbe393eacb19d6a78` |
| `lead-1705/87-ready-wait.json` | 1,605 | `5668ce972e7b384b12e97025034038517b110e502db741b238375e600709059d` |
| `lead-1705/87-ci-1727.json` | 23,422 | `d58f7800c2e54106fc6954158f1ca53b1cb0632ecb60569b4bf9f7e7c7b478a6` |
| `lead-1705/a1-pr.json` | 19,931 | `edcb965fa4270dc13f73c00a7505d1222aea22d366fd032ae7180e5db8e484e3` |
| `sdk-release-verify-1626/consumer-1636/format-1711/round3/format-a2-proof.json` | 13,043 | `209d530976b1126de10eee40554660b28b8c1cbbabc67033208951602fbf1dad` |
| `sdk-release-verify-1626/consumer-1636/format-1711/round3/payload.sha256` | 145,188 | `fbf7c698541e69eb08ab3ed4cde5b0b28c0006d15bc58751faa8400795a0e34a` |
| `sdk-release-verify-1626/consumer-1636/8822e87d2ac0c820c0f95cbf8dda362d9381cda8/cpu-matrix-proof.json` | 4,692 | `b644693990f7cb5890d8f48f765427ec13e981b840aff9574c161aabf79b08f3` |
| `sdk-release-verify-1626/consumer-1636/8822e87d2ac0c820c0f95cbf8dda362d9381cda8/strict-wav-validation.json` | 283 | `5c0885c5ed5f65b5065a7355f9014e9843f7a98137559cfe40e609adb4e06d86` |
| `m5s-a2-bundle-build/a2-tests.log` | 87 | `909a6bdfa062b2b1ca01af0a8273ffed35dcf4baceb30d7c47362e1d19e434ea` |
| `m5s-a2-bundle-build/smoke-report-20261227T1706Z.json` | 9,179 | `53b2c1fbb80167cae24a509d1597af4f657e67a96254371fb817c4c885fd9f77` |
| `m5s-a2-bundle-build/full-smoke-20261227T171200Z.json` | 9,212 | `daa1ab3aeb709492e7be65bc3da78abc703eb9c5bd2d81ee9cc3fb997fcfaa1d` |
| `m5s-a2-bundle-build/public-no-calibration-consumer/run.log` | 56 | `df274e9b3d1495c0163bf5eaac423bab3efedbd9173c66c8dceec0e94e44d5ce` |
| `lead-1647/mixed/7321ddeb7dc365c2f5e226df178d81eda9ae05dc-proof.log` | 7,041 | `681d5f0c65ec57e70333a6fcbdcf76cadcd6c6e2006df6340cc378251696dc72` |
| `lead-1647/mixed/7321ddeb7dc365c2f5e226df178d81eda9ae05dc-footer.log` | 554 | `f8b80059224dab45f0665379bad35c7fd83175e692f859411a214fbb473667a6` |
| `lead-1647/mixed/7321ddeb7dc365c2f5e226df178d81eda9ae05dc-astra.md` | 1,379 | `213345d1899cc1f2239a4bb3787406a555ff457d6c01d82bcd424ba601a7e99c` |
| `lead-1705/ledger/a1-shaders.json` | 603 | `131166ca8b5861137ec527c6c0589acc85414b6a644c5ed4c682e99968f35e84` |
| `a1-v316-direct-1721-receipt.md` | 2,316 | `1d5a62d199e91cd94fc16147c5d42322e924fce4c09f65e1762e26a3e960602d` |
| `a1-v316-direct-1721/diagnostic.json` | 174,127 | `6aa66187048dbaf586194ca3fa601bd6f58560fefab31d705e06869b224616d2` |
| `a1-v316-host-gate-1722.json` | 544 | `5d04aa042f79d6a070917d08d5f1da57fbe8fc90d3cf012437010b49a7c3d4f3` |
| `ledger-provenance-1411/r3-validator.json` | 536 | `fda08884d58b78ffc8aeadd0d39b107f8b9c18f17e9b47e68e85419607bf6b9d` |
| `ledger-provenance-1411/r3-fixture.log` | 1,460 | `619b0ecffbf40f42e563baafcdaba5a2504d264801c708f612c418ea0a527337` |

## 2026-12-27 at 16:31 UTC

**The release loop is active on the merged TONE baseline, but v0.0.4 is not
qualified.** TONE PR83 merged at [source commit
`37692f5c8acec495bc4d199fbac18a1c6d69ccbd`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/37692f5c8acec495bc4d199fbac18a1c6d69ccbd),
with reviewed ledger head `87ff6f146d920d33e99030ac7a11775b2b457702`. The
post-merge source worktree is clean and remains separate from the stale
`release/v0.0.3-catalog` checkout.

The corrected release harness passed on the exact post-merge ledger head
`b93f4392a10a3f24c73359117897dcf82324708f`, whose release-source parent is
`37692f5c8acec495bc4d199fbac18a1c6d69ccbd`. The eight suites ran 231 tests,
with 227 passes and four intentional skips for the tag-dependent SDK verifier
and three native packaging checks. The exact-head summary is
`summary.log`
with SHA-256
`0d77c60dc3a5d27d70953709c70785b16a7435caebf74ab2d9cb9bedf962c7f3`. Its
source identity receipt is
`source.txt`
with SHA-256
`b7321ed18c9cb7361ef91961ab28d3b42d08275767df6c4398a37b8e4942286e`. The
separate source preflight passed against Pulp source
`27cac10bc3b2db6323a75b931d91a511b0e99b31` and Vellum
`b3a316e926cab262e3c41890e8393b795f0bad4d`; no SDK archive was consumed.

Pulp tag `v1.318.0` is held as **diagnostic input only**. It contains the CPU
A2 contract but no Dawn A2 execution and no A1 precision repair. Pulp PR14364
(`abb22c5da607657d8d78054468e420365e69875b`) repairs arena quarantine and was
reported with a successful exact-head standing `review-verdict` check at the
last live status read, but remains open. A separate Astra advisory PASS receipt
for that head is
`review.md`
with SHA-256
`3a93b8dcecdc200e63c6b996b369b4ffcfb70b4232f678a8547224466945f603`.
Pulp PR14365
(`a976bbd014ff8d8b0a6eb4b10b3ef63ee7b0c51b`) adds the private Dawn A2 program
and is still under CI and standing review. A fresh Astra review of that exact
head returned HOLD with follow-up tests required for reset/error-scope timeout
paths, multiple outstanding blocks and causal failure propagation, and stale
wrapper lifetime across model replacement. The review receipt is
`astra-review.md`
with SHA-256
`1e8ea4e01ae38fdf879ac18011bfcf6760e0ce044b0155f162cbfb60bab83a2e`. Its tests call the provider directly
and drain after submission, so this evidence does not establish public
realtime support. The public Pulp program API still returns
`CapabilityProgramKindUnavailable` for `NeuralA2`, and TONE eligibility still
labels A2 as CPU audio. A separate consumer proving slice is in progress on
`test/t3k-a2-consumer-boundary-1636`; it will remain fail-closed until the Pulp
public session and provider integration exist. The release must wait for the
merged Dawn integration, the A1 repair, a corrected SDK archive with a clean
marker scan, and the independent
44.1/48/96 kHz one/four-instance matrix. The full gate contract, including
32/64/128-frame cells, exact-package review, stapling, Gatekeeper and
publication checks, is in the [v0.0.4 release checklist](release-v0.0.4-checklist.md).

The remaining release inputs are unchanged. The catalog client ID, corrected
Pulp archive, signing and notarization credentials, live Logic/REAPER/Pro Tools
receipts, and final signed/notarized package are still required. Do not publish
from Pulp 1.317.0 or the diagnostic 1.318.0 archive.

## 2026-12-27 at 15:07 UTC

**v0.0.4 remains on hold.** [v0.0.3](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/tag/v0.0.3)
was the latest public release at 14:59:01 UTC. The steward merged
[the previous ledger](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/80)
[at 15:01:59 UTC](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/234c8be44a921e2ec58b0b5ad78722978c72a4ab).
The [reviewed revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/2106d33c42a432128db949c72b3e81288201ae93)
is its second parent. The ledger contents match byte for byte.
All seven checks passed after the [Windows fixture retry](https://github.com/Generous-Corp/tone3000-on-pulp-native/issues/82#issuecomment-8123184916).
The [standing review](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/80#issuecomment-8123140872) and
[required verdict](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52126064766) cover that revision.
The [rendered table check](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/80#issuecomment-8123198433)
confirmed a header and all 28 receipt rows.

### Pulp A2 reference

The [CPU reference](https://github.com/Generous-Corp/pulp/pull/14358)
[merged into Pulp](https://github.com/Generous-Corp/pulp/commit/be3106b6dcdcb996bd847bd686e01db59e38f266)
at 15:00:54 UTC. Its second parent is the
[reviewed revision](https://github.com/Generous-Corp/pulp/commit/16e9ce26764d4b3f43a3e19bafa0d93fb0c1b6c6).
The merge matched Pulp main at the 15:04 UTC check. The separate
[lifetime change](https://github.com/Generous-Corp/pulp/pull/14357)
remained open on hold at [this revision](https://github.com/Generous-Corp/pulp/commit/90ddbd9bc74943390655414b311de877933a7d05).
The [1.317.0 release source](https://github.com/Generous-Corp/pulp/commit/8b1b9422ff330b27eef47efd45978b03c2195ce4)
predates the reference merge. Both commits have identical `pulp.lock` files
pinning Vellum 0.2.13. Only the later revision contains the
[CPU A2 program and factory](https://github.com/Generous-Corp/pulp/blob/be3106b6dcdcb996bd847bd686e01db59e38f266/core/gpu_audio/src/detail/cpu_shared_io_provider.cpp#L372-L513).
A new SDK containing this change and realtime GPU verification remain open.

The 15:03 UTC local build attempt stopped while the Pulp CLI tried to
update from 1.314.1 to the checkout version, 1.317.0. Ninja could not
find `build.ninja`. That attempt produced no CPU execution result.

### M5 host evidence

At 14:49 UTC all five installed bundles matched the older r3 package
and passed strict signature checks. Logic, REAPER and Pro Tools started
before installation. The desktop was locked. The three hosts exposed no
accessible windows and the sampled host processes showed no matching
product or provider mappings. Live observations remain at **0 of 90**.
The next host run needs an unlocked session with the final signed bytes.

### Catalog client and release checks

A private verifier checked the CMake cache, five arm64 build executables
and five staged executables from [the rehearsal source](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/763880eb88336b2257da26cb04ddca1632bf4ada).
It found the catalog fixture in each executable and returned `HOLD_KNOWN_FIXTURE`.
All 13 verifier tests passed without skips. Eleven additional negative
input checks rejected absent, conflicting, malformed or mismatched inputs.
Astra found no remaining issues after the integration tests began requiring
explicit inputs and a newly generated receipt.

The release owner must independently confirm the registered public ID or
its SHA-256. Rebuild all five formats with the registered public ID.
A static match still requires functional sign-in verification.

The reviewed TONE3000 ledger passed all 231 release and receipt tests in
eight clean M5 SSH suites with no skips. The SDK input scan found no
forbidden markers in 117 libraries. A separate local test transcript
recorded 168 passes and four skips. The subsequent six-suite run recorded
172 passes and three skips across 175 cases. Its transcript does not
record the source commit. These results cover release tooling only.

Private receipts from the December 27 recovery

| Receipt | Bytes | SHA-256 |
|---|---:|---|
| `ledger-provenance-1411/releases-1459.json` | 3,892 | `87e2543af66e44695a8c9f45df3f6d0f7b184bf74e8aea8bee4dc988fb89d99f` |
| `ledger-provenance-1411/pr80-frozen-merge.json` | 641 | `cada640d45ea0f3baf3c2b9c54d1efe8b61bca25281451e7cca14856352edbf7` |
| `ledger-provenance-1411/pr80-after-retry.json` | 23,414 | `33ce3694e82f99ef2359d6aa98a8b6df15fb36ff65bf90a5994cb920baad620b` |
| `ledger-provenance-1411/pr80-rendered-proof.txt` | 226 | `82d6598ab9b89266a316141a31db9983a88a1ee36dd47a0aebf1f6145d9bfadb` |
| `ledger-provenance-1411/pulp-14358-1504.json` | 237 | `729bb0308aea96d7a7c9d1c9797d49af6c8d9d4cc666e668584240c26744ce98` |
| `ledger-provenance-1411/pulp-14358-commit-1504.json` | 375 | `d35b2782951c3f890fde225f0651f12f74b8e183e975de86441cbe98c3c8390c` |
| `ledger-provenance-1411/pulp-14358-main-1504.json` | 258 | `739df064fab7a0246582a42d51996842fff4c6d2c9a32761b748d085ff804be9` |
| `ledger-provenance-1411/pulp-14357-1504.json` | 285 | `59c6e46772a859e2f1737bca91aeaee907de4ed13473592e5d4bf01e73e63558` |
| `ledger-provenance-1411/pulp-source-comparison-1506.json` | 1,334 | `ea543545c8bbb058c8c3957d9608a14d9409d37e09ac3016a0e1fe090f8c6bb6` |
| `pulp-pr14358-merged-build-1503.log` | 1,208 | `1704a2be505a4c0d059a4cad486a5c04f7cb4403bfb9dfd6973d45d466143085` |
| `merged-main-1504-release-tests.log` | 3,994 | `8add9ee3578d49f7cc8adba237c87b60c3da75940202b18ddcbe62bf638762b4` |
| `host-availability-1449/m5-r3-refresh.json` | 12,075 | `6ec5e38a890a52b040cb5a59f009a878da7f118f39bd4a28804318d7fccd8643` |
| `host-availability-1449/raw-1449/snapshot.json` | 9,559 | `1763efa5346204839d2ddf650a4d89ddff1d92ef4cdfe1c4999c0e0effb732f1` |
| `ledger-provenance-1411/catalog-binding/verify_client.py` | 13,141 | `19e0a95ee89225f9ee89a05c30858d16b7997064d35bd59bc15a54559e82bc44` |
| `ledger-provenance-1411/catalog-binding/test_client.py` | 8,050 | `9af3ae1446127ea50faea5b61187e6f73895e082c30d223259d0a44b08fa2e25` |
| `ledger-provenance-1411/client-tests-19e0a95ee89225f9ee89a05c30858d16b7997064d35bd59bc15a54559e82bc44.log` | 998 | `0483b420b2cc8591fe89a174a11ccce936f2ac6616235097f45eab8b021154b5` |
| `ledger-provenance-1411/catalog-binding/binding-3fb073532d7d24d16f647bcccbfdb24d7d9224c3eed44c7bb17d82c71a06e3a3.json` | 4,530 | `3fb073532d7d24d16f647bcccbfdb24d7d9224c3eed44c7bb17d82c71a06e3a3` |
| `ledger-provenance-1411/astra-client-19e0a95ee89225f9ee89a05c30858d16b7997064d35bd59bc15a54559e82bc44.md` | 617 | `a2dbf7885ff3960d9abd9ad321b88352851b44b2a881f5cc7ba7d8a44413619d` |
| `ledger-provenance-1411/negative-inputs-1459.json` | 1,052 | `cad1f047157fdd14b6e5b66a49d6814428566caea8df08d401bdb7fcea61b1f9` |
| `release-tests-merged-1451.log` | 3,487 | `8d4b7b17a4acde202deec937b12286042cda409b10e0837c402cf2392e1a75f3` |
| `ledger-provenance-1411/ssh-suites-2106d33c42a432128db949c72b3e81288201ae93.log` | 26,398 | `05f85f731ae45c21c651ef2997f178f5748084c2f1eb6743a822c2f89dc60493` |
| `ledger-provenance-1411/sdk-inputs-2106d33c42a432128db949c72b3e81288201ae93.log` | 996 | `c0d33e6506322b7dc3d0f70a337742f4a385f999a52e4e530c5f01d49be75127` |

## 2026-12-27 at 14:44 UTC

**v0.0.4 remains on hold.** [The previous ledger](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/81)
[merged at 14:34:59 UTC](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/ccd59922b20d45e7bc6bedf0bcee01257631c790).
Its [second parent](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/548757d0d40855fefc14760a134d322679fc035f)
received the [standing review](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/81#issuecomment-8122687852).
The merge preserved the reviewed ledger byte for byte.

### Installer and catalog

The validator rejected r2 because its installer manifest had zeroed mode
fields, as recorded at 14:18 UTC. Its replacement, r3, passed the installer
validator from [this ledger revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/548757d0d40855fefc14760a134d322679fc035f).
The 92,729,160-byte stapled r3 installer has SHA-256
`4dc04f22c8b0edb17bb125366be73f861c11d68a154b16a5a88cb089dfa47acf`.
All 187 native bill-of-materials entries passed. The 536-byte validation
receipt matched the original r3 receipt byte for byte.

**Catalog sign-in requires the registered public client ID.** All five r3
bundle fingerprints matched r2 and the installed bundles on M5. All five
executables contained the archived fixture client ID. The release owner
must confirm the public ID registered with TONE3000 for this distribution.
Use the [catalog build settings](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/763880eb88336b2257da26cb04ddca1632bf4ada/docs/updates.md#L27-L38)
and rebuild all five formats on approved source and SDK inputs. The r3
[product revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/626220dd9cab0906cefc018c0b8a5246c021c8bf)
also predates the [editor fix](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/79).
The earlier M5 inventory covered Standalone, AUv2, VST3 and CLAP. The
r3 comparison also includes AAX. The 14:17 UTC host inventory recorded
**0 of 90** live observations. M5, M3 and M5s had locked desktops. M5
was the only machine with all three DAWs at the inspected paths. Its
sampled Logic, REAPER and Pro Tools processes showed no matching TONE3000
mappings. Verify each format in an unlocked session on the new signed bytes.

### Matrix diagnostics

The focused native tests identify the [editor merge](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/35131297932663ffcb705edd3d7a4e1b6c4bf0a1).
The accompanying 48 kHz A1 manifest cited at 14:18 UTC verifies the files
for nine renders. It does not independently identify the build or confirm
GPU execution. All callback-overrun counts were zero. The table lists
scheduled deadline misses.

| Requested path | Instances | 32 frames | 64 frames | 128 frames |
|---|---:|---:|---:|---:|
| CPU | 1 | 1 | 1 | 0 |
| CPU | 4 | 1 | 0 | 0 |
| GPU | 4 | 0 | 0 | 0 |

An offline replay of the earlier M3 A1 waveforms found fourth-instance
errors at 44.1 kHz on zero-based frames 4813 and 4814 in both channels
at all three block sizes. At 96 kHz, 14 of 36 GPU signed-sum checks failed
across seven stereo windows. All 36 CPU checks passed. No diagnostic cell
counts toward qualification.

### Pulp and release checks

At 14:29 UTC the [CPU A2 reference implementation](https://github.com/Generous-Corp/pulp/pull/14358)
was open at [this revision](https://github.com/Generous-Corp/pulp/commit/16e9ce26764d4b3f43a3e19bafa0d93fb0c1b6c6).
At 14:42:39 UTC that revision was first in the merge queue and awaiting
checks. The queue receipt shows no merge.
The [standing review](https://github.com/Generous-Corp/pulp/pull/14358#issuecomment-8122086576)
covered the Full-model test vectors, single-stream contract and
[32 MiB history limit](https://github.com/Generous-Corp/pulp/blob/16e9ce26764d4b3f43a3e19bafa0d93fb0c1b6c6/core/gpu_audio/src/detail/shared_io_a2_spec.hpp#L55-L61).
The [provider lifetime change](https://github.com/Generous-Corp/pulp/pull/14357)
was on hold and behind main at [this revision](https://github.com/Generous-Corp/pulp/commit/90ddbd9bc74943390655414b311de877933a7d05).
The lifetime patch passed `git apply --check` on the reference revision,
but its proposed test called a private method. The M5s team has the
follow-up to verify the guard through an internal test. Realtime A2
and the independent rate and instance matrix remain unverified.

The [merged source](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/763880eb88336b2257da26cb04ddca1632bf4ada)
passed the official SDK input check for Pulp 1.317.0 and Vellum 0.2.13.
The scan found zero forbidden markers in 117 SDK libraries. A local test
transcript recorded 196 passes and four skips. A clean SSH run on the
ledger revision with identical release tools passed all 231 tests across
eight suites without skips. A separate run passed 29 hosted comparison
parser tests.

### Unsigned fixture builds

Two arm64 builds of the [merged source](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/763880eb88336b2257da26cb04ddca1632bf4ada)
used the [catalog test fixture](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/763880eb88336b2257da26cb04ddca1632bf4ada/tools/release/test_stage_v004.py#L180).
Both inventories cover Standalone, AUv2, VST3, CLAP and AAX. The original
and out-of-tree builds have different executable hashes. Neither is a
release input. Do not sign, install or distribute these builds.

The local out-of-tree staging attempt failed the expanded manifest check.
A clean M5 SSH run with identical executable checksums passed the unsigned
preflight for 165 staged paths with zero AppleDouble entries. A recursive
check found no extended attributes. A separate rehearsal with archived
outputs also passed the staging preflight.

The private unsigned test installer contained 177 entries across the five
component manifests. It weighed 92,777,630 bytes and had SHA-256
`591691380560291d53299c152e6a5d4320e833fff200cf4bf85d3f1293f163cf`.
The release validator correctly rejected its missing installer signature.
No signing, notarization, installation or publication took place in this
rehearsal.

Private receipts from the December 27 recovery

| Receipt | Bytes | SHA-256 |
|---|---:|---|
| `ledger-provenance-1411/r3-validator.json` | 536 | `fda08884d58b78ffc8aeadd0d39b107f8b9c18f17e9b47e68e85419607bf6b9d` |
| `ledger-provenance-1411/r3-validation.log` | 9,984 | `226c04645e1417aac07631566cb4728c5dda670e67d914f242f234d9542c77b1` |
| `ledger-provenance-1411/r3-fixture.log` | 1,460 | `619b0ecffbf40f42e563baafcdaba5a2504d264801c708f612c418ea0a527337` |
| `ledger-provenance-1411/replay-stage-r2.log` | 1,383 | `6a0fa7741d690e26236fc5a0f4e13f6072ea9a4d7ff86deec7acb6ae3d834643` |
| `ledger-provenance-1411/ssh-suites-548757d0d40855fefc14760a134d322679fc035f.log` | 26,398 | `6a67737455282d72d5a513e0470083f455fdb74dfc9c0c4a68d5dafe974b32e0` |
| `ledger-provenance-1411/hosted-parser-548757d0d40855fefc14760a134d322679fc035f.log` | 3,895 | `0862525b9d2bda8cf11a516aa716088a58b3fad74b2278e1783b46684cd539e0` |
| `host-availability-1409/evidence-index.json` | 4,952 | `06302d3443251edf5a2412a707cdbd0406540182d7c603daf14d00d79ad93293` |
| `ledger-provenance-1411/sdk-inputs-763880eb88336b2257da26cb04ddca1632bf4ada.log` | 996 | `40b7b0b1f8a97b2e13b5a19962a90a3a6686886a6ce26385cc8dfad747238b16` |
| `release-tests-merged-main-1430.log` | 3,520 | `16591cf7f1aa7ff8582ab60aa4f265e15d02f15c41602b07e8e260641538f993` |
| `ledger-provenance-1411/pulp-14357-1430.json` | 544 | `41e68f042731fb2f12ea43fd67ba66532f0e6a15503a1ba473ad498c359024c0` |
| `ledger-provenance-1411/pulp-14358-1430.json` | 452 | `17df61f83f0fe067b6bfd2ad8b5a6bd4d49a2e5db91b0d1259661ba473256cd5` |
| `installed-v004-inventory-20261227T140855Z.log` | 2,454 | `1ed738f9ad745e9b79a6deb0ca4f5c50d000b4bf0b13d2ebea5cec9db656c039` |
| `host-availability-1409/m5-r3-blocker.json` | 20,742 | `e0c241d505f7080d753d9f963921648dd6f31c7ac6200a061d3ae27c6d23d21f` |
| `qualified-source-matrix-1304/parity-followup/run-a.json` | 53,465 | `f073b2d6c24ff506c4b2bf74554841763d92b659f19497050f772febb427eb96` |
| `pulp-a2-provider-alive-apply-check.txt` | 1,142 | `c3095c32b3794c1149dfe85bcb3a197b4198c497996a243048c9668d9182a9e0` |
| `drain-1119/drain-1303/pulp/m5s-approved-canonical-1400.md` | 885 | `918310da917e79ab2a4578160c7298dec5199a7c4b9f7019479a84eb22d47c74` |
| `ledger-provenance-1411/pulp-14358-review.json` | 3,295 | `70b62aeb86c0b372f80985b6ce7e616ecccef95801aa21a710605897361a41df` |
| `drain-1119/drain-1303/pulp/m5s-canonical-1352.txt` | 1,155 | `35dc3433074b65ab7698aac8905dccc559f7a29eb4c82af8c2e311d52d42284f` |
| `ledger-provenance-1411/pulp-14358-queue-1442.json` | 282 | `65cab625c6d45dea8ae5e8771790dce07135a88de224264075dccd9e72382894` |
| `fixture-merged-main-1436.jlI940/original/build-inventory.json` | 5,317 | `2979851d77e67d22afb85249be224379877b2c4639ab046ae551c03b12fd7ca8` |
| `fixture-merged-main-1436.jlI940/external/build-inventory.json` | 5,301 | `a31152c83083a6f909a7d140192d20d06fa1b7802bed325adb9680b4e3e53982` |
| `fixture-merged-main-1436.jlI940/external/executable-checksums.sha256` | 696 | `23320ba89a728fcbd1fb3dacc560f7d9a539468651ab56bf3da3f52e59cf43a8` |
| `fixture-merged-main-1436.jlI940/external/stage.log` | 529 | `13deb1959e07b73a616dea451e250e378007d7b6124e7c13a0196d0e321dc87d` |
| `fixture-merged-main-1436.jlI940/ssh-external/executable-checksums.sha256` | 696 | `23320ba89a728fcbd1fb3dacc560f7d9a539468651ab56bf3da3f52e59cf43a8` |
| `fixture-merged-main-1436.jlI940/ssh-external/stage.log` | 724 | `75539fddf58470885af338d6d34c65c73744f86f7cffa75a104276c4529d9b36` |
| `ledger-provenance-1411/pr80-stage-attrs.json` | 303 | `cde1b6afa2719646298028bbd570ebccccd52e6678e9731c83f03bb9fce54bd7` |
| `fixture-merged-main-1436.jlI940/ssh-external/inventory-summary.json` | 4,241 | `5c6c03de0c29f78485de838fbbeff4bb0249cfc03bbc24c37db8359581235cf7` |
| `fixture-merged-main-1436.jlI940/ssh-external/negative-validator.stderr` | 622 | `e4edd6309ea3d3be0fe2fd45f0f623b7e79434f51224cb5c5329b5f7b6eb9d8c` |

## 2026-12-27 at 14:18 UTC

**v0.0.4 remains on hold.** [v0.0.3](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/tag/v0.0.3)
was the latest public release at 14:18:02 UTC. The steward merged
[the previous ledger](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/75)
into [main](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/763880eb88336b2257da26cb04ddca1632bf4ada)
at 14:11:50 UTC. Its second parent matches the
[reviewed head](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/b4d9a9a37001cca8ead2f466f361ccea80f63dae).
All seven checks passed, followed by the
[standing approval](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/75#issuecomment-8122225415)
and the [required review verdict](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52120351968).

### Installer correction

The previous 92,548,804-byte stapled installer, SHA-256
`461e793be1ca366c8fd915b985e80a70296326fd21c163badb5f978eefa3c5f7`,
contains [older product code](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/626220dd9cab0906cefc018c0b8a5246c021c8bf)
and predates the [editor fix](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/79).
The [merged validator](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/ceaaba76e1b1d9abdef9642caaabc36a0dfa76d6/tools/release/validate_v004.py#L489-L519)
rejected it with `BOM mode or link mismatch: .` even with the original source pin.
The packaging helper used `mkbom -s`, which left all 187 mode fields at zero.
On M5, all five installed bundles matched the old payload using the
[shared SHA-256 fingerprint function](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/763880eb88336b2257da26cb04ddca1632bf4ada/native/tools/tone3000_bundle_hash.py).

A separate, unsigned packaging experiment used the same signed bundles from
a clean extraction. Keeping the full `pkgbuild` bills of materials preserved
all 187 entries across five components with zero AppleDouble entries. The
merged payload checks accepted all five bundles for the original source.
The newer source check stopped at Standalone with a provenance mismatch.
Separate checks of each build record rejected the
[newer source pin](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/ceaaba76e1b1d9abdef9642caaabc36a0dfa76d6)
for all five formats. Eight native packaging and staging tests passed.
The unsigned control remains excluded from release.
Rebuild all five formats with the approved source and SDK, retain native
bills of materials, then sign, notarize, staple and validate the new installer.

### Native diagnostics

[The editor merge](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/35131297932663ffcb705edd3d7a4e1b6c4bf0a1)
with Pulp 1.317.0 passed 173 eligibility cases and same-model lifecycle
checks. After one of four instances released its model, the others continued
independently. The rig test measured 29 samples of latency at 44.1 kHz and
76 at 96 kHz.

The separate 48 kHz A1 diagnostic covered 32, 64 and 128 frames for one
and four CPU instances and four GPU-requested instances. All 33 files
matched the manifest. The GPU-requested logs reported 384 samples of
latency, zero scheduled misses and zero callback overruns. The CPU logs
reported three scheduled misses and zero callback overruns. The manifest
does not establish GPU execution, model identity or a single-instance GPU
result. A2 realtime, the full independent matrix, editor behavior in live
hosts, Logic, REAPER and Pro Tools receipts on the final bytes, final
release review and publication remain open.

Private receipts from the December 27 recovery

| Receipt | Bytes | SHA-256 |
|---|---:|---|
| `merged-main-1358-native-tests-v2.log` | 1,456 | `724c44147a51d6eb8422573d772e19de6e54a2111a33d1fc267bcb048ef420a4` |
| `merged-main-matrix-20261227T141053Z/manifest.sha256` | 2,840 | `0d4f6c058b0d9a22931fd8ae60877ce90c75b5c1938eab92aac5d26cfc49ee8b` |
| `ledger-provenance-1411/previous-installer.log` | 511 | `1d3ef0ad760b1e760351fd7b14b8c78f10ae464768e53e2e4eadc6486a190664` |
| `ledger-provenance-1411/latest-public.json` | 951 | `f5b0a07f78d73da57b307af8ab440ced5b104ef1b24215acccfd9e0a2c7df00f` |
| `ledger-provenance-1411/identity-controls.log` | 1,136 | `0df5008f602d3b39041ba1ab6403184b23fc324686cae2fe2732a6616eaacc10` |
| `ledger-provenance-1411/ssh-bom-tests.log` | 918 | `96a164b80b29fde4462ab7d177ead2731e8888d86d2c603e1bdd9064f927c138` |
| `ledger-provenance-1411/control-r1.log` | 13,047 | `2a721e45a4995302a81526c526e5aae15df3cc616bcbef70dfe55f72d1f41d80` |

## 2026-12-27 at 12:58 UTC

The narrow p95 estimator repair on existing PR73 is at exact head
`b7f90cf5fcd8936942592b46c438b998e945d939`, still draft and unarmed. Hosted
native macOS acceptance passed on this commit. Separate synthetic tests
exercised the repaired p95 estimator. The exact advisory Astra receipt is
`factory-exact-b7f90cf5fcd8936942592b46c438b998e945d939.md`
with SHA-256 `b865365ca85ce9d57c64cb9fdfe4464b9238d3844354e001907cf2610f76bcb0`.
The factory test receipt is
`factory-p95-tests.log`
with SHA-256 `2fe9e49e5bd4ae6414f63854fced4472ca3888460fa1ef255b504cf1a0416c24`.
[Windows CI](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52111216236/job/161134433759)
completed successfully at 12:58:22 UTC. This diagnostic evidence does not
qualify A2 realtime support or the release matrix.

## 2026-12-27 at 12:57 UTC

The exact installed AUv2 now has a successful Aqua-session receipt. Running
`auval -v aufx TnPv Gnrs` through `launchctl asuser` with `launchctl managername=Aqua`
passed Cocoa view discovery, callbacks, parameter checks, 44.1/48/96 kHz
render tests, channel handling and the final `AU VALIDATION SUCCEEDED` gate.
Receipt `auval-aqua-t3k-v004.log`
is 9,684 bytes with SHA-256
`5cb9021a1407d84eb58e52a5113e56a62e7a7b1ff223ce8093e0d28d4b401806`. A
repeated as-user receipt is
`auval-launchctl-asuser.log`
with SHA-256 `a8c784da372dad36eecfb61d922250033261bfab078f41e2c4c7d02ff46edfc0`.
The ordinary SSH Background namespace still reports no third-party Audio Units,
so this host result must remain bound to the Aqua session.

Logic Pro, REAPER and Pro Tools are installed on M5, but no visible DAW window or
exact plugin-load/render receipt was observable from the current automation
surface. Logic PID 39775 had no mapped TONE3000 module. The next concrete action
is a visible Aqua Plug-in Manager lookup and fresh disposable project load. This
remains an external live-host interaction gate, not a pass inferred from AUVal or
process presence.

## 2026-12-27 at 12:52 UTC

The focused tests covered [the original validator repair](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/84cc594e910f1d5cb643f3af8955b736bea4b813).
The [Astra advisory approval](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/76#issuecomment-8120840364)
was posted at 12:56:51 UTC. The 31-test transcript is
`pr76-84cc594-tests.log` with
SHA-256 `df2a6a2a1468a796eb97b29bcbc4945ef82f40c5d2d0126e61340cf203557314`;
all 31 tests passed in 4.961 seconds. PR76 remains draft because the
repository's Shipyard App allowlist refuses the ready-for-review mutation for
this bot-owned PR. The exact owner is the repository's GitHub/Shipyard
workflow. No merge, arm or self-approval was attempted. Required next action
is the standing reviewer or steward marking the exact approved head ready and
posting the fleet verdict, after which hosted native/macOS checks can run.

The exact stapled package still passes the repaired validator. The updated
validator transcript is
`validate-v004-v1317-pace-optional-84cc594.log`
with SHA-256 `f4038d29138c00a5a32073fef87ff49c824932a1e0e366935f1ffb096488777e`.

## 2026-12-27 at 12:46 UTC

Astra exact-head review of release-validator PR76 found and repaired two more
wrapped-AAX edge cases. The validator now requires exactly one Distribution
metadata child for an unwrapped AAX and exactly two when the nested
`__Pace_Eden.bundle` exists. It binds the nested child to
`com.paceap.eden.dsig.bundle` and matches both nested version fields to the
nested Info.plist. The exact PR head is `84cc594e910f1d5cb643f3af8955b736bea4b813`;
31 focused tests pass, including native productbuild metadata coverage and
negative tests for omitted and incorrect PACE metadata. Fresh Astra review is
running on this exact head.

This changes validator policy only. The exact notarized package remains the
previously recorded post-staple byte set and is not rebuilt or republished from
this draft PR.

## 2026-12-27 at 12:42 UTC

The exact v0.0.4 package remains notarized, stapled and Gatekeeper-accepted.
Post-staple package SHA-256 is `461e793be1ca366c8fd915b985e80a70296326fd21c163badb5f978eefa3c5f7`.
Apple notarization submission `202841e3-a85c-4a07-827f-a50504eddca6` was
Accepted. The package was installed on M5 from the exact post-staple bytes.
Deep-strict codesign passed for AUv2, VST3, CLAP and AAX, and CLAP validation
passed 16 non-skipped tests with zero failures. AUVal and AudioComponentFindNext
found no third-party units on that host, so Logic AU registration is still open.
No live Logic, REAPER or Pro Tools load/render receipt exists.

Release validator PR76 is draft and unarmed at exact head
`de8087aa26d31b2254c8b3fd553dcd2d94338f67`. The repair makes PACE/Fusion
wrapping optional for Apple-signed AAX, fails closed on partial wrappers, allows
only the expected in-payload signature link, and validates productbuild's nested
PACE metadata against the nested Info.plist. The exact-head 29-test suite passes.
Fresh Astra review is running on this head. The exact stapled-package validator
receipt for the preceding repair passed all five formats and recorded the
Apple-only AAX policy at
`validate-v004-v1317-pace-optional-f047c1d.log`
with SHA-256 `08ec32bd3a94ae7adbaad2ac761cdb04e9045d9bcce409a7739687bb155c5e22`.

The public v1.317.0 SDK is marker-clean but its public contract still rejects
NeuralA2 capability binding. Private blocking-readback and diagnostic matrix
runs remain excluded from A2 realtime claims. Required 44.1/48/96 kHz
one/four-instance qualification, Vellum editor fix verification, visible DAW
receipts and public v0.0.4 publication remain open.

## 2026-12-27 at 11:37 UTC

**TONE3000 v0.0.4 remains on hold.** [Pulp v1.317.0](https://github.com/Generous-Corp/pulp/releases/tag/v1.317.0)
was published at 11:32:02 UTC as release ID 499475742. Both Darwin smoke jobs
and the [release workflow](https://github.com/Generous-Corp/pulp/actions/runs/52092450528)
passed. A fresh download matched both GitHub’s asset digest and the checksum manifest.

| Public asset | Asset ID | Bytes | SHA-256 |
|---|---|---:|---|
| [macOS arm64 SDK](https://github.com/Generous-Corp/pulp/releases/download/v1.317.0/pulp-sdk-darwin-arm64.tar.gz) | 951880911 | 197,195,252 | `1e0cb1621e52b3e331ce1e138ed558a8c07481e582a589500b1a8dfb5280a406` |
| [SHA256SUMS](https://github.com/Generous-Corp/pulp/releases/download/v1.317.0/SHA256SUMS) | 951897758 | 1,176 | `d6ce33b94daeb6bc4254ebd9b4b02956d014b49a7b215836b1df3aaec559fd43` |

The SDK records a clean `official-release` build from [Pulp source](https://github.com/Generous-Corp/pulp/commit/8b1b9422ff330b27eef47efd45978b03c2195ce4)
with Vellum 0.2.13 matching the [release lock](https://github.com/Generous-Corp/pulp/blob/8b1b9422ff330b27eef47efd45978b03c2195ce4/pulp.lock).
The [library scan](release-evidence/receipts/pulp-1.317.0-public-arm64-scan.log)
found zero forbidden markers across 117 libraries. The receipt is 790 bytes
with SHA-256 `c74261be835173576b57b8ffa5aca3872ede2f05822ead51fbf7dff86d1e7334`.

The [public contract](https://github.com/Generous-Corp/pulp/blob/8b1b9422ff330b27eef47efd45978b03c2195ce4/core/gpu_audio/include/pulp/gpu_audio/gpu_audio_program.hpp#L227-L230)
still returns `CapabilityProgramKindUnavailable` for `NeuralA2` when validating
a descriptor against a prepared capability. This SDK is for CI only.
A2 realtime, runtime qualification, packaging, signing, live hosts and public
TONE3000 release remain open.

The steward merged [the four-slot VST3 harness](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/68)
at [the verified merge commit](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/77f6f1ce3a6fb363a8bed55dfb1e86388bd82f65).
The [native workflow repair](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/61/commits/22a01206f9b84e50364ca6012ad8250e292a968b)
was under test on the GitHub-hosted ARM64 runner.

## 2026-12-27 at 11:23 UTC

The source checks on [TONE3000 main](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/96cadd831ad82ee34a2fe430ca9391aa97fdcf30)
passed all 3 release checklist tests, 21 live receipt schema tests and 6
publication verifier tests. The [test transcript](release-evidence/receipts/release-loop-1123-validator-suite.log)
is 374 bytes with SHA-256 `18cb71fbc52651fdf2e7aebe4a10db3aa57229e117205635f67126f650977769`.
These results cover the source checks only. They establish no package, signing,
live host or publication result.

## 2026-12-27 at 11:20 UTC

**v0.0.4 remains on hold.** The latest public release was [v0.0.3](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/tag/v0.0.3).
The [Pulp v1.317.0 workflow](https://github.com/Generous-Corp/pulp/actions/runs/52092450528)
had 12 successful jobs. The [Darwin arm64](https://github.com/Generous-Corp/pulp/actions/runs/52092450528/job/161098465050)
and [Darwin x64](https://github.com/Generous-Corp/pulp/actions/runs/52092450528/job/161098465059) smoke jobs were queued.
GitHub returned HTTP 404 for the v1.317.0 release by tag. No official checksum
manifest was available there. The CI archive is diagnostic only. Pulp 1.316.0
remains held and A2 realtime support remains unverified.

The eight pull requests below were open. Linux x64, Windows x64, CodeQL and three
analysis jobs passed on each head. The required GitHub Actions `review-verdict`
status is separate from these checks and from native macOS acceptance.

| Pull request | Exact head | Native macOS | Review verdict |
|---|---|---|---|
| [PR 67](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/67) (ready) | [`92e547628d687bce7499e14725ec36488040fa5c`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/92e547628d687bce7499e14725ec36488040fa5c) | [success](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52085911438/job/161053194082) | [success](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52094436230) |
| [PR 68](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/68) (ready) | [`14de993f2715f8b194100c93fa3ef5c3e3fb6f20`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/14de993f2715f8b194100c93fa3ef5c3e3fb6f20) | [success](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52094052363/job/161079349193) | [success](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52100709946) |
| [PR 69](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/69) (ready) | [`728d51906619cda9808456838889193a0f6fb4f8`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/728d51906619cda9808456838889193a0f6fb4f8) | [queued](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52099517487/job/161096918748) | [success](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52099764059) |
| [PR 70](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/70) (draft) | [`5388e71850bc1b5864dd1d894df02108033a72ba`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/5388e71850bc1b5864dd1d894df02108033a72ba) | [queued](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52090728649/job/161068653371) | [pending](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52091563473) |
| [PR 71](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/71) (draft) | [`87379755729cd553c968dd03e2a4c16031187194`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/87379755729cd553c968dd03e2a4c16031187194) | [queued](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52092999429/job/161075930410) | No status |
| [PR 72](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/72) (draft) | [`b5add16b615733add4b39e442e2161b2ddd66f8c`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/b5add16b615733add4b39e442e2161b2ddd66f8c) | [queued](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52094452697/job/161080619223) | No status |
| [PR 73](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/73) (draft) | [`129181b08559564d3f48ddddb4f97e5b37d05e32`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/129181b08559564d3f48ddddb4f97e5b37d05e32) | [queued](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52094891159/job/161082070383) | No status |
| [PR 74](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/74) (draft) | [`f8647e4ec6eb299021794fba21688ab9c037c8ab`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/f8647e4ec6eb299021794fba21688ab9c037c8ab) | [queued](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52098039021/job/161092198666) | No status |

The steward owns admission. Verify the merge parents on main before using any
change as a release input.

## Earlier observations

**v0.0.4 is on hold.** The [public release list](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases)
showed [v0.0.3](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/tag/v0.0.3) as latest, release ID 495037724, published 2026-12-23 18:25:53 UTC. The listed installer was 97,271,215 bytes, SHA-256 `9f145e62e5f84cc73be79da6a7707520fafc4f4474ed57e3234508c5b3ff63d3`. The latest release was checked on 2026-12-27 at 09:43 UTC.
This ledger records a snapshot. Check the linked PRs for subsequent heads,
CI and the standing review before using any source for a build.
All timestamps in this ledger are UTC observations. Each dated entry records what was known at that time. GitHub event timestamps and the host UTC clock are authoritative if a review runtime reports an earlier local calendar date.

## 2026-12-27 execution-loop update — 11:08 UTC

The Pulp workflow `52092450528` has produced the darwin-arm64 CI SDK artifact,
but the workflow is still in progress because the Windows arm64 job remains
active. The official `v1.317.0` release endpoint and checksum manifest are still
absent. The downloaded CI tarball is 197,195,252 bytes with SHA-256
`1e0cb1621e52b3e331ce1e138ed558a8c07481e582a589500b1a8dfb5280a406` at
`pulp-sdk-darwin-arm64.tar.gz`.
Its embedded provenance identifies SDK `1.317.0`, Pulp source
`8b1b9422ff330b27eef47efd45978b03c2195ce4`, Vellum 0.2.13 and a clean
official-release build. This CI artifact remains diagnostic and is not a
publication input.

An independent scan of the tarball checked 117 `.a`, `.dylib`, `.o` and `.so`
members and found zero forbidden release markers. The receipt
`ci-marker-scan.log` is 16,620 bytes, SHA-256
`08c751efe1202138f639a759ae96b4ee9d9d741ad10673e11510df5b3d6ff274`.
The exact `libpulp-gpu-audio.a` symbol scan found A2 calibration and CPU
reference symbols, but no A2 realtime GPU-provider symbols. Receipt
`a2-symbol-scan.log` is 47,264 bytes, SHA-256
`568cdf7e103be471a21cf0aec18b207ba8735bc651f7de5564d57fe6b6d5b22c`.
This does not qualify A2 realtime support and does not authorize a TONE build
or publication from the CI artifact.

TONE PR74 is open draft at exact head
`f8647e4ec6eb299021794fba21688ab9c037c8ab`. Its A1 conditioning/eligibility
repair has an Astra advisory APPROVE receipt
`a1-dimensions-1045/astra-f8647e4ec6eb299021794fba21688ab9c037c8ab-review.md`,
2,318 bytes, SHA-256
`d400c84a07c285e4b2b2ea0a37db2b4a0659f5fde6f87dba8c2883155a79aba7`.
Linux and Windows checks are green, native macOS acceptance is queued, and the
PR remains unarmed. Its held-SDK diagnostics are not release evidence.

The private M3 clock-only optimization replay now has an Astra PASS receipt
`matrix-telemetry-1047/astra-clock-v3-review.md`, 789 bytes, SHA-256
`80c98d7469b259216e7ccb04877ed54fef82a58273433c1a70bc1070b2b8da3c`.
The corrected private clock receipt is 21,455 bytes, SHA-256
`02e7080974b5920c68f6891a865e51af78dcf517997921ec4ddad9e86f67fb99`.
It remains a clock-only follow-up and is excluded from the release gate.

## 2026-12-27 execution-loop update — 10:49 UTC

The official Pulp v1.317.0 workflow `52092450528` remains in progress. The
latest GitHub snapshot has the darwin-arm64, darwin-x64 and iOS jobs green, with
windows-arm64 and windows-x64 still running. Linux arm64 and x64 completed
successfully, but the workflow has not published its release assets. No official
release asset or `SHA256SUMS` manifest exists yet, so the TONE build remains
unstarted against v1.317.0 and the held 1.316.0 SDK is still excluded.

A clean detached worktree at merged-main `96cadd831ad82ee34a2fe430ca9391aa97fdcf30`
reran `test_v004_checklist.py`, `test_live_receipt_schema.py` and
`test_validate_v004.py`. The release validator passed 94 tests with two
documented skips. The exact combined transcript
`release-harness-1049-combined.log` is 3,742 bytes, SHA-256
`7e4fe0a71e494461c7f4be1371c0f8a222111ca551f61977fba697bc46758dbd`. It
contains the 3-test checklist, 21-test live-receipt schema suite and 94-test
validator suite with two documented skips. This remains source and
synthetic-fixture evidence only.

Host readiness was refreshed independently. M3 is macOS 27.3.1 build 26C91
with Logic Pro 13.0.1 and REAPER 7.86, but no Pro Tools installation or TONE
bundles. M5 is macOS 27.3 build 26C62 with Logic Pro 13.0.1, REAPER 7.86 and
Pro Tools 26.4.1.179, but no TONE bundles. M3 inventory
`m3-host-inventory-1048.log` is 411 bytes, SHA-256
`de23a929a75cc54df6f448f6acf2a905dda1eeb03c7b6846eb51ffbc0df097ad`.
M5 inventory `m5-host-inventory-1048.log` is 412 bytes, SHA-256
`9ee7869ac7b8e1bbd8381ee610ca5b56d8c19a3b2bb2e0c1d39b22889c62c535`.
These are readiness records, not live plug-in receipts.

## 2026-12-27 execution-loop update — 10:37 UTC

Pulp main is now `8b1b9422ff330b27eef47efd45978b03c2195ce4` after the reviewed
version bump, and tag `v1.317.0` exists at
`a2e093e428c9e41537122fc71660c978b89bbfb7`. The official Pulp release workflow
`52092450528` is still building its six platform SDK archives. No v1.317.0
GitHub release or checksum manifest was published at this observation, so no
TONE build has consumed it. Source-only A2 evidence is the pinned header
`pulp-v1317-a2-calibration-record.hpp`, 4,463 bytes, SHA-256
`4ff8d07f315990d489ff45969f609bb5845096f827dfb88525041dbed69f7469`.
The JSON receipt is 386 bytes, SHA-256
`bacfe314a0884faedcab86c79c044932512a3efe1b9a997d1a078efb0a9587f2`.

TONE PR67 is ready, green on all seven checks and has an exact-head standing
`verdict: APPROVE head:92e547628d687bce7499e14725ec36488040fa5c`; it remains
open for steward admission. PR68 is at repaired head
`14de993f2715f8b194100c93fa3ef5c3e3fb6f20`, with all non-native checks green,
fresh Astra APPROVE and native macOS acceptance queued. PR70 remains the held
SDK denylist repair. PR71 is the model-format documentation repair, PR72 is
the Perfetto trace-isolation repair and PR73 is the Python factory-driver
repair. These three remain draft and unarmed while their native checks settle.

The clean merged-main release harness passed 94 validation tests with two
documented skips, 3 checklist tests, 21 live-receipt schema tests, 30 SDK
validator tests with one documented skip and 6 publication tests. Transcript
`release-harness-current-main.log` is 4,114 bytes, SHA-256
`8b66442aa7ab8c928f1e4976931d92ce7ca2d85cbf10b2287d102733bf65db77`.
This is harness evidence only. It does not qualify the new SDK, GPU/A2
realtime, package, signing, notarization, live DAW behavior or publication.

The required one/four-instance 32/64/128 matrix, corrected SDK preflight,
five-format package, signing, notarization, stapling, Gatekeeper, live Logic,
REAPER and Pro Tools receipts, final Astra release review and public v0.0.4
publication remain open.

## 2026-12-27 SDK scans and merged changes — 09:43 UTC

**Pulp v1.316.0 remains on hold for v0.0.4.** The [SDK audit](release-evidence/pulp-1.316.0-arm64.md) found no named A2 provider symbols in the GPU archives it inspected. We still need the reviewed provider, a qualifying SDK and independent realtime measurements.

The 13 text matches in the 08:57 inventory came from the CLI, reload headers and CMake files, including the scanner’s own definitions. The [top-level library check](release-evidence/receipts/pulp-1.316.0-root-library-scan.log) found zero matches across 79 libraries. The [release validator](release-evidence/receipts/pulp-1.316.0-shipping-library-scan.log) checked all 117 library files in the pinned archive, including the bundled Vellum and Skia dependencies. All 98 static archives and 19 dynamic libraries passed its forbidden-byte scan.

| Receipt | Bytes | SHA-256 |
|---|---:|---|
| Top-level libraries | 420 | `4821f4fa02e64adcffaaf48d3ab53c8cd426cc09f18638e8a4324d8124321d74` |
| Release validator | 800 | `17f6c0a3f41ae5e0f2967e92d72bd168d0b21a0c9e76930a7fc69d88465295aa` |

| Merged change | PR head | Merge on main |
|---|---|---|
| [Unsigned staging](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/59) | [`9135b179be`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/9135b179bed342b9acb39cafac0f77eb98e676e6) | [`20d1f103ec`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/20d1f103ec4010dc4db1ab204d2d342dd4395904) |
| [Live receipt verifier](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/65) | [`cae73dcf15`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/cae73dcf15f367496872d8faa392b7361ee89cc8) | [`64390a61ca`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/64390a61cacf6a8ce1637b07fef91ec38cf36eea) |
| [Catalog sign-in fix](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/64) | [`1348111acf`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/1348111acf082e02c31bc874b6fd423ffe5b6a3f) | [`e44c0ceb6e`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/e44c0ceb6e6a5eb5a84c094ecdfc25530ad84c86) |
| [Release ledger](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/66) | [`995ab1bfba`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/995ab1bfba25cb6c0b00738e690dc1a2c6953bfc) | [`96cadd831a`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/96cadd831ad82ee34a2fe430ca9391aa97fdcf30) |
| [Pulp GPU adapter identity](https://github.com/Generous-Corp/pulp/pull/14328) | [`c8a3b975c5`](https://github.com/Generous-Corp/pulp/commit/c8a3b975c5c78718c26d363ea99b4bbf388d2e7f) | [`48d7613b87`](https://github.com/Generous-Corp/pulp/commit/48d7613b87bb0991ac413cd0da240de1f17f8e33) |
| [Pulp A2 callback-rate harness](https://github.com/Generous-Corp/pulp/pull/14338) | [`4ea76dc852`](https://github.com/Generous-Corp/pulp/commit/4ea76dc8529313ce10d57601138b0290028d64eb) | [`5e03317551`](https://github.com/Generous-Corp/pulp/commit/5e03317551f98d2fdefbff8b1985ae4c6c4b148b) |

At 09:42 UTC, [native acceptance](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/61) at [`32d0d9d257`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/32d0d9d257f12d2acb993c727d31ddb8aa71d838) and [optional Fusion guidance](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/67) at [`92e547628d`](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/92e547628d687bce7499e14725ec36488040fa5c) were drafts.

At the catalog merge, 52 preparation tests and 18 receipt checks passed. The local transcript `live-host-prep-e44c0c.log` is 8,886 bytes, SHA-256 `2fb3ae5257e0413deb48e5f471496644e1f94846cbdd99096761a4a445efcc57`. Its status is `prepared_only`. Live sign-in and exact-byte Logic, REAPER and Pro Tools verification remain open.

Both Pulp changes merged after the SDK was published. The callback-rate harness still needs results for one and four independent instances at 44.1, 48 and 96 kHz with 32, 64 and 128 frames. The private blocking-readback probe cannot establish A2 realtime support. The five-format package, signing, notarization, stapling, Gatekeeper verification, final review and publication remain open.

## Historical observations

The entries below preserve earlier test evidence. Use the merge table above for the updated disposition of those changes.

### 2026-12-27 execution-loop update — 08:57 UTC

PR58 was steward-merged at `2026-12-27T08:47:33Z` as merge commit `dbfeb380857d27deeea24c8d9f49a5d8a01f333e`; the merge has parents `47a0bde2b3bb04fab1422794edfd0f70976419b3` and the exact PR head `959bb49a12aa6b2abdca15fc1c0c21760527e39c`. The merged documentation is source evidence only. A post-merge validation on `dbfeb38` recorded 92 passes and two skips for `test_validate_v004`. The release checklist passed 3/3, the publication verifier 6/6, `compare-hosted-gpu` 28/28 and `check-gpu-rates` 56/56. The combined transcript `current-main-validation-dbfeb38.log` is 3,952 bytes with SHA-256 `dd82fcb4a0990290edeba1a57d4e4b71607ab28a20390ef808a64855bdec13c1`. These checks do not qualify an SDK, A2 realtime, package, host, signing or publication gate.

At 08:57 UTC, the [staging PR](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/59) was at exact head `9135b179bed342b9acb39cafac0f77eb98e676e6`, with all seven CI checks green and standing `verdict: APPROVE head:9135b179bed342b9acb39cafac0f77eb98e676e6`. Shipyard reported merge state CLEAN. Of 208 release tests, 204 passed and four were skipped. Transcript `pr59-9135-full-release-suite.log` is 33,929 bytes with SHA-256 `43874c2508bc2343a5ff3d5d8794cbc90c5ff3541e7a0ce4559c4f5d7b501aea`. Astra found no actionable findings on this exact head. The receipt `pr59-9135-astra-review.log` is 131 bytes with SHA-256 `849f4497c5dc952bf2f7c82fcfe4aa8420289e9bc8e69144affa3f44a048c66b`. The steward merged this head at 08:58:11 UTC. The merge verifies source only.

The official Pulp v1.316.0 SDK remains held. Its archive SHA-256 is `7c5a5f2c3a2ff05ebe037586f76ac967ba5624e168456e5e8f1df4ea12ca3fdc`. The whole-SDK inventory recorded 13 text matches outside the library files in `sdk-v1.3160-marker-a2-recheck.log` (SHA-256 `e04c366d746b7efe9fabb2e5f5d6165cc722ca358e51bde623269322004a562a`), and the exact symbol scan over 66 `libgpu`/`libpulp` archives found zero A2 matches in `sdk-v1.3160-exact-a2-symbols.log` (SHA-256 `5e1484cc03215286446ec600e917c653a4707ccdd57571136d2c5b80a1be7acb`). Do not build or publish from this SDK, and do not treat the private blocking-readback probe as A2 realtime support.

At 08:57 UTC, the [original Pulp draft](https://github.com/Generous-Corp/pulp/pull/14187) was at `5dba434eb22c6397e3243e25af561723eeaa7f22` with conflicts and a failed review verdict. The work split into independently owned changes. [Pulp PR 14326](https://github.com/Generous-Corp/pulp/pull/14326), [14324](https://github.com/Generous-Corp/pulp/pull/14324), [14330](https://github.com/Generous-Corp/pulp/pull/14330) and [14331](https://github.com/Generous-Corp/pulp/pull/14331) had merged. The [adapter identity check](https://github.com/Generous-Corp/pulp/pull/14328) and [callback-rate harness](https://github.com/Generous-Corp/pulp/pull/14338) both merged at 09:37:41 UTC. The M5 handoff at the time assigned parts 2 and 4 to the draft owner and later parts to M5.

## 2026-12-27 execution-loop update — 06:55 UTC

PR60 was steward-merged at `2026-12-27T06:47:36Z` as merge commit `9559eebbab96a598fcf7121f63927db9d7a1d355`; the merged head is verified on `origin/main`. Its matrix harness remains diagnostic CPU evidence and does not qualify GPU/A2 realtime or live-host gates.

PR61 was repaired at exact head `f9305a13018bbe0ffc7f6ab75f4aa853fa075a09` after the standing reviewer HOLD. The native acceptance workflow no longer exposes `T3K_CATALOG_CLIENT_ID` to the PR-controlled build and now extracts the SDK and inputs into fresh temporary roots persisted through `GITHUB_ENV`, avoiding stale `GITHUB_WORKSPACE/sdk` reuse. Local YAML, ShellCheck and actionlint checks pass. The focused ledger checklist rerun passed 3 tests in 12.976 seconds. Transcript `pr58-0655-checklist.log` is 102 bytes with SHA-256 `d1e1caccf57d1fea7733eb8d63073788e583fca548e64a5416fade07bb694963`. Official Pulp v1.316.0 archive evidence remains `197,144,200` bytes with SHA-256 `7c5a5f2c3a2ff05ebe037586f76ac967ba5624e168456e5e8f1df4ea12ca3fdc`. Setup rehearsal `tone61-0649-setup.log` is 1,196 bytes with SHA-256 `dbad9d064c4bdd8dcb20e673da42487b7319ef47a8ceb2065a8771ccb148eca8`; runner script is 8,225 bytes with SHA-256 `1a8f2912956cefaedaafa08597dc264235e6151b84a39230e47e2261502d5096`; governed configure/lease receipt is 3,714 bytes with SHA-256 `9b53839453a93ba93b048b0fe81e151e630fefeb1ca3d89ded773115b693abcc`. PR61 remains draft and unarmed while exact-head CI and Astra review settle. This workflow repair does not provide the missing A2 provider.

## 2026-12-27 execution-loop update — 06:50 UTC

PR59 exact head `64b49288deaa63cf36cfe789b67a028fd1002fde` now has all seven CI checks green, including native macOS acceptance, Linux, Windows and CodeQL. Standing `review-verdict` is pending and the PR is ready for reviewer/steward admission, still unarmed. Astra found no actionable findings at this exact head. No package, signature, notarization, live-host or publication gate is implied by CI green.

## 2026-12-27 execution-loop update — 06:45 UTC

The duplicate 06:41 PR59 ledger section was removed in commit `12e0405`. The focused checklist rerun passed 3 tests in 11.116 seconds. Transcript `checklist.log` is 102 bytes with SHA-256 `00acbcaafd2ae16001b37ec4322167b2730e74ae11ae93e410822a1c0e3ad6c3`. The ledger remains a documentation-only PR and all release claims stay gated.

## 2026-12-27 execution-loop update — 06:42 UTC

PR60 exact head `16461f1c2a995a169f6d50d7f1a1c72f6204c15a` has all seven CI checks green and is ready for standing review and steward admission, still unarmed. Astra approved the exact head with no actionable findings. Receipt `review.md` is 3,280 bytes with SHA-256 `d3814bbcbd4344e03288ba481fcb62a5952d04b3fa62aabeae3d33fb7b177023`. The harness remains CPU/diagnostic evidence only until the corrected SDK and live GPU matrix pass.

## 2026-12-27 execution-loop update — 06:40 UTC

PR61 exact head `0776b708804afecaf491d801743189a9d21d1927` has all seven CI checks green and an Astra APPROVE receipt with SHA-256 `a659155e757a655281850978ff242195c0f5cf76f3cc901565bafcccd547824d`. It is now ready for standing review and steward admission, still unarmed. This workflow update only points native acceptance at the official Pulp 1.316.0 archive. That SDK remains Vellum-corrected but lacks the A2 provider, so PR61 cannot authorize v0.0.4 publication.

## 2026-12-27 execution-loop update — 06:42 UTC

Astra reviewed PR59 exact head `64b49288deaa63cf36cfe789b67a028fd1002fde` and found no actionable findings. The receipt `review.log` is 10,090 bytes with SHA-256 `ff06d6620875edb5cad23dc970606c4da03f61092b96cc6f3160d8187c426e42`. Its exact staging test run passed 43 tests with one documented skip. The PR remains draft and unarmed until all required CI is green and the standing reviewer admits the exact head.

## 2026-12-27 execution-loop update — 06:41 UTC

PR59 advanced to exact head `64b49288deaa63cf36cfe789b67a028fd1002fde` with ICNS per-tag dimension checks. The cited source replay transcript `tone59-b4dc7d0-dimensions-suite.log` is 3,538 bytes, SHA-256 `08a5322a88c44ebbeaca7da4ef35140aaa56672620f8e76311d06eb302b9bb83`, and records 171 tests with four documented skips, but its `BASE` is predecessor `b4dc7d09cf4b406a932621f8e4e9805ca8476d69`, so it is historical predecessor evidence and does not prove the `64b4928` exact head. Independent grouped verification `tone59-0634-independent.json` declares the same predecessor head and tree and is diagnostic unsigned fixture evidence only. A real generated-resource replay `tone59-64b4928-structured.log` is 2,921 bytes, SHA-256 `a1791d3a3bdbdcc836e8263bf492ed03fc4024c98467b71bf83958b62074a805`; it stopped at the pre-existing missing AAX `ThirdPartyNotices.json` fixture and therefore is not a pass. CI and fresh Astra review for `64b4928` remain pending, and PR59 stays draft and unarmed.

## 2026-12-27 execution-loop update — 06:38 UTC

PR59 now has exact successor head `b4dc7d09cf4b406a932621f8e4e9805ca8476d69`, still draft and unarmed. The verified test receipt `tone59-0634-tests-receipt.json` is 5,537 bytes with SHA-256 `127143009751b9ae7850ffdf888056391a181f81dc381d97881e46dc0f61aa76` and records 177/177 source tests. The supplemental control manifest `tone59-0634-extended-tests.json` is 2,875 bytes with SHA-256 `4084425a7485988d84077fe0f6ba71a4ab27ad1ea2ce7cee7bc5ad92124f29b2` and records 324/324 controls, including the legacy ARGB replay. The combined native checklist transcript `tone59-0634-native-checklist.log` is 20,337 bytes with SHA-256 `5924fd18e4852c8d556f49654038e9d123be626bc112c7b9d2332b768eb17de8` and records 174/174 tests with zero skips. These are unsigned fixture-client staging controls only. CI and fresh Astra review for `b4dc7d0` remain pending.

## 2026-12-27 execution-loop update — 06:35 UTC

Astra reviewed PR59 exact head `f1d7e1c22c5e7201908c7ddb08051d45a64900d6` while its CI was settling. The receipt is `review.log`, 35,927 bytes, SHA-256 `b353441ce5f7760b4dd7ca8c04a544a7b2cb3a6b9d4d9b4a222f2f3bbee6414a`. It found two actionable icon gaps. Legacy ICNS chunks are allowlisted without payload validation, and PNG dimensions are not checked against each ICNS representation tag. The repair lane is adding per-tag dimensions and validated legacy encodings with proving tests. PR59 remains draft and held.

## 2026-12-27 execution-loop update — 06:34 UTC

PR59 advanced to exact head `f1d7e1c22c5e7201908c7ddb08051d45a64900d6` with the ICNS, notice-consistency, staged-executable binding and bounded PNG validation repairs. The isolated focused stage suite ran 44 tests with one documented native-BOM skip in 18.883 seconds. Transcript `stage-suite.log` is 8,000 bytes with SHA-256 `f6fb6dce0cce2f00dbf56a1d1cb2086d6c6453387fbcdefec17d756cc0970902`. Linux and static analysis are green, Windows is running and native macOS acceptance is queued. Fresh Astra exact-head review remains required after all checks settle. The PR stays draft and unarmed.

## 2026-12-27 execution-loop update — 06:31 UTC

The corrected ledger successor is `ea82cf1`, pushed as draft and unarmed. The Astra review receipt for the prior exact head is verified at 19,458 bytes with SHA-256 `873e75de5163b5cef91508fb53eee49dc803c3dfd330a810a76b5e5444ec8b4d`. It found and the successor fixed only the 0.461 versus 0.476-second transcript mismatch. Fresh CI and exact-head review are required for `ea82cf1`.

## 2026-12-27 execution-loop update — 06:30 UTC

Astra exact-head review of ledger commit `0b9e016bb79fdf2318ce96b70c880dac86beac93` found one documentation mismatch. The receipt transcript reports 42 tests in 0.476 seconds, so the ledger was corrected from 0.461 to 0.476 seconds. The review is recorded at `review.log` after its final hash is verified. No release-gate status changed.

## 2026-12-27 execution-loop update — 06:25 UTC

The live-host receipt verifier suite was rerun on the isolated verifier worktree. All 42 tests passed in 0.476 seconds. The transcript is `schema-suite.log`, 6,361 bytes, SHA-256 `1343a33eb0391385e071cdf56f6cbc1cc141417c6166a9f61f5059f923a5ead8`. This validates the fail-closed receipt schema only. It is not a live-host receipt and does not qualify any DAW or A2 runtime gate.

## 2026-12-27 execution-loop update — 06:24 UTC

Astra performed a fresh exact-commit review of PR59 head `e96ee5765033311cd58e98081e51215772713ea9`. The receipt is `review.log`, 45,700 bytes, SHA-256 `e55d01797fd71551f57a1e4b82f653eae8a72663cc6140430509f22d69c0675f`. It confirms three actionable findings: validate every recognized ICNS image member and reject malformed or unknown entries, require complete and JSON-consistent third-party license notices, and bind shipping markers to the staged executable bytes. A separate Astra pass also identified unbounded PNG decompression and that issue is included in the repair checklist. PR59 remains held and draft.

PR58 ledger successor `33618ca` records the SDK symbol scan, M3 host-readiness inventory and PR59 adversarial probe. Its CI was restarted by this evidence update and remains draft and unarmed.

## 2026-12-27 execution-loop update — 06:20 UTC

The repaired PR58 ledger successor is `df347c27c4a9f6adce97eeaf6402d95da7f26b54`, pushed as draft and unarmed. Its CI is running on Windows, Linux, macOS acceptance and CodeQL. The required source and review gates remain separate from this documentation update.

The official Pulp v1.316.0 archive still lacks the A2 provider. The exact symbol scan found only the WaveNet GPU family and no A2 realtime node surface. Receipt `sdk-v1.3160-a2-symbol-scan-0617.log` has SHA-256 `b3feaac7d55c3ed6b13b8b916b2574e2bca060e3b9b2432e2083bcc1710125d2`. This is a release dependency record and does not promote the private blocking-readback probe.

A fresh M3 host inventory found macOS 27.3.1 build 26C91 arm64 with Logic Pro 13.0.1 and REAPER 7.86 installed. Pro Tools and installed TONE3000 Native Preview bundles were absent, so this is host readiness only. Receipt `m3-host-inventory-0616.log` has SHA-256 `810a44cb97274a4fefebafac2a9cfabf8049625c4c1e945ab0a2cca6a84231bd`.

A fresh adversarial replay against PR59 head `e96ee5765033311cd58e98081e51215772713ea9` found twelve failures in four resource-validation classes. The successor must reject truncated non-empty `ThirdPartyNotices.txt`, missing JSON notice entries, malformed large ICNS PNG data despite valid small chunks, and unknown ICNS tags. The exact probe log has SHA-256 `9603ff20e0129544e708b2a3ed90721c6b581c16246ed6ad4c74765d899a7fd4`. PR59 remains held in draft while the repair agent implements these checks.

## 2026-12-27 execution-loop update — 06:15 UTC

Astra reviewed PR58 exact head `92d1c59176a95a84118b7d279782a84caf487b14` and returned HOLD. The receipt is `review.md`, 4,792 bytes, SHA-256 `d23e1e8f22c4d01f5d051c7a21fd39b178dc9efe9b1258059e0259c58fcc067a`. The repair corrects the evidence attribution and timestamps below. The PR60 matrix head is the verified 40-character object `16461f1c2a995a169f6d50d7f1a1c72f6204c15a` in every reference.

PR59 successor head `e96ee5765033311cd58e98081e51215772713ea9` is pushed and remains draft and unarmed. Its exact focused suite ran 171 tests in 71.345 seconds, with 167 passed and 4 skipped. The transcript is `focused-suite.log`, 3,486 bytes, SHA-256 `c7f161cf46e36a0d1ce21c0f367fc8d8232151ee1e875858713b0717b7a7549a`. Fresh Astra exact-head review is pending after CI.

## 2026-12-27 execution-loop update — 05:52 UTC

A separate small CI repair is open as draft PR61 at exact head `0776b708804afecaf491d801743189a9d21d1927`. It updates the native macOS acceptance workflow from the legacy Pulp 1.302.0 archive to the official Pulp 1.316.0 darwin-arm64 archive and its published SHA-256 `7c5a5f2c3a2ff05ebe037586f76ac967ba5624e168456e5e8f1df4ea12ca3fdc`. `git diff --check` passed. `actionlint` reports only the existing custom `tone3000-native-gate` label warning. This PR does not claim A2 realtime support and remains draft and unarmed pending CI and exact-head review.

## 2026-12-27 execution-loop update — 05:48 UTC

The independent fresh-eyes replay reproduced all five PR59 Astra findings in 28 separate invalid-input cases on the held head. The before-fix transcript is `tone59-0536-hold-regression.log`, SHA-256 `bc718dd9d7c0752b5a22dc18d9987534993778883b1d3683aa97f2d637319b25`. These cases are now the successor proving checklist.

## 2026-12-27 execution-loop update — 05:45 UTC

Astra reviewed PR59 exact head `2b18495aa22b74264166ef836d92fefc018c6d29` and returned HOLD. The exact receipt is `review.md`, SHA-256 `af5c380d8c9285a05b2a67fd0e46d1834fa3b4748e92a2c2a517dc9307e1047a`. The five actionable findings are being repaired in the staging lane. They require exact governed executable and report identity checks, preservation of payload identity through build-info enrichment, structural validation against governed notices and icons, an exact per-format bundle inventory, and strict build provenance fields for architecture, minimum OS and target. PR59 remains draft and unarmed.

A governed five-format build is still running in an isolated stage worktree. Its fixture catalog client means the resulting bytes remain preparation-only and cannot be signed or published. A registered-client rebuild is still required before release staging.

## 2026-12-27 execution-loop update — 05:38 UTC

The corrected PR59 head `2b18495aa22b74264166ef836d92fefc018c6d29` now passes 165/165 source assertions with zero skips plus 40/40 real metadata replays across all four actual Pulp SDK products. The combined receipt is `tone59-0536-tests-receipt.json`, 2,569 bytes, SHA-256 `0cf2e9b69de8dbd62d35339007ce560e386aba9942fb79654f3acb7d4a343971`. Native CI is still running. Fresh Astra exact-head review remains required because every earlier staging head is stale.

The local Pulp hydration worktree was merged with current `origin/main` for a private gate run after PR14324 landed. The remote PR14334 head remains unchanged and draft. I will not push that private merge unless a concrete review or CI failure requires it.

## 2026-12-27 execution-loop update — 05:36 UTC

Pulp PR14324 merged at `2026-12-27T05:24:38Z` as `2bd6e18f741b19645ceb0ae1199079b2427ee926`. This lands the A2 descriptor contract and unsupported-binding rejection. It is still source-contract evidence only. Pulp PR14334 is now behind the merged main branch at draft head `91609a5a6563dc94ff55d69e41a9dc2c7d1399d7`. Its hosted drift-fast proof remains green, but its review-verdict is pending. The branch is being merged with current main and is running the required Pulp gates before one repaired push.

PR59 advanced to exact head `2b18495aa22b74264166ef836d92fefc018c6d29` after the real metadata replay found a second validator gap. Platform and architecture now live in the shared control set, so both shipping-artifact and shipping-report manifests reject wrong values. The four focused suites passed with 38 stage tests and one skip, 94 validator tests and two skips, 30 SDK tests and one skip, and 3 checklist tests. Their exact log hashes are `65eab26eb9fe3d290ec6fb8a0ee583620cedbb4e7f5657f4a95c580a60f90333`, `1313d227782d25f46c9d49e6b7ed86cd58c4f74c7823b9cc51aec8df406d04d9`, `9cd6787975de55e97600c83f25c13747410ea201e6b180c7132041802ea6a0e4` and `a1e1b318d6b91ad91eebd0fc09263222c7f13dcbf2a54ab0bceac70147168aff`. CI is running and Astra exact-head review is pending.

## 2026-12-27 execution-loop update — 05:30 UTC

PR59 was repaired again at exact head `26f97742b1daa1ebe1555a56910fe6043bcb47a3` after real SDK metadata replay showed that shipping records use `platform=darwin` and `architectures=["arm64"]`. The repair now checks that shape, requires `ThirdPartyNotices.json` and `ThirdPartyNotices.txt` for every format, and requires `AppIcon.icns` for every format except AAX. Fresh exact-head suites passed. Stage 38 tests had one documented skip with log SHA-256 `34586771666eb3c48e8989f6498061017c2275d8a6f191685eab8ae0e63612ee`. The validator ran 94 tests with two documented skips and log SHA-256 `eb2495ef179857eadb38941afca0298e96f5aa7ba71c740e3a01d422105d4c04`. SDK verification ran 30 tests with one documented skip and log SHA-256 `c1cd1a691993d78a11633107848fccbeac7b0f832d893d4fc00bc72b0a0883ef`. The checklist ran 3 tests with SHA-256 `8b1f382024b1aaeee4b88b0cd1a591b5e70cee87c3d5380a1dfbb815fb21722c`. The four historical 05:36 suite hashes were superseded after exact-head replay and are not used as current evidence. CI restarted for this head. Astra exact-head review is pending.

PR60 exact head `16461f1c2a995a169f6d50d7f1a1c72f6204c15a` received Astra APPROVE with no actionable findings. The review receipt is `review.md`, 3,280 bytes, SHA-256 `d3814bbcbd4344e03288ba481fcb62a5952d04b3fa62aabeae3d33fb7b177023`. This approves the harness implementation only. The approved-SDK paced matrix, package, signing and live-host gates remain open.

The private AAX toolchain is now inventoried and integrity-checked for downstream staging. The archive is 354,457,015 bytes with SHA-256 `b7fe8004b2a87bf89b58039d90501ed44866c26add5f3f2432fe38240084eb56`. Its tar integrity check covered 12,662 members. The AAX validator is 2,614,704 bytes with SHA-256 `ed975233af9de13c069c7d1eba2ef9a5bf2991a653db87f21dd7a77d76203db3`. PACE DMG readiness is recorded separately. The receipt is `receipt.json`, 907 bytes, SHA-256 `ddc9ccf8c6a0b4560c726c4662a33d9cf1f857ed7c4e35cd76a984bc9a45b861`. Fusion remains optional and has not been used. This is toolchain readiness only.

A governed five-format build against the official Pulp 1.316.0 SDK and the private AAX toolchain is running in an isolated worktree. It is a prepared build attempt and does not qualify any package or release until the A2 SDK, staging, signing, notarization and live-host gates pass.

## 2026-12-27 execution-loop update — 05:22 UTC

The persistent loop rechecked all open TONE3000 PRs and the Pulp hydration lane. PR58 remains draft and unarmed at exact head `5fe130813a73fe0722292c366516027a37da4bf6`. PR59 remains draft and unarmed at `4ccef007d300f8d8e59c0d94decace8efdc9f224`. PR60 remains draft and unarmed at `16461f1c2a995a169f6d50d7f1a1c72f6204c15a`. Each is currently blocked only by draft state pending author-side review completion. No PR was armed, self-approved or self-merged.

Pulp PR14334 remains a draft hydration repair at `91609a5a6563dc94ff55d69e41a9dc2c7d1399d7`. Its hosted drift-fast job is green with 66 fetched checks and no failures. The receipt is `14324-91609a5a65-pr-drift-fast.log`, 261,731 bytes, SHA-256 `bd02f7e1cd5869d3ee90388737f435ba4540547a780f4e5bbbd1ef4034b562b3`. The queue route and standing review still need exact-head confirmation.

A fresh adversarial staging check against PR59 found that the current validator accepts AU bundles without the paired `ThirdPartyNotices` files or `AppIcon.icns`, and accepts a Linux/x86_64 shipping report for an arm64 Darwin release. The reproducer is `tone59-0516-resource-check.py`, with log SHA-256 `da7457775d61e59eb69dfd301fcca5664cb1441335af4a0f3a2077d5cdc5c633`. A small repair is being prepared to require those resources and match the platform record. The existing PR59 synthetic receipt remains 165 checks, 2,090 bytes, SHA-256 `3b360a780d86be86e352d4c23462f618fa2470178ae77cef751774b3948f445b`.

The official Pulp 1.316.0 SDK and Vellum 0.2.13 provenance remain valid. No A2 realtime qualification, five-format package, signing, notarization, stapling, Gatekeeper verification, live Logic, REAPER or Pro Tools receipt, or public v0.0.4 publication exists yet.

## 2026-12-27 reconciliation — observations from 04:25 through 05:10 UTC

The release loop advanced several independent gates. TONE PR54 merged at `2026-12-27T04:25:34Z` as `7a614f1a16a300d2d40575be2b1da3f0549080e3`, PR55 merged at `2026-12-27T04:25:56Z` as `27958de1dbfebe9570af7acfe12cda017b2de98f`, and PR56 merged at `2026-12-27T04:44:53Z` as `2b35fa95356d910b70cd915d42859ff612885d73`. PR56 head `86099c6507ab9b1e72c93296cd0e94bde33bcb0a` had standing-review approval and all required checks green before admission.

PR57 merged at `2026-12-27T04:54:49Z` as `5dfa7be9f133cf07f5fbfb6424f997adbe8e9e30`, carrying approved source head `f6c27c8d7a8e4127b00d4d65f902bd6a10588a8e`; native macOS acceptance and the other required checks were green before admission. The ledger update is draft PR58 at exact head `be6055f54529b24dd6d253e48111d3ba8bfe5627`, and the unsigned staging implementation is draft PR59 at `26fcca1e14e9551c5689442e58642a9f977fe266`. Both drafts remain unarmed and are awaiting exact-head review and CI.

The matrix implementation is draft PR60 at exact head `16461f1c2a995a169f6d50d7f1a1c72f6204c15a`, reviewed against base `27958de1dbfebe9570af7acfe12cda017b2de98f` and targeting newer merged main `2b35fa95356d910b70cd915d42859ff612885d73`. Its CPU diagnostic source is private head `f3247bb340bca4aeadae52ea57d8ad61f00a59d6`. The R2 28+54 result belongs to preceding commit `f5c5487818987beb97ebeebb63d001db5720147e` and is retained only as historical context. The authoritative R3 receipt passed 84 matrix tests on each of Python 3.9.6, 3.12.13 and 3.14.6, plus 143 clean release fixture tests with no skips. Its transcript is `clean-release-tests-r3.log`, 17,340 bytes, SHA-256 `6670a74ff22babd07dda143cb2742e7291cf60e65dc197c18d2430b1d9ec7498`; the evidence manifest is `matrix-receipt-r3.json`, SHA-256 `76c0ab684ae249ec3681e9f22a88964a7f1691cc9345050869201961a09f3317`. The unpaced CPU diagnostic used held SDK 1.309.0. This is CPU/diagnostic evidence only.

The historical stage PR tests passed 36 tests with one platform skip, 94 validator tests with two skips, 29 SDK tests with one skip and three checklist tests. The exact transcripts are recorded in PR59. Pulp v1.316.0 workflow `52049985739` completed successfully, and the official release published at `2026-12-27T04:59:48Z`. Its darwin-arm64 SDK asset is 197,144,200 bytes with SHA-256 `7c5a5f2c3a2ff05ebe037586f76ac967ba5624e168456e5e8f1df4ea12ca3fdc`; the independent library scan checked 117 `.a`, `.dylib`, `.o` and `.so` members with no forbidden markers, receipt `sdk-v1.316.0-library-scan.log`, 209 bytes, SHA-256 `1e009fee07329eb0d91665226de88f9bdaacbd953549febec133564cc679942a`. Clean product main `5dfa7be9f133cf07f5fbfb6424f997adbe8e9e30` and Pulp tag `8901153de77a1ccf6147fc9acc21c53150859517` also passed the release SDK preflight. Its receipt is `sdk-preflight.log`, 523 bytes, SHA-256 `46894351992f5fc6473c28dfc7fa61ac6fee62196f0ceccafa0cc7c5f9fdab2e`. Current Pulp state is PR14326 merged at `e1085d0c9e4f9a8781c0c784c432f835626cc46e`, PR14324 still open at `ac1f68d58f79586ab2c2b321307440ce516abaf1`, with the hydration push pending. Pulp v1.316.0 is Vellum-corrected, but its public SDK does not include the A2 provider. This establishes SDK archive, provenance and marker evidence only. The archive does not qualify A2 realtime, package, live hosts, signing, notarization or publication. M5s currently has private A2 Dawn head `f5338827e3c55f244d32e6b3aa6e803010fcd25d` with 4,391 passing assertions in the blocking probe. This remains private provider evidence and does not establish A2 realtime support.

## 2026-12-27 reconciliation — matrix and merged-main receipts through 05:01 UTC

Draft PR60 is open and unarmed at exact head `16461f1c2a995a169f6d50d7f1a1c72f6204c15a`, reviewed against base `27958de1dbfebe9570af7acfe12cda017b2de98f` and targeting merged-main `2b35fa95356d910b70cd915d42859ff612885d73`. The underlying CPU diagnostic source is `f3247bb340bca4aeadae52ea57d8ad61f00a59d6`. Astra approved the full diff. Python 3.9.6, 3.12.13 and 3.14.6 each passed 84 matrix tests, the clean release suite passed 143 tests without skips, and the unpaced CPU diagnostic matched 36 of 36 lane pairs across the nine required rate and buffer cells. The evidence manifest is `matrix-receipt-r3.json`, 9,603 bytes, SHA-256 `76c0ab684ae249ec3681e9f22a88964a7f1691cc9345050869201961a09f3317`. A separate 48 kHz held-SDK overload run was rejected for missed deadlines. This is diagnostic CPU evidence and does not qualify the corrected SDK, GPU realtime, A2 or live hosts.

PR56 is now merged as `2b35fa95356d910b70cd915d42859ff612885d73`. On merged main, `test_live_receipt_schema.py` passed 19 tests and `test_v004_checklist.py` passed 3 tests. Their transcripts are `t3k-ledger-schema-0451.log` (SHA-256 `ee3fea9cad4104c8e872ddbef1ca170f599bab5c14727c4e734b3343aafb0298`) and `t3k-ledger-check-0451.log` (SHA-256 `202f9652e96d36770dc35df73d56283d3c5c2ed88affc64e1d54168e6acdcc53`). `test_verify_sdk_v004.py` passed 30 tests with one documented skip, transcript `t3k-ledger-sdk-0451.log`, SHA-256 `59f6657255dfb3d398fe95e36e9c0204dff62164db118ddca2dfd4bc68a43aae`. PR58 and PR59 remain draft while their CI and exact-head reviews complete.

## 2026-12-27 at 04:19 UTC

M5s received the reviewed provider and consumer bundles and their evidence. All seven file hashes matched. The first Part 4 bundle still required four private commits missing on M5s. A replacement containing those commits passed `git bundle verify` on M5s at the same reviewed head. Import and integration remain unconfirmed.

| Transfer | Bytes | SHA-256 |
|---|---:|---|
| Part 4 replacement bundle | 128,999 | `008d9700bc244dcffb9d9a54baf51c12030f5ef2b902771227ce107c39e5ba95` |
| M5s verification | 451 | `03adf47c037d1880e030b10f4309932ec6fc847dd985a91ec0a6e167daff24c7` |

## 2026-12-27 at 04:18 UTC

**Part 4.** Astra gave advisory approval to the integrated change at `8e3dd9f369646eff5eac267ffb9d2db31cb1989b` against `6bb1408039343d105fe51cb6f634ffc4b3cdbc51`. Preparation now checks provider identity and its lifetime token. Rollback avoids consulting a stale provider. This clears the earlier ownership finding. Pre-push gates were pending at the time of the receipt.

- M3 passed 4,524 assertions in 22 A2 cases per seed for seeds 11, 37 and 823, plus 422 lifetime and rollback assertions. Five negative controls failed as intended. Restoring the code reproduced the original executable hash.
- The GPU audio group passed 90,258 assertions across 207 cases. One convolver test required a build with the GPU disabled and skipped. Seven physical CTests passed, including WaveNet qualification. These results cover CPU A2 and existing GPU regressions. Realtime A2 is still unverified.

**Private consumer draft.** Astra approved the second revision at `37c38f048e42d8d88200cb713d3010579128db42` against [TONE3000 main](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/da104b00690e18766ed66da6386883024a14f1e4). Tree `670f3abf8b8e8525c4a5f426995ea81c335f021e` keeps the test opt-in. With diagnostic SDK 1.305.2 it exercised 2,646 callbacks over 44.1/48/96 kHz and 32/64/128 frames, passed 132 eligibility checks and rejected nine mutations. The product still has no A2 activation through this draft. Production calibration, integrated timing and the one/four-instance release matrix remain open.

**SDK.** The Darwin arm64 CI archive passed the diagnostic scan across 117 native libraries. Supplemental checks resolved all 15 symbol checks left open by the scanner. The [Pulp 1.316.0 release workflow](https://github.com/Generous-Corp/pulp/actions/runs/52049985739) was still running at the last check. Verify the official SDK and published checksums independently. The CI archive cannot be used for publication.

| Evidence | Bytes | SHA-256 |
|---|---:|---|
| Initial Part 4 transfer | 42,033 | `47f51f66ab0ff4fb11a9cdea09b6e9a34dff1ee4933e76bfdf24b709d452dafc` |
| Part 4 runtime receipt | 10,554 | `85b99f77aa020c5aa590d570c3708ec9238c4124520f5eb2a5870c31ff4c50e4` |
| Integrated Astra review | 1,333 | `708ee79c43c4307de20499d5617db35611ecc8f5893801a0bec7d5bf87e60092` |
| M3 GPU audio test executable | 14,098,424 | `148668f9b10add90367d1f1b557b6a476989559dca3f52c8a5415e15992ec4fb` |
| Consumer draft bundle | 6,449 | `e04670830a812f09a0a7b09037349dc6eb4b02a5a8242ed9e8d83bcd1ad45690` |
| Consumer draft receipt | 8,435 | `03f794cbfbeb972e20f3dd12c7b3167f2e391652f91cb00187b59bd9b8d962f3` |
| Consumer Astra review | 1,207 | `77e33b4dac742497ddeccb19f532bac770047256a095ce30c5c8768e95060d57` |
| Diagnostic Darwin arm64 tarball | 197,144,200 | `7c5a5f2c3a2ff05ebe037586f76ac967ba5624e168456e5e8f1df4ea12ca3fdc` |
| Diagnostic SDK inspection | 13,255 | `5382d41c27678d7ace29c64b0238829e8a4cd5fc76b29724583d0682abe64796` |

## 2026-12-27 at 04:05 UTC

**Part 4 on hold.** Astra reviewed the full 11-file change at `0b4061ed94a9a9aaa17b4e72ae21b7dda809b479` against `6bb1408039343d105fe51cb6f634ffc4b3cdbc51`. The earlier approval covered only the rollback and history repair. Astra found a P2 ownership bug. An unprepared CPU A2 program can accept a replacement provider constructed at the same address as the original.

The repair agent is adding a provider lifetime token check and a reconstruction test that must reject the stale program, verify immediate rollback and accept a fresh program. The TONE3000 consumer draft review is paused with no edits. Realtime A2 remains unverified.

The integrated Astra transcript is 143,140 bytes with SHA-256 `8ea4d66b819571f09dcfa7c314243a97f6da6aeec24a05ac7c76188d8d0f63fa`.

## 2026-12-27 at 04:03 UTC

[TONE3000 PR 57](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/57) was marked ready for review at [the repaired lifecycle test](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/f6c27c8d7a8e4127b00d4d65f902bd6a10588a8e). All six non-macOS checks passed. [Native macOS acceptance](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52053608845/job/160950167444) was queued and the standing `review-verdict` was pending.

The [Pulp 1.316.0 workflow](https://github.com/Generous-Corp/pulp/actions/runs/52049985739) listed Darwin arm64 and x64 SDK artifacts for diagnostics only. GitHub reported 196,005,676 bytes and SHA-256 `bb6c11b1f0b20f0b4d6e5293524b92b9942c3e5a58949feddec3d0f91c121a0e` for the arm64 CI ZIP. Verify the official SDK tarball independently against the published `SHA256SUMS` and run the marker scan before use. A2 still requires a later SDK.

## 2026-12-27 at 04:00 UTC

**M5s transfer.** All three original bundle hashes matched on M5s. Git could not verify the larger Part 4 bundle there because the checkout lacked `dedcd11fa7e05d6ccbde1001b6001eee5dc00329`, `94e2373b315ae3886fb827c943141da7ded48719`, `ab69723b6d87cda516adb36e575e84182cea3b61`, `6bb1408039343d105fe51cb6f634ffc4b3cdbc51`. The dispatcher bundle required `94556dfa168ba47d966b7223a316b77434b6632f`, also missing.

The replacement bundles include the missing commits. They exclude the history of [the M5s main revision](https://github.com/Generous-Corp/pulp/commit/ba366e984e2a51e2bc2c992f472a24629b78f400) and preserve both source heads below. Part 4 contains 24 commits and the dispatcher contains 48. M5s verified both bundle and inventory hashes. The bundles passed `git bundle verify` with 2 and 8 public prerequisites respectively. Verification made no changes to Git refs. Coordinator import and integration remain unconfirmed.

| Evidence | Bytes | SHA-256 |
|---|---:|---|
| Original Part 4 transfer | 41,096 | `b85d788f6b09b40c355d262a65251df00f3b28d3305855f57c8f0a5430792b97` |
| Replacement Part 4 transfer | 126,391 | `7f5ee0e882b7e407694aa8908f1ebb4dbd598176e50e50ebd1ed2b0ea70b1765` |
| Replacement dispatcher transfer | 264,692 | `52b82f093ce4fd1c62e3338b6ca6eaca014d2e8bebb3041f5b40f792adc596d5` |
| Part 4 commit inventory | 1,888 | `49ba1e284c7e4817f4e2eb98a6479d36d87bcddd7735c0e626edd50a0e74071c` |
| Dispatcher commit inventory | 3,194 | `b0e6b295dd6b70bd70db61d7dcdb4b96d6056bb36b04fb1fe3f53d9c9a6a595d` |
| M5s verification | 1,169 | `793334effa1526c6ce4da5c1f0877e6ca77458b5a43149c1b9b1be9807d59d9d` |

## 2026-12-27 at 03:58 UTC

[Pulp PR 14326](https://github.com/Generous-Corp/pulp/pull/14326) was marked ready for review at [the A2 reference commit](https://github.com/Generous-Corp/pulp/commit/9efb4749f9acfbc1377b2225f6e5d2f31f432c0c). The [macOS](https://github.com/Generous-Corp/pulp/actions/runs/52046273144/job/160926759373), [Linux](https://github.com/Generous-Corp/pulp/actions/runs/52046273144/job/160945046916) and [Windows](https://github.com/Generous-Corp/pulp/actions/runs/52046273144/job/160945046932) checks passed. The standing reviewer’s `review-verdict` was still pending. The [Pulp 1.316.0 Darwin arm64 build](https://github.com/Generous-Corp/pulp/actions/runs/52049985739/job/160938587113) was in progress at the last SDK check. No official archive or checksum was available.

Private Part 4 successor `0b4061ed94a9a9aaa17b4e72ae21b7dda809b479` corrected the Lite boundary and added rollback and two-slot history tests for Lite and Full. Astra cleared the repair against the held head. A separate review of the integrated CPU path was pending.

- The governed M3 Release build passed 4,256 assertions in 21 A2 cases per seed for seeds 11, 37 and 823. The GPU audio group passed 89,990 assertions across 206 cases. One convolver case skipped because the GPU provider was enabled.
- Seven physical CTests passed, including WaveNet history and qualification. These results cover this integrated commit. Part 2 still needs its own exact-source receipts.
- Breaking rollback and history independently made each regression fail. Restoring the implementation passed all 154 assertions in each control. These are CPU provider and integration diagnostics. Realtime A2 and the shipping matrix remain unverified.

Astra gave advisory approval to dispatcher `ebac3585456c76fe1e81c25a8af51cb190daf4b6`. The transfer to M5s included the reviewed bundle. The returned consumer package is a draft with synthetic records that cannot enable GPU playback.

| Evidence | Bytes | SHA-256 |
|---|---:|---|
| Part 4 repair relative to the held head | 2,163 | `d4192a785341b22dfdd84bf51ba58a65e5132b47ede5bd707050e81f8d7e3906` |
| Part 4 advisory review | 1,820 | `36268a6e72abca097d3c3d1933ca85b38771ffc3daba261d2b66f1c3d016b1a0` |
| M3 test transcript | 3,947 | `40b6eb7c1c1a3c15ad56b2970af7d18214e7a6b5696c1fdbf145aea304b4e3d1` |
| M3 test log and executable digests | 2,366 | `cbda2d2f682d177335b030ed2e901959e1ecbd3212f4eae9be8c30e17694d2f7` |
| M3 regression controls | 3,103 | `1877760069272b62e0e4770dc448d2beaf5e638a35fb18c0aed15ef4044589a6` |
| Original dispatcher transfer | 64,008 | `25ae3c5bc33c6e28b954d7b66691e44d3478d4f96eafaa04e17bbc18544c3ff4` |
| M5s draft consumer package | 6,220 | `f28bcdeb14fe10a5af58e7a55c3c433023c70388a8439ee96f1420d7492c54ee` |

## 2026-12-27 at 03:55 UTC

The TONE3000 native macOS acceptance jobs for [PR 54](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52045106794/job/160922736057), [PR 55](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52047300354/job/160929833748), [PR 56](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52047852257/job/160931597247) and [PR 57](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52050382720/job/160939781663) were queued at the last check. Both M3 macOS guest slots were running older Vellum jobs. M3’s runner was healthy. Neither M5 nor M5s had a `tone3000-native-gate` lane.

[Pulp PR 14324](https://github.com/Generous-Corp/pulp/pull/14324) entered the merge queue at [the reviewed program descriptor](https://github.com/Generous-Corp/pulp/commit/ac1f68d58f79586ab2c2b321307440ce516abaf1). The [build run](https://github.com/Generous-Corp/pulp/actions/runs/52046273144) for [Pulp PR 14326](https://github.com/Generous-Corp/pulp/pull/14326) succeeded at [the A2 reference commit](https://github.com/Generous-Corp/pulp/commit/9efb4749f9acfbc1377b2225f6e5d2f31f432c0c). Neither change establishes realtime A2 support.

**SDK delivery.** At 03:50 UTC the [Darwin arm64 job](https://github.com/Generous-Corp/pulp/actions/runs/52049985739/job/160938587113) for [Pulp 1.316.0](https://github.com/Generous-Corp/pulp/commit/8901153de77a1ccf6147fc9acc21c53150859517) was compiling. M5s owns delivery. Verify the official archive and `SHA256SUMS` when available. This version includes the editor repair. A later SDK must include the A2 provider and calibrated admission.

The [Vellum 0.2.13 archive](https://github.com/Generous-Corp/vellum/releases/download/v0.2.13/vellum-sdk-0.2.13-darwin-arm64.tar.gz) matched [its pinned source](https://github.com/Generous-Corp/vellum/commit/b3a316e926cab262e3c41890e8393b795f0bad4d). The shared macOS Skia ZIP has SHA-256 `e9ea44a53827884fea838ff6603e6a7203b4c9002855f5729f99d3b9fbbc92dc`. The renderer lock has SHA-256 `213dce0e4e9324ac16adbe50419d6a4d6377ab78e4f5d8d0c1724882d85091a4`. The scan found zero forbidden markers across 27 native files. The tagged scanner could not check five symbols on a forwarding library. Independent symbol, load and byte inspection passed. All 30 SDK fixture tests and eight staging controls passed.

**Astra reviews of private Pulp commits**

- **Part 2, HOLD.** Shared I/O commit `6bb1408039343d105fe51cb6f634ffc4b3cdbc51` needs the physical history and qualification tests on that exact source. Record the binary identity, warm reuse, fresh history and position reset, zero audio transfers before and after reset, and retirement after a failed reset.
- **Part 4, HOLD.** CPU provider commit `5f02a92db852bdd0dac0ffc0d8f889af6f151867` used the wrong Lite test boundary. Lite must accept 65,521 frames and reject 65,522. Full must accept 32,563 and reject 32,564. Tests must also prove two successful submissions across distinct slots of one arena with correct history, and immediate rollback and reuse of a second provider while the first still has accepted work. A successor requires a governed build, passing regressions and fresh review.
- **Dispatcher, advisory approval.** Astra cleared the repair at `ebac3585456c76fe1e81c25a8af51cb190daf4b6`. M5s still owns deadline and calibration integration. TONE3000 must pass callback timing for each 128-frame model block.

The hosted VST3 CPU test at private source `6aa5053319abdbcf064994a113e017173ba67b06` passed on M3 with SDK 1.302.0. It verified four-instance isolation at 48 kHz and 128 frames, destruction of slot 2 with uninterrupted slots 1, 3 and 4, 44.1 kHz latency of 29 samples and 96 kHz latency of 76 samples. The separate CLAP portion verified state restoration. This remains CPU-only diagnostic evidence.

The required 44.1/48/96 kHz one/four-instance 32/64/128-frame matrix, clean five-format build, signing, notarization, stapling, Gatekeeper checks, live Logic, REAPER and Pro Tools receipts on the exact shipping bytes, final review and publication remain open. Larger buffers and comparative performance work follow v0.0.4.

| Evidence | Bytes | SHA-256 |
|---|---:|---|
| Pulp PR 14326 build result | 436 | `fab466a0e02bdd39e3a6a58de28b6b05825d0b8adafd275484b513485030ad60` |
| Pulp 1.316.0 delivery check | 1,906 | `1894c918b31000c1f8901d850277bf5d5f584756cc77763d1b705ba926ba9af5` |
| Pulp and Vellum input verification | 6,201 | `a7d939477112a85ff6f63eddcfacf6dbf04f5efa3020b2e9adb412002f659fff` |
| Vellum archive | 75,520,545 | `9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98` |
| Vellum inspection | 6,103 | `58f57356e5d6b0a00e8c4ecb72f288c0ebcda79e5f98576c3ee043eacecebe35` |
| Part 2 hold | 2,395 | `784ccdf8095415ccb851885d7d904ed2c0728f87fd82af03ea2c58c342967e97` |
| Held private Part 4 bundle | 42,075 | `f2c15dd75964efbc9a882d80e6bb018f7a1e33df412a3997df6feb27e2c1a665` |
| Part 4 hold | 2,301 | `72e00edd9d322894c3e694a5493ddffb661c5a78ff31e25c12540dfc3626b1bb` |
| Dispatcher advisory review | 1,345 | `5bf0a754bca8f881409d947b5579ae5038b311dd31cffadc2ad44f68435e5935` |
| M3 hosted CPU receipt | 4,507 | `4e0e822192c0546acdd10c2592a9c23fd2f23b417b6fbcd88e3941770e1db208` |

## 2026-12-27 at 03:41 UTC

[Pulp 1.316.0](https://github.com/Generous-Corp/pulp/commit/8901153de77a1ccf6147fc9acc21c53150859517) contains the reload fix. The [Darwin arm64 SDK job](https://github.com/Generous-Corp/pulp/actions/runs/52049985739/job/160938587113) was queued at 03:31 UTC. The [Vellum 0.2.13 archive](https://github.com/Generous-Corp/vellum/releases/download/v0.2.13/vellum-sdk-0.2.13-darwin-arm64.tar.gz) matched the lock at [its source revision](https://github.com/Generous-Corp/vellum/commit/b3a316e926cab262e3c41890e8393b795f0bad4d). The scan found no forbidden markers among 27 native files. The forwarding library was checked separately. Verify the Pulp archive independently when published. A later SDK must include the A2 provider and calibration before v0.0.4 ships.

- [Pulp PR 14324](https://github.com/Generous-Corp/pulp/pull/14324) entered the merge queue at the [reviewed commit](https://github.com/Generous-Corp/pulp/commit/ac1f68d58f79586ab2c2b321307440ce516abaf1). [PR 14326](https://github.com/Generous-Corp/pulp/pull/14326) and [PR 14279](https://github.com/Generous-Corp/pulp/pull/14279) await checks. Neither draft is armed.
- At private reset head `867dd6ad4ba4d3e353ac95ded63b358edb9f6a34`, Astra confirmed the single reset budget. The previous implementation failed the timeout control. Three M3 probes returned worst error 1.31132e-07, bit-exact reset and wrap, zero copies in the measured stream and completed retirement. Four CTests passed.
- At private dispatcher head `ebac3585456c76fe1e81c25a8af51cb190daf4b6`, M3 passed 3,554 transport, 637 A2 session, 1,550 model-factory and 2,240 node assertions per seed for seeds 11, 37 and 823. The factory assertion count changed with the new loss tests. The earlier Astra verdict covers only its predecessor. The dispatcher still needs M5s deadline and calibration integration.
- [TONE3000 PR 57](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/57) is a draft. Its [first head](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/5fa7c052da4ec557a604e55572289d867a9222fb) passed M3 with Pulp 1.302.0. A second review requested isolated references and a control with identical settings and different input histories. The separate VST3 test at private `6aa5053319abdbcf064994a113e017173ba67b06` passed on M3 at 48 kHz and 128 frames with SDK 1.302.0. After destroying the second slot, the other three matched their uninterrupted CPU references for 32 more blocks. All 13 reported file hashes matched. These diagnostics do not qualify realtime GPU playback or live DAWs.

The required 44.1, 48 and 96 kHz, 32/64/128-frame one- and four-instance runs, live Logic, REAPER and Pro Tools verification, signing and publication remain open. Larger buffers, comparative benchmarks and performance tuning follow v0.0.4.

| Evidence | Bytes | SHA-256 |
|---|---:|---|
| Vellum 0.2.13 Darwin arm64 archive | 75,520,545 | `9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98` |
| Vellum file inspection | 6,103 | `58f57356e5d6b0a00e8c4ecb72f288c0ebcda79e5f98576c3ee043eacecebe35` |
| Reset timeout negative control | 75 | `beceab3e98ee1fc1bfe671286752fedc64df36dbd26f82100d554263407f19fe` |
| Each of three M3 reset probes | 164 | `8525943e8037d79b29f9ce97ee9ae91bdbe13997ba3ac9e47967968b5c8347a8` |
| Reset CTests | 767 | `26f720d498366fb888e9581e6a6169bbee1c343395cc15132eefa51a685009a2` |
| Dispatcher test results | 3,752 | `756b6899df3875b94c33fc685c1555095a8346b16474bbe92381cd207a93ce2d` |
| Dispatcher source bundle | 64,008 | `25ae3c5bc33c6e28b954d7b66691e44d3478d4f96eafaa04e17bbc18544c3ff4` |
| VST3 and CLAP hosted CPU receipt | 4,507 | `4e0e822192c0546acdd10c2592a9c23fd2f23b417b6fbcd88e3941770e1db208` |

## 2026-12-27 at 03:13 UTC

[TONE3000 v0.0.3](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/tag/v0.0.3) is still public. At this 03:13 UTC reconciliation, the SDK with [the editor and watcher fixes](https://github.com/Generous-Corp/pulp/pull/14322) was reported in the merge queue. That was a queue snapshot, not proof of completion. GitHub later records PR 14322 as merged at `2026-12-27T03:20:10Z` with merge commit `8901153de77a1ccf6147fc9acc21c53150859517`. The API receipt is `pr14322-merge-api.json`, 17,933 bytes, SHA-256 `995745b7a1efeaf0a569f7426c6325d374d4dc228fb707bece40782356ecd055`. M5s owns SDK publication. It will take a later SDK to include the full A2 provider. For this release, A2 GPU selection requires calibration for the measured Mac model, GPU, macOS build, Pulp and Dawn versions. Use CPU if any required evidence is missing or stale.

- [Pulp PR 14279](https://github.com/Generous-Corp/pulp/pull/14279) now carries [the reviewed repair](https://github.com/Generous-Corp/pulp/commit/47facfe116c4621292d06eddaec0e6a16ea6272f). The [repair note](https://github.com/Generous-Corp/pulp/pull/14279#issuecomment-8110572629) records the red and green external Vellum regression. Local gates exited zero with 32 checks deferred. [PR 14324](https://github.com/Generous-Corp/pulp/pull/14324) and [PR 14326](https://github.com/Generous-Corp/pulp/pull/14326) still needed macOS checks at reconciliation.
- [TONE3000 PR 54](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/54), [PR 55](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/55) and [PR 56](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/56) are unarmed drafts awaiting native macOS CI. Astra reviewed the [SDK preflight](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/2d2c20ec3d8e5a86e7b003480bfcb6f1eff97e20) and [host evidence schema](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/c681158e369e6e8cedc54be29e8244294a38a3fb). Their local suites passed 143 and 123 tests respectively. Live host receipts remain outstanding.
- Private M3 dispatcher commit `44d68e084aa0589115a1f98d1f7961195c0450e3` passed 637 assertions in five A2 session cases, 1,524 in seven factory cases and 2,133 in 33 node cases at each of seeds 11, 37 and 823. The cases include backend revocation and corrupted streams through both interfaces. The two physical adapter flags were enabled. Astra re-review and M5s deadline and calibration work remain open. These are correctness results only.
- Private reset test head `db29b4d8f955050958cb2a0ad176251bbe5fc2d1` adds late, cancelled and failed callback tests. M5 integrated it into shared I/O at `94e2373b315ae3886fb827c943141da7ded48719` and the A2 CPU program at `4473bf67c2dbd9df0c1acd84a79d6e6b7f3f7791`. Exact validation is in progress. A separate M5 concurrency rerun at the earlier part 2 head failed its overlap minimum with 25 observed reset overlaps out of 1,000 required. Keep the original threshold.
- The repaired headless test at `a025663aa24abc4de7fa6f17c0b41a922ea769c9` matched direct and restored output on four hosts. It observed release of instance two, uninterrupted audio on the other three and release of all four models before recreation. This used the held 1.309.0 SDK for CPU diagnostics. The separate VST3 worker acknowledged the hosted test.
- At private `9fab7b1004362b4b1c79b4d42b2fdb6de5216dc3`, the M3 restore diagnostic on held 1.309.0 failed all 18 cells. The 44.1 kHz, 32-frame run timed out. The other 17 reported simultaneous delivery misses. Contention was present. A rerun with governed capacity and the final SDK is required. Keep the nine 32/64/128-frame combinations mandatory. The 256/512/1024-frame extension and comparative performance work follow v0.0.4.

| Evidence | Bytes | SHA-256 |
|---|---:|---|
| Pulp provenance gates | 47,169 | `98eaa5fd9ee7b71e14fdbebe18dbe24f3b0ca69da0a68b506ef6374a2eec8e74` |
| SDK preflight tests | 17,349 | `8fa823181fd57246a35ec8aca9560068c57262bddf1184f01dae3efdcd1a608d` |
| Host schema tests | 15,431 | `61917ca00eba4306777f86b4d9de05ea12d9dfbc74571b06af31df20ddcef991` |
| M3 dispatcher build and tests | 3,235 | `0c207a5d2b73beb12b11c4d72d2c73e2120dabe88939cbbc9cdace0885997c6f` |
| M3 dispatcher bundle | 26,472 | `ff83601b8fb485947486450a98bf08bb84dc7bdbf0c906a232a51c50105b68d1` |
| Four-instance CPU diagnostic executable | 4,457,544 | `93cb794e553ade2ad863580b0401df349ed96cca0b9e4903417b297745aed019` |
| Four-instance CPU transcript | 281 | `cada8824803d317b3639b91ee314703d09a211747c991ba74770050c8acb2365` |
| Failed M3 restore diagnostic | 51,812 | `cddb505d2fe3f725d2228b21e125e4ef4724a94a9fe79b4f27c1e108e7ddc1d8` |

## 2026-12-27 at 02:48 UTC

[v0.0.3](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/tag/v0.0.3) remains the latest public release. The current main branch includes auth and eligibility repairs. A2 still selects CPU. No v0.0.4 installer is approved.

- [TONE3000 PR 54](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/54) is an unarmed draft. [The reviewed head](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/5f35183b701e2bdc245eaacb528c4543c0d39cd7) excludes Pulp 1.315.0 and its digest. Eight evidence records matched. Astra cleared the full diff. The 112 release tests passed without skips. Six checks passed and [native macOS](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52045106794/job/160922736057) was queued. [Pulp 1.316.0](https://github.com/Generous-Corp/pulp/pull/14322) is the prospective editor SDK. It still needs an official archive and independent scan. M5s owns delivery, including the later SDK with A2.
- [Pulp PR 14326](https://github.com/Generous-Corp/pulp/pull/14326) carries [the private CPU reference and shader preparation](https://github.com/Generous-Corp/pulp/commit/9efb4749f9acfbc1377b2225f6e5d2f31f432c0c). [Pulp PR 14324](https://github.com/Generous-Corp/pulp/pull/14324) carries [the program descriptor](https://github.com/Generous-Corp/pulp/commit/ac1f68d58f79586ab2c2b321307440ce516abaf1). Both are draft, unarmed and Astra reviewed. Both gate runs exited zero with 30 checks deferred. Neither exposes GPU playback.
- The reset test failed at `reset_queue_completion` before the fix. Local commit `a1268615c15122541ba6400606537b72667d3a1c` passed three M3 runs and four CTests. The immediate release probe reported worst error 1.31132e-07, bit-exact reset and position wrap, and no copies during streaming. Shared I/O part 2 and the CPU provider need integration with this change. The queue fence is on the control thread.
- Private dispatcher `94556dfa168ba47d966b7223a316b77434b6632f` passed 297 assertions in five session cases, 516 in seven factory cases and 2,119 in 32 node cases for each of seeds 11, 37 and 823. Astra held it for identity revocation after failed quiescence and device loss, negative controls through both interfaces, and missing calibrated admission. M5 owns the first three repairs. M5s owns the last, including shared deadlines for coalesced quanta. The Apple M3 Ultra reports vendor 4203 and device ID 0. M5s is checking this identity against the native runtime.
- The M3 functional restore diagnostic at `ef2b093316a748fedbf8ed3f4a30983b9543d3c5` on held SDK 1.309.0 passed 12 of 18 cases, including all nine 32/64/128-frame cases. Both routes missed delivery at 44.1 kHz with 256/512/1024, 48 kHz with 512/1024, and 96 kHz with 1024. The M5 run also saw double misses. Settled counters and fresh release-byte runs remain necessary. This diagnostic does not qualify realtime A2 or independent instances. Comparative performance work follows v0.0.4.
- [Pulp PR 14279](https://github.com/Generous-Corp/pulp/pull/14279) has a local repair at `47facfe116c4621292d06eddaec0e6a16ea6272f`. The external Vellum regression returned 9.8.7 before repair and an empty value after. Astra cleared the change. TONE preflight passed 141 tests and rejected the official 1.315.0 archive. Staging passed 177 tests and synthetic five-format packaging. Further SDK checks, real package signing without Fusion, notarization, Gatekeeper, exact Logic, REAPER and Pro Tools receipts, final Astra review and publication remain open.

| Record | Bytes | SHA-256 |
|---|---:|---|
| M3 CPU reference gates | 46,897 | `65b1e1ee95200382dca25a83dbc2eef31481664c6f8485910bdc7f7ff784d5a4` |
| M3 reset failing control | 72 | `9b7b46264a38ff437fac3a6b12f389333d841f5f08473e7f199903257c5932e5` |
| M3 reset after repair, each of three runs | 164 | `8525943e8037d79b29f9ce97ee9ae91bdbe13997ba3ac9e47967968b5c8347a8` |
| M3 reset CTests | 767 | `a5884e5824bada5e87b46394327b14012a503fe1ac525ae90b38acc14bf5e43d` |
| M3 Dawn device report | 1,357 | `90d170ff17a6ee9803de8b4a68416b7cb0513f86bd0371509a37520c81e41455` |
| M3 functional matrix on 1.309.0 | 51,579 | `9f8eba9cfd5e4e7079b352e4c253f28fd6800c44e3eac6eca68e43d89b598c82` |
| SDK preflight suite at `85e5995f339ba3b266600cc0354103a06d4bf34e` | 17,144 | `7add9cd2701b839d67dadd74ebce9d7817efcb14199b57def63b16cb186df3f7` |

## 2026-12-27 at 02:22 UTC

The latest public installer remains v0.0.3. TONE3000 had no open pull requests at the 02:20 check. [The merged eligibility change](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/53) keeps A2 on CPU.

- **SDK.** [Pulp 1.315.0](https://github.com/Generous-Corp/pulp/releases/tag/v1.315.0) is held. Its [tagged source](https://github.com/Generous-Corp/pulp/commit/d1478eee1fe2e5ae0e811dd082ed7aeb89227c7f) excludes [the watcher repair](https://github.com/Generous-Corp/pulp/commit/890748783c437b3c8e6ef38bba61d424b7d02260). GitHub lists the Darwin arm64 SDK at 197,183,768 bytes with SHA-256 `a49b7645b0ebf109bb6705f8f8c0464b12b09167841e4f5a80410cbd5f62ed50`. M5s expedited [the Pulp 1.316.0 version change](https://github.com/Generous-Corp/pulp/pull/14322). It targets the watcher fix with [Vellum 0.2.13](https://github.com/Generous-Corp/vellum/releases/tag/v0.2.13). Verify the official archive, frozen inputs and marker scan before using it. This version change does not deliver the pending A2 work.
- **Provider.** M5 owns the reference, shared I/O contract, program kind and CPU provider. M5s confirmed receipt of the first three and owns Dawn integration and admission. Ignore the earlier overlapping Dawn change. Astra cleared the revised reference `9efb4749f9acfbc1377b2225f6e5d2f31f432c0c` and program kind `ac1f68d58f79586ab2c2b321307440ce516abaf1`. The revised slot contract `ab69723b6d87cda516adb36e575e84182cea3b61` and integrated CPU provider `3cc70939722ba50497f58305c3f74e878f39df71` await review. All four commits are private. Target-Mac calibration, measured realtime admission and TONE playback remain open.
- **Validation.** The governed M3 integration build passed 4,053 assertions in 19 cases per seed (11, 37, 823). The GPU audio group passed 89,787 assertions with 204 cases passed and one convolver case skipped. The four provider identity, conformance and WaveNet history CTests passed. These exercise integration and controls. They provide no A2 realtime evidence.
- **Host and packaging.** The TONE partner owns independence and continued playback when one instance unloads. M5 owns the six-buffer diagnostic harness, SDK and unsigned stage verification, and live-host evidence checks. The SDK provenance reader in [Pulp PR 14279](https://github.com/Generous-Corp/pulp/pull/14279) needs compatibility with non-Vellum and development installs. Staging must independently hash the approved archives. Keep comparative performance work after v0.0.4. Shipping runtime tests, signed payload, notarization, live Logic, REAPER and Pro Tools checks, final review and publication all remain open.

| Private M3 integration record | Bytes | SHA-256 |
|---|---:|---|
| A2 seed 11 | 172 | `6864ae3219cb5912331316aeaad3546151fbf0e16e4c2dee31fecb0f38d8284d` |
| A2 seed 37 | 172 | `f58ef0eae3eab5927c8d0b1a79f30f14fd469575c5c12038c53b370efa02343e` |
| A2 seed 823 | 173 | `b1cac346550285f9c2d201cfbbf30cf210f9645dd5be383eeb5e9eaf74a7ce5e` |
| GPU audio group | 6,592 | `0421df2e4e84e6186cfdf6f30d2b6bc0f56ae535dd095ed44acf7ec960a977ff` |
| Provider CTests | 813 | `e7fa67ca5102a62949d139c27e65033271faeea7bb5afc04bc42b0fec2cfb4e1` |

## 2026-12-27 at 02:00 UTC

[Eligibility PR 53](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/53) [merged at 01:46:46 UTC](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/da104b00690e18766ed66da6386883024a14f1e4).
The reviewed and merged trees both resolve to `47c00f680a2beb77db58376fad0b70d90246b08e`. This version still routes A2 to CPU.

- [Vellum 0.2.13](https://github.com/Generous-Corp/vellum/releases/tag/v0.2.13) includes [the first editor repair](https://github.com/Generous-Corp/vellum/pull/1606) and [the reopen repair](https://github.com/Generous-Corp/vellum/pull/1627). The Darwin arm64 archive is 75,520,545 bytes with SHA-256 `9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`. The private M3 VST3 diagnostic passed ten Metal reopens and 61 frame checks with no retained layers at final close. Three of 30,342 blocks exceeded budget with realtime scheduling off. The receipt is 141,614 bytes with SHA-256 `b83134a0e2e29a1397f995e4075fad68eaaa3dc56f57a3e0295939e2ef07941d`. Live hosts still require new evidence from the shipped package.
- [Pulp 1.314.1](https://github.com/Generous-Corp/pulp/releases/tag/v1.314.1) remains held. The [macOS SDK issue](https://github.com/Generous-Corp/pulp/issues/14167) remains open. The M5s release owner has been notified. No replacement archive has been verified.
- Astra cleared the private A2 reference and identified repairs to the slot and epoch contract, capability error ordering and the CPU program's stream ownership. M3 is testing Dawn resource ownership. M5 owns fresh state after reprime and separate reuse of warm providers.
- The repaired functional VST3 harness at local commit `78000d2f6261c452eece77374c971592987e3780` passed 72 Python tests. The transcript is 8,734 bytes with SHA-256 `f14d894e8325557766018911ab6d4555eace242c22d30030fb2dfc59d1727d74`. The new native matrix and full review are pending.
- The live receipt verifier at local commit `672f440221afe3f62ec43805a6442ba632fe3b1b` passed 134 release tests with two skipped. Full-diff Astra review held it for missing observations, host and executable identity, fixture validation and other gaps. Receipt tests cannot substitute for observations inside the DAWs.

## 2026-12-27 at 01:45 UTC

The release goal is the [five-format macOS plan](https://github.com/danielraffel/pulp-planning/blob/2f3c1869fab83c534d6ca333565af91bd286cba7/architecture/2026-12-24-tone3000-gpu-release-goal.md).
This checkpoint supersedes the older open-PR snapshots below. The working base is
[TONE3000 main after PR 52](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/f6599ae702f5dd0fc7c43ce904fdd8bbe356aa1f).

| Work | Verified result | Next owner and action |
|---|---|---|
| Eligibility | [PR 53](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/53) moved to ready for review after [its head](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/f9624cd7e6823568d2818384f91c39dfa99a1a3f) passed all seven checks including [native macOS](https://github.com/Generous-Corp/tone3000-on-pulp-native/actions/runs/52034157648). Astra cleared the repaired diff. Pulp 1.305.2, 1.308.0 and 1.309.0 each passed 132 checks and 12 real-fixture import checks. A2 remains on CPU in this change. | Standing reviewer and steward handle admission. Verify the merged tree and repeat the UX checks with the shipping SDK. |
| Shipping guard | [Pulp PR 14294](https://github.com/Generous-Corp/pulp/pull/14294) was recorded by GitHub as merged at `2026-12-27T01:42:55Z` with merge commit [890748783c437b3c8e6ef38bba61d424b7d02260](https://github.com/Generous-Corp/pulp/commit/890748783c437b3c8e6ef38bba61d424b7d02260). The commit timestamp differs from the later PR admission time. The API receipt is `pr14294-merge-api.json`, 249 bytes, SHA-256 `447dd3f6f2ead44e93e6372fb47dd6e885a048fdf800cc16ab3f00ec666ee9f6`. All 22 changed paths matched [the reviewed source](https://github.com/Generous-Corp/pulp/commit/1e53d172b3c090bd98bdb725c139d42cda44a9c8). | M5s owns [the macOS SDK issue](https://github.com/Generous-Corp/pulp/issues/14167), the official release and Vellum. Recheck the matched pair, provenance and markers on receipt. |
| A2 | [Pulp PR 14187](https://github.com/Generous-Corp/pulp/pull/14187) remains a draft during the split. Local reference repair `4cd4ab992e9dccdde85777d09fdd0dda5a9f7b8a` covers the oldest tap across a block, independent histories, reset and the shader layout. The new test initially failed 28 checks. Each of seeds 11, 37 and 823 then passed 2,443 assertions in six cases. The group passed 185 cases with one skip. A separate Metal pipeline creation test rejected malformed WGSL and accepted 14 variants across Lite and Full, including a partial tile. | M5 handles tests and draft PRs with M5s coordinating the split. Finish the capability error ordering and guide repair, slot contract, provider lifecycle and measured runtime qualification. Neither compilation nor the private blocking probe proves realtime delivery. |
| Host harness | A local VST3 run covered all 18 combinations of 44.1, 48 and 96 kHz with 32, 64, 128, 256, 512 and 1024 frames. Astra held `48e51a7e86af49fefe4c6f5131998c907341c32a` because the transcript omitted binary identity, timing values needed validation and the model comparison excluded the tail. | TONE owns remediation and a fresh governed run. The earlier transcript cannot qualify release bytes. |
| Distribution | Pulp 1.314.1 for Darwin arm64 is held. The 197,087,308-byte archive has SHA-256 `c04dbae12f9f8ef961101a8835a930eb056aee3ef7b924d7a1242ff79c8d9d2e`. Its scan found reload markers. The private source installation is ineligible for distribution even though its AAX scanner passed. | M5 must rebuild Standalone, AUv2, VST3, CLAP and AAX with the corrected official SDK. Preserve [PACE signing without Fusion](aax-copy-protection.md), then verify the package, notarization, stapling, Gatekeeper, exact installed modules in Logic, REAPER and Pro Tools, final Astra review and public download checksum. |

A performance comparison against other projects can follow v0.0.4. Release qualification still requires the one- and four-instance timing, isolation, fallback and audio checks on the actual shipping path.

### Diagnostic receipt digests

The table identifies private records by SHA-256. None represents a distributable installer.

| Record | Bytes | SHA-256 |
|---|---:|---|
| Eligibility review | 2,129 | `89374f7aca5d1b08d0d440d6dcd00e097320e2349322c198ecf2bf90608b9ccc` |
| Held archive scan | 732,971 | `a09dad01886eb9e279faf3a66b6da225e5c12cbbc15b400a6550028ddb636bbc` |
| A2 group, seed 37 | 6,702 | `b627190e9995365366a4a7ff9db7d48f652fb98292aa874b07f1fd320be7ae93` |
| Dawn shader check | 1,768 | `86f6e15e7681e38629b7d940a9c533a742ae4ea974f0a748d5d6c8a1463ae41d` |
| Unbound VST3 transcript | 29,226 | `d4dfa7c8a3d71c350ea566be292b33df7e2598129fd21ccd9a5079791dad1a3b` |
| Harness review | 2,145 | `77dabd4e8a972091cf113a6b761ec88463bd136c5240888406fa12767c550a5d` |

## 2026-12-27 at 07:51 UTC

PR59 successor head `380fac215670fedab32249cbb3c4e635bf8516a4` restored the
multi-instance lifecycle executable and workflow invocation. Its fresh Astra
review returned HOLD because the ledger entry at the time still described the
predecessor `a87929555e3766ea0f4f9f0c260dfe3431113963` and because the live
receipt schema and tests had been deleted from the cumulative diff. The review
receipt is
`review.txt`,
1,874 bytes, SHA-256
`1f5a568e2f52812880ea768a09bff69670f49290e1df2316f0dc67ba87c1580e`.
The corresponding run log is 205,117 bytes, SHA-256
`ab4d6ea646fa17d8c336fb4c71799d90047ea6cca878f276de3ff2e26f3c1e8b`.

The repair worktree restored `tools/release/live_receipt_schema.py` and
`tools/release/test_live_receipt_schema.py`. Its full release-validator suite
ran 208 tests with four skips at
`pr59-live-schema-repair-tests.log`,
3,523 bytes, SHA-256
`90c7dcb99073c2aa16660af509bb42dfa22ecbfb7df8af067092838d21d4b907`.
The 380fac2 CI and Astra receipts remain historical for that exact head. The
successor produced by this repair has no exact-head CI or Astra receipts yet.
Until those are regenerated, all earlier PR59 snapshots are explicitly
excluded from qualification. A2 realtime support, corrected SDK eligibility,
signing, live-host verification and publication remain unresolved.

## 2026-12-27 at 07:03 UTC

PR59 exact head `64b49288deaa63cf36cfe789b67a028fd1002fde` passed all seven
required checks and was marked ready, but the post-CI Astra review returned
HOLD. The review found that the ICNS PNG parser accepted an IDAT-before-IHDR
ordering and other malformed chunk layouts, and that the shipping report was
not regenerated against the exact staged executable. A successor repair is
being prepared in an isolated worktree. It remains draft and unarmed.

The full check-runs snapshot is
`pr59-64b4928-ci-snapshot.json`,
23,438 bytes, SHA-256
`80a5eae1715f82fa08e3131f12b71b49ea20e2ac6abf6a6aa4a1f17b284cf1c5`. Its
compact projection is
`tone59-0639-checks-green.json`,
1,638 bytes, SHA-256
`681683e92f7b2b4791cc2c189b282dec6a2165fc1a03b15c8576401279ab88a2`.
The native macOS job log was downloaded twice and matched at
`tone59-0639-macos.log`
and `tone59-0639-macos-repeat.log`, each 133,501 bytes, SHA-256
`f0f6e2ff4d7e2bc1f93a72c3f41aa54e299731bbc20973c173c5aea14b87cbfa`.
The reconciliation record is
`tone59-0639-reconciliation.json`,
1,831 bytes, SHA-256
`eb684def15e285d2d2c9f21ec8b85b0c246cd44f96b3bf3423277764ec961f2e`.
The post-CI Astra review is
`run.log`,
2,680 bytes, SHA-256
`796bb7fda190fa395eee0f4e7e1af5ffb5088c8b1c4a524fe3c57b7be342d731`.
These are staging and review receipts only. They do not qualify the SDK,
A2 realtime support, signed packaging, live hosts or public publication.

## Persistent execution-loop update — 19:16 UTC

PR51 exact head `52e32376e93d8eabf1ace0af15284b730eb7f88e` remains open, draft and unarmed. CodeQL, Linux x64, Windows x64 and all three Analyze checks are successful. Native macOS acceptance remains queued as job `160754643215` in run `51992778992` with labels `self-hosted`, `macOS`, `ARM64`, `tone3000-native-gate`, no runner assigned and no start time. A bounded Shipyard read reports `blocked_on=draft` and the next action is to mark the PR ready only after author-side checks are complete.

The first full-scope Astra review of exact head `52e32376e93d8eabf1ace0af15284b730eb7f88e` returned HOLD for three documentation repairs. Its 1,566-byte receipt is `review.md`, SHA-256 `c35ceb7e1d395e3565e7d3edf3ef93f9c0a6a4c6ab7050de05683cc6ead16455`. The review identified missing current-head receipt attribution, missing exact queued-macOS/draft wording and abbreviated historical source heads. Those repairs are being applied locally. This review is documentation-only and does not qualify an SDK, A2 realtime support, package, live host, signing, notarization or publication.

The repaired exact head `f3b3902668af87a53592eae1f21b612a8d8373b9` received Astra APPROVE with no actionable findings. Its 1,397-byte receipt is `review.md`, SHA-256 `7787a5040eaf166b3db3807eec2827cab6cfb5b110de8d827c98a16301317995`. This approval is documentation-only and does not qualify an SDK, A2 realtime support, package, live host, signing, notarization or publication.

## Persistent execution-loop update — 18:46 UTC

After the timestamp repair, the release validator suite was rerun at exact PR51 worktree head `0457b31d953ccc4ae4f01e9b2f89544603d3a184` (historical). It again ran 112 tests with 110 passed and 2 skipped. The exact receipt checker parsed 66 ledger receipt rows and verified 66/66 files with zero missing files and zero digest mismatches. These remain validator and evidence-ledger checks only.

| Evidence | Local receipt | Bytes | SHA-256 |
|---|---|---:|---|
| Release validator rerun | `pr51-release-tests-0457b31.log` | 19,995 | `0fb4e257a405a5a2087c618a1990d6394af036c53ac2db79f18e26f29b655250` |
| Ledger receipt checker rerun | `pr51-receipt-check-0457b31.log` | 124 | `2df960b8bce13529531b360ab5022a725f25283a859fe5b8c62e3210d8ad6f42` |

A fresh Astra exact-head review of commit `6d7529dd1bb799413b1f043f66503e944c3e19ea` (historical) found no actionable defects. The review was documentation-only and did not independently rerun the local receipts. Its 6,778-byte receipt is `astra-pr51-6d7529d.log`, SHA-256 `817591037ce3cf5aa2ba4cbba530896246ce8cc6150a641a2fe38bd770d5b2a9`.

## Persistent execution-loop update — 18:41 UTC

PR51 recovery head `f6c8280a76670fe2ae4e74f9dde3970a6e59b7ad` (historical) merges the current `origin/main` at `28850bb8d352bd4d24656a0f60b093285b314fc9` after preserving the remote PR head `ad7c515cdefb6fe1091e0b189908e505c7dc4087`. The release test suite ran 112 tests with 110 passed and 2 skipped. This is validator and evidence-ledger coverage only. It does not qualify a corrected SDK, A2 realtime support, a package, a live host, signing, notarization or publication.

The exact receipt checker parsed 64 ledger receipt rows and verified 64/64 files under the recovered log root with zero missing files and zero digest mismatches.

| Evidence | Local receipt | Bytes | SHA-256 |
|---|---|---:|---|
| Release validator suite | `pr51-release-tests-f6c8280.log` | 19,985 | `1016245a269d515b3f680f705be00631bb72d22aecb588180d88d557e5440c60` |
| Ledger receipt checker | `pr51-receipt-check-f6c8280.log` | 124 | `eea55bfe7117a1c97f52d8d47b0a9a3a248704422edb612abe02e3669ede7677` |

## Recovery checkpoint, 2026-12-26 at 18:11 UTC

**Release held.** Pulp v1.314.0 for darwin-arm64 still contains `watcher_loop`, `PULP_RELOAD_DEV_WATCHER_ACTIVE` and `PULP_RELOAD_LOGIC_PATH` in `libpulp-format-core.a`. The inspected GPU archive exposed no A2 provider symbols. The Vellum v0.2.13 archive passed the recorded marker scan. This checkpoint establishes no A2 realtime support, release matrix, live host receipts, five-format installer, signing, notarization or publication. The following entries describe historical source and diagnostic tests. Receipt paths are relative to `recovered-1226`.

| Evidence | Local receipt | Bytes | SHA-256 |
|---|---|---:|---|
| Held Pulp SDK | `pulp-sdk-v1.314-audit/pulp-sdk-darwin-arm64.tar.gz` | 197,085,994 | `e299ed1b8829f69ea34f3f18d14bd980b9c23766cda57e0ee2626822092c5ad9` |
| Vellum archive | `vellum-sdk-0.2.13-darwin-arm64.tar.gz` | 75,520,545 | `9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98` |
| Archive marker scan | `sdk-vellum-recheck-1553.log` | 601 | `5198753d9b9219d3e26df5b876399a4f77514b1706f697b3589b344573d7c6fb` |
| SDK preflight | `sdk-marker-1111/sdk-1405/official-release-preflight.log` | 3,865 | `3fcb879885948f9a74f1ab67cb8859487709ac96246974e017c4c7bd7f20fe72` |
| Bundle objects, Pulp inventory and TONE merge trees | `pr51-git-evidence-d6c289ca73-1809.log` | 2,803 | `3b0e28dcf3dac5d2d0e202c5e2307576ecadaba6157426fa32d1240f471fd35c` |

### Calibration and provider conformance

Second-round tests initially failed 17 assertions across four cases. The restored suite passed 49,718 assertions in 10 cases for each seed 11, 37 and 823. The review of commit `b366407a445ef8ed59dfc0652b63bf785da145f7` found one remaining coverage gap for identity loss during a zero-terminal service call.

The next bundle contains commit `bd84cba77c0496d429a855039f66c30253f24563` and tree `b4fbf1bb475a2a9b25c4c6621176b68fc635b8ea`. Its only change from the preceding commit adds the regression test. Removing the post-service identity check made six of 36 assertions fail in one test. With the implementation restored, each seed passed 49,754 assertions in 10 cases. The Apple M3 Ultra native Dawn **affine** conformance test passed 13 scenarios with zero skips. The four identity and conformance CTests passed. These logs do not bind a TONE3000 binary to that bundle.

The subsequent review confirmed the new test and identified four open findings on that commit. Prepared operations can allocate strings. Cancellation, expiration or discard can hide identity loss from overlapping work. Failed teardown can hide identity loss. Stale admission refusals inflate the stale observation count. The review also recommends checking the authentication flags directly.

| Evidence | Local receipt | Bytes | SHA-256 |
|---|---|---:|---|
| Earlier failures | `a2-cpu-1122/calibration-1445/astra2-red2.log` | 4,955 | `9fa23e322b05d64e9b22f3028f3fea4a04d60cdda3e584d4a6ae311fc4142c34` |
| Earlier seed 11 | `a2-cpu-1122/calibration-1445/astra2-green2-11.log` | 182 | `23aaf687fbcb85cacc66d635b0d38e0676ec8e6a3683abf6136a92d5b3a5f035` |
| Earlier seed 37 | `a2-cpu-1122/calibration-1445/astra2-green2-37.log` | 182 | `213234efb1d434c9462b62f6655c6e312382d2c49ff62fecfd33055787229b4b` |
| Earlier seed 823 | `a2-cpu-1122/calibration-1445/astra2-green2-823.log` | 183 | `3a30d6ac7e2b09e738873c35077186bfb64c8aa46dbac46941ba0a9dfd41280d` |
| Initial coverage gap | `a2-cpu-1122/astra-cal-b3664.md` | 2,259 | `da04524ec96e5b38de267f69e9c0e890f91e7a8a105abd3fb9de2ecbd857ad40` |
| Calibration source bundle | `a2-cpu-1122/calibration-1445/calibration-bd84cba77c04.bundle` | 18,775 | `476b44a1e6e7728c3f8b3fc3bedda63e7ef0822dfac5627180ff4bd88d228a95` |
| Mutation | `a2-cpu-1122/calibration-1445/astra3-service-loss/mutation.patch` | 733 | `87541f6ea47567044296880cf7ee70b0553d11cee066cbc841ffa17ea320b19a` |
| Expected failure | `a2-cpu-1122/calibration-1445/astra3-service-loss/red-isolated.log` | 6,710 | `a9e545a1a8c4883ba01df966ce22fee0b62444fba892310b6f86a14a9c26bc03` |
| Restored seed 11 | `a2-cpu-1122/calibration-1445/astra3-service-loss/green-11.log` | 182 | `fc1de0e58e69e2fa92fd1ad40a5945145f627999df85c120644f7070db55a464` |
| Restored seed 37 | `a2-cpu-1122/calibration-1445/astra3-service-loss/green-37.log` | 182 | `0c2411991cb608ac11801629703d55c15f2fbed3a262149614f2b0fa9082410f` |
| Restored seed 823 | `a2-cpu-1122/calibration-1445/astra3-service-loss/green-823.log` | 183 | `922c4caf4c0e480578d685077cab95d2dc3a5b483a65ec3e6e97541dac992174` |
| Dawn conformance | `a2-cpu-1122/calibration-1445/bd84cba77c04/native.json` | 3,762 | `d1f1c920d2a00a52d50bbc45813bc9cbcf56b3e05a4103994b262e12ae24b884` |
| CTest | `a2-cpu-1122/calibration-1445/bd84cba77c04/ctest.log` | 8,838 | `ff93ea5b2040488e0383da97806d7b28dec8549d8e03c5a83e56be81ae5b323a` |
| Four review findings | `a2-cpu-1122/astra-cal-bd84c.md` | 6,696 | `20ea1a0550849ac97f58464b5df12e820874a9eb05ad8ae1ac1ecc6519a6047b` |

### Pulp inventory, scanner and reload guard

[Pulp PR 14301](https://github.com/Generous-Corp/pulp/pull/14301) changed 65 files against stacked base `5dba434eb22c6397e3243e25af561723eeaa7f22`. Its tip commit `ed380902a55f9f98b7d8ad8524c37d53186553e6` alone changed only the Three.js inventory fragment. It recorded `data: none` with empty sources. The gate exited 0 with five unchecked items while temporary include shims were present. After removal, the configured scanner exited 2 on unresolved Skia includes. The machine receipt records a local push hold. The remote-tracking reflog records a push at 17:02:49 UTC. GPT-6.3 Astra found no issue in the inventory-only diff. The broader GPT-6 Astra review returned **HOLD** on the same head. Keep the inventory separate from the scanner fix and regenerate after the prerequisite lands.

The review of [Pulp PR 14294](https://github.com/Generous-Corp/pulp/pull/14294) commit `8f5bf5d1098948c32dd3016046f7f404fa8824d8` covered only the reload-profile consumer registration. It provides no validation of the earlier watcher implementation or an official SDK.

| Evidence | Local receipt | Bytes | SHA-256 |
|---|---|---:|---|
| Gate with shims | `pr14301-gates-ed380902.log` | 57,469 | `afdab1505446cc64c76b7fe0ecb9af794c9bbb0450d72d583e92b25171b3bb09` |
| Clean recheck and exclusions | `pr14301-ed380902-receipt.json` | 2,543 | `b1525974ac9ceeee3fe58afc89efcbbcb9dbd66e079f9fc47db907fade5276f3` |
| Inventory-only review | `pr14301-astra-ed380902.log` | 102,814 | `4302de33f35e9898579566f5cebe195450281f72ece6193cc8724b8ad9f03614` |
| Full review HOLD | `astra-pr14301-ed380.log` | 515,371 | `6b38d96c5eec60d28e818c25bc3df50cb4b080b743fd34b09027a092ba39818d` |
| Registration-only review | `astra-pr14294-8f5bf5d1.log` | 10,758 | `82d1bbc52a4bb20934b3d8faed69b1e2e4da826b973bce88eca46d5a85808881` |

The first scanner transcript records 120 passing tests and 744 declarations in sync, with the base as its recorded HEAD. It does not prove the exact tree of candidate `924a86c782ae6dd97b95b5a43595388ac4b089e7`. The next candidate `83391818628041dcda81a054dc13dc34718e8305` passed 124 tests, but Astra found stale provider and layout masking. A separate 32-test compiled subset transcript omits its source commit.

At `238108c0e3f6d36b30b952d32a285adeec0e5449`, 129 tests, 17 provider cases, 12 closure cases and 44 include spellings passed their scoped checks. The include test used a synthetic cache with real SDK headers. A favorable initial review was superseded by a **HOLD** for stale runtime and environment cache selection, builder generation loss and local symlink escapes.

Commit `0ea1cba57e677e215bc2b742fef2e30c2438ace2` adds four tests and records effective include roots and the archive in CMake. The suite transcript reports 133 passing tests without a source ID. The independent configure-only fixture reads committed FindSkia and scanner files, uses the real Skia archive and header, and retains a stale runtime cache. It reproduced 10 failures in 17 cases on the prior head and passed all 17 on the repair, including source and generated symlink cases. This isolated check does not exercise the entire Pulp configure or satisfy the full review gate.

| Evidence | Local receipt | Bytes | SHA-256 |
|---|---|---:|---|
| First working tree | `skia-closure-candidate-focused.log` | 489 | `329fa3b1c88a7b06a0763d1b86bf6424b2b5c7b9d5b5c78b2dd195ac6afe2ade` |
| First commit review | `skia-closure-astra-924a86c.log` | 77,566 | `66f825080dd6e90eb467b6cb7bcb3bbd5be3a4a1af95de499d645f2304371080` |
| 124 tests | `skia-independent-full-8339181862-174057.log` | 532 | `6220b21e293580e8287122f0c57d7e109a34fb831d1920a8a69c4df293e1b3b9` |
| Compiled subset | `skia-closure-compiled-tests-v6.log` | 6,555 | `2fef6c47038e925be49779cfe163bf0f23803af53e9ad7eb380740d643921106` |
| First HOLD | `skia-fresh-astra-8339181862.md` | 3,896 | `0f017ed93311f2f8e2a1ff30c6b06d28ce80200167ec5de9cb1568638655477e` |
| First HOLD transcript | `skia-fresh-astra-8339181862.run` | 258,571 | `4942edc2e32ee5ef2c038e10adf954f38116245c529570240d58de93368194c6` |
| 129 tests | `skia-independent-full-238108c0e3-175117.log` | 537 | `a10607f3748c5e15e9b06f11fa97b5dd0aecb4b373011afb80af43f7c7932ad4` |
| Provider cases | `skia-provider-238108c0e3-175052.log` | 1,258 | `074843a98e99e1026eed99f9c4a7586b264a30953fa028cc285c16f12d3c85ea` |
| Closure cases | `skia-independent-238108c0e3-175125.log` | 1,321 | `c50271e9bee97cc39c62cbe5f665cd1318f42257e87651a208e646743720bb54` |
| Include spellings | `skia-real-includes-238108c0e3-175133.log` | 699 | `3dd197ed983c47ec4ac8d2afd6312d1fd7b5e4835f8431580d4eba3616214c3c` |
| Initial favorable review | `astra-skia-review-238108.log` | 272,343 | `da5a21bae13fd45380682b589d1144fa116fa5e63053e0ee40859718512285e2` |
| Superseding HOLD | `skia-fresh-astra-238108c0e3.md` | 5,376 | `f9ddd414c46dd49c673e936eb73e29a9f10f052733dc7c2b1d8a351dfd0064dd` |
| 133 tests | `skia-closure-tests-v9.log` | 234 | `0ebdf2b45d422453e40f915d9856fe741163da9a2ef78624a928b3268d87979f` |
| Configure fixture | `skia-proof-reconfigure-1807.py` | 5,410 | `5c33001fb86174837c9b543089dd2d6d5a1195eb3209a8c71d5db6feedb2d0e2` |
| Prior head, 7/17 | `skia-red-238108c0e3-1808.log` | 3,403 | `1c7cdf01cf9b9b50e5977d18fe07b8c48b78151211d4b899ea9d900beff81f29` |
| Repair, 17/17 | `skia-real-0ea1cba57e-1808.log` | 3,130 | `9989cc0443f55622cd30df382eef0ece0d67feb387a6d3531ea5cdd8b533e523` |

### TONE3000 worker and ledger

[TONE3000 PR 27](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/27) went through several revisions. The second repair `1d6d4f787367ab894ff78278d9918d397cbafe26` received advisory approval and a [standing HOLD](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/27#issuecomment-8098550380). Its build hash below identifies the transcript. During the third repair, `1c1611d3b968485d3b6bfb502f66f5f59d811006` was followed by `7887eeedded1e1583d17ac8b85f47795ee19a789`. A diagnostic A1 opt-out run delivered 62 blocks with zero fallback and latency dropping from 384 to zero frames. That run omits the source ID. The review file for the later revision identified inconsistent class definitions across translation units.

The final reviewed head was `71f06d171e7a4dd436f20f84d22f5820ab3b1217`. The focused run reports 119/119 eligibility cases, a separate 26-test suite and A1 opt-out with 62 deliveries and zero fallback. Removing the required teardown order failed the worker lifetime check. Restoring it passed. The diagnostic header comparison covers four public GPU headers from Pulp v1.302.0 and v1.305.5 source tags and the installed v1.309.0 SDK. Source inspection at Pulp v1.302.0, v1.309.0 and `6b0f9bdacec5cb1eee6a6a2a9ff9511b2d8c0266` found admission capture on the WaveNet node. The neural node calls `bridge->set_trace(nullptr, &telemetry)`. TONE retains its CPU shadow trace. Equivalent admission tracing remains unproven.

After the 17:36 UTC admission read reported no verdict, the [standing reviewer approved](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/27#issuecomment-8099221324) at 17:39:31. A workflow recognized that approval but failed with HTTP 403 attempting a retry. Seven separate CI checks succeeded, including the Linux rerun. The ruleset lists `review-verdict` as the required context. Shipyard then reported the head ready, and the steward merged it at 17:48:08 UTC as `579ad7e6a2fca5bfb6a36af662904c527d3350c9`. The reviewed and merged trees match, including all four changed files.

| Evidence | Local receipt | Bytes | SHA-256 |
|---|---|---:|---|
| Second repair build log | `pr27-r2-build-4.log` | 411 | `1b178a04ce30735b355f925e71b416ae0f60ad5fb87318608f543a4a7a4fc8aa` |
| Rig checks | `pr27-r2-focused-final2.log` | 804 | `1e5b69e4b0e72aa678d44c55dc5ffb4eb40c406016c8eb158628e13c5ed031fa` |
| Second advisory review | `astra-pr27-r2-1d6d4f7.log` | 63,186 | `b5aa599a258e4961d374245f895fa6517354c2ab03707b34cac6098740c03e3d` |
| Third repair A1 diagnostic | `pr27-r3-worker-seam-gpu-1719.log` | 178 | `dc5d97ea688ab068b12656400a13854ec19e372119ac76931f3f4f3cfef915ce` |
| Class-definition review | `pr27-r3-astra-7887eee.review` | 954 | `dc89f2084ebf5961ad149335eb3a3f5109458d4af77558701dc3c0b0c835da5d` |
| Final worker build log | `pr27-r4-governed-172642.log` | 561 | `2c3fa63a836016115e3a91a86e317ee54ad71ee16d6a45720553bca72b859382` |
| Focused checks | `pr27-r4-focused-172711.log` | 3,026 | `be4df9fed554eff2ef7078358ece5b6c97f1ce358c5a905e1cb4a6ca1a1238c8` |
| Reordered teardown | `pr27-reordered-71f06d171e.log` | 15,653 | `68c94d907f42ca96c66f72ced77423d1c5073d41091e11bdd9de0457838e8341` |
| Restored teardown | `pr27-restored-71f06d171e.log` | 1,551 | `cbc5c99b7999aba4871fdb2f4a11271ed11e543e00af30760216306c6f661909` |
| GPT-6.3 Astra advisory approval | `pr27-astra-71f06d171e.md` | 449 | `0025d5c3d773a0778344cb2c38c84a1779c1003a80821288d6ed9a49130961fa` |
| Astra transcript | `pr27-astra-71f06d171e.run` | 293,407 | `486b919645ccaf9195857deca165053f9c53c328375c5f451beda02eb1b521a2` |
| Header comparison | `pr27-header-compat-71f06d171e.log` | 770 | `d693f634eede10d252adba241607ede24957b53ffe5496b2bb944bbf4d744bf3` |
| Trace investigation | `pr27-trace-71f06d171e-174748.log` | 4,280 | `159440a9a4016419be3f9ef5f7e2c974f4966f3d0258cd13aa9276a82b825244` |
| Initial admission read | `pr27-postpush-71f06d171e-173508.json` | 1,488 | `cd59941b2514a2ca3c68761cfc56518727e5c2d747892bf59f87328fe5fe516e` |
| Standing approval | `pr27-standing-approval-71f06d171e-174330.log` | 3,965 | `d0d5c15d4aa2d389bc503df7e5580d7eaf1e7cc30d2e50e785f6083b03a12fef` |
| Workflow retry error | `pr27-verdict-diagnosis-71f06d171e-174352.log` | 466 | `740ce601753876ff85fa875762418caebad57590e6fc3db27ae73c439f9982d5` |
| Portability rerun | `pr27-portability-rerun-71f06d171e-174520.json` | 452 | `757c4a31973a21e3e09d362e8169aaea4585c35ab2aa57f421354c0105279c24` |
| Rules and seven check results | `pr51-provenance-rules-ae0c4943d4-1805.log` | 1,404 | `8765dccfe1cbd3fd92ad88fc23c97f267f4d6523563deaa46c47364c6e6f50fb` |
| Ready observation | `pr27-followup-71f06d171e-174802.json` | 1,505 | `ef78febd11e7f2bc33f64e00f9c11527d1ce0d271cc806968130c5691d950dd7` |
| Steward merge | `pr27-postci-71f06d171e-175057.log` | 1,290 | `9c3a0f471acbad57dc12ce9397b1b19ae2b3279ab30f2d7826aa6e46fef95180` |

[TONE3000 PR 50](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/50) corrected the 16:40 validator digest in `67975f1b15c33f4378614a0d148caa6f8d3fe92e`. GPT-6.3 Astra gave the documentation repair `cabfbfba154e50d58be51e1eb96a98b552235f90` advisory approval. Its first validation transcript records 25 focused tests, 102 release checks with two skips, 52 preparation tests and 26 hosted-helper tests. A separate clean SSH run passed all 102 release checks with zero skips. These are validator tests, with no live release or host claim.

| Evidence | Local receipt | Bytes | SHA-256 |
|---|---|---:|---|
| 16:40 validator rerun | `release-validation-rerun-1640.log` | 3,333 | `0a4acec25e1d82d6f96b5fb46bc0bbff751962530faf6ecdf6b170b89d6b22b7` |
| Ledger advisory approval | `ledger-pr50-astra-cabfbfba15.md` | 874 | `b5ab49497b46ed52b668642dbacc8eda53ab1bb030084046cefc3635910af1fc` |
| Initial validation | `pr50-validators-cabfbfba15-175500.log` | 31,279 | `560c30698b6176e3ff44915cbbdfce760c0b81cdbaddea49c09b5a0a5fed738f` |
| Clean SSH rerun | `pr50-native-ssh-full-cabfbfba15-175652.log` | 13,388 | `881cf586cb2a02a32d223cd6841dc923865a47f5741efcc66a63f3df2e9eeeb4` |

## Persistent execution-loop update

## Post-merge recovery cycle

At 15:13:44 UTC, TONE PR 44 was steward-merged after all seven required checks passed. The reviewed source head was `6a1c0de24d3795eb78bf2ef332c000d0ccf0813e`, the merge commit was `faaf1bd5f1b161e8bba0e0968347ddf20540749c`, and `main` was verified at that merge commit. The Windows check first failed on a transient raw.githubusercontent.com HTTP 503 while downloading the fixture, then passed on workflow attempt 2. Astra approved the exact source head at `review.md`, 1,069 bytes, SHA-256 `a097be1f72b72b5f53b29e89c8cd365f72e0eb76060bf76b31ea591995e9faf8`. This merge updates the ledger and verifier only. It does not qualify an SDK, A2 realtime support, a package, a live host, signing, notarization or publication.

The corrected Vellum 0.2.13 archive independently scanned clean. The marker receipt `marker-scan.log` has SHA-256 `fe900f80aa03199c4157d49aa340cfc2e73c4544c84314d4dd2a4eb5cb6e65bb`, and its manifest has SHA-256 `d8ad994769e8ecd8872473c7cbef3ed90f9b7827c2fb184abdd45c7cdd6885a9`. Pulp v1.314.0 remains held. The independent full-SDK marker scan found `PULP_RELOAD_DEV_WATCHER_ACTIVE` and `PULP_RELOAD_LOGIC_PATH` in `libpulp-format-core.a`, whose SHA-256 is `691dc8776e6df12e8d74c870fa48753116f0f8d40a444610d43982a1a9fe32ef`, and the inspected public headers and archive symbols contained zero A2 entry points. The receipt `pulp-marker-scan.log` has SHA-256 `26878187d855147504592b7f5175ee8de89812762d510af1725b2180958e668e`. Do not build or publish from this SDK.

Fresh Astra reviews remain bounded source evidence. Pulp PR 14187 at `5dba434eb22c6397e3243e25af561723eeaa7f22` is draft and held on drain-failure poisoning evidence, reset scope ordering, CPU prepared-slot identity binding, provider-kind and registry provenance, and missing fault-hook tests. Its receipt `review.md` is 3,928 bytes, SHA-256 `a368186f95b143810722840456dc8c328e28bb9961d333e30499ca2ee6649a8d`. Pulp PR 14301 at `41b357e53a92bca89e4533da6d3657ed68062820` is draft and held on a fixture-propagation skip loophole. Its receipt `review.md` is 1,964 bytes, SHA-256 `46402050393b222ae8bfe90d1ce3cf303999803b58d3f83112d156c7c89731ab`. Both remain unmerged and provide no A2 realtime or release qualification.

The main-based calibration successor at local source head `b5663a1daf36731405457ddbded4c71370c0fefd` has red-to-green controls for the first five Astra findings, with G3 25,013 assertions across 7 tests, identity 378 across 3 tests, the full M3 group at 61,380 assertions across 184 tests with one CPU-only skip, native Dawn 13 scenarios with zero skips and CTest 4/4. Its bundle `calibration-b5663a1daf36.bundle` is 15,547 bytes, SHA-256 `4e7b779bf2bb8139ab8af695e005461d3a44cbe3d8706aae49eeb7e9cdfc3b1e`. A second Astra review found two authentication and identity blockers plus duplicate-submit and reset-telemetry issues. Its receipt `astra-cal-b5663.md` is 9,397 bytes, SHA-256 `92a8440de754ae96973b8687becb19851cf21b67358457d9469ffb82c102dba2`. Repair is active and no PR has been opened from this head.

M5s still has no current corrected TONE source, live Logic, REAPER or Pro Tools receipts, or v0.0.4 artifacts. Workspace `1000290000` and surface `1000290001` remain paused after the Claude 503.

The 13:59 UTC historical PR observation of TONE PR 44 at exact head `60c1ff9e453b08da2dd8ad39fa1cade895145eed` reported all seven required checks green and the PR ready for review. That observation is historical and does not establish CI or approval for subsequent PR44 heads through `e588e5f71e5f5005078a7ae854442a29c463ffd8`. An initial documentation-only Astra pass for `60c1ff9e453b08da2dd8ad39fa1cade895145eed` is recorded at `review.md`, 591 bytes, SHA-256 `ab94dd82515ff3814ab047798f0e562c38b125d5c798d1cf92ebf2ead59b764a`. The subsequent Astra HOLD for that same head is `review.md`, 3,640 bytes, SHA-256 `784fcc89cecb450fd4042cb4e0e0fb92b1e43b359823eeb24c56434d30045e59`. An initial Astra review of historical repair head `0a13a44e70ee5e5290bcaff5276af59a2e19f7ee` reported HOLD at `review.md`, 5,446 bytes, SHA-256 `5afdb43f72f3a95f2a1b9b5f9758d0bac4ab4b4b337ae025b34d4a3815f391d8`, citing incomplete manifest attribution, overbroad verification wording, ambiguous validator tally, historical CI phrasing, and unsupported SDK provider-absence attribution. A subsequent exact-head Astra review of that historical repair head superseded that report with APPROVE at the same receipt path, 633 bytes, SHA-256 `6baab0421c913bc8c1ada68843cd534074082231ba62d89a5857bdb3ad4aab0f`. The focused repair validator completed 68 total tests with 66 passed and 2 skipped. Its receipt `ledger-pr44-repair-tests-1351.log` is 532 bytes with SHA-256 `e815e99d95447156b11aade85bafe442d7d4ba3e4db45086a97f1880d6af28cd`. The follow-up repair rerun also completed 68 total tests with 66 passed and 2 skipped. Its receipt is `ledger-pr44-repair2-tests-1402.log`, 532 bytes, SHA-256 `b4bec73d27a698991cc3296f4c91b66a7c196e6920348d6333ff13ec1781108e`. The checked-in evidence manifest `docs/release-evidence/pr44-ledger-evidence.json` names `60c1ff9e453b08da2dd8ad39fa1cade895145eed` as the review target and records per-receipt provenance. Its verifier `tools/release/verify_pr44_ledger_evidence.py` requires exactly four distinct receipts, two Astra reviews and two validator receipts, rejects symlinked receipt files, nonregular files and paths resolving outside the evidence root, and marks both validator source revisions unverified because their transcripts contain no source revision. A fresh Astra exact-head review of repair commit `f33e3ce299c98938aca38cd5fcd8ee86bb15a50f` found no actionable regressions after all six focused tests passed. Its receipt `review.md` is 278 bytes with SHA-256 `fa571db623f0b0b792dc3462701c5ddfa7c79eddcb5c5bbc3a83ba73da68ef63`. A second fresh Astra exact-head review of the documentation update `bdbc19baf031296c9ff58bfdd2169264233aa2e1` also found no actionable regressions. Its receipt `review.md` is 209 bytes with SHA-256 `48ed79905a6e60a8e0156243c4aa823d3d3e50a675e47785fde758867683e128`. A fresh exact-head Astra review of `e588e5f71e5f5005078a7ae854442a29c463ffd8` found no actionable regressions. Its receipt `review.md` is 220 bytes with SHA-256 `735c794d4f5cb407aa58725c02052f2f6f7ed056338c5e3186e918fb4d314ae3`. The hardening lane’s final focused suite ran 78 total tests with 76 passed and 2 skipped. Its transcript `pr44-final-ledger-tests-1431.log` is 542 bytes with SHA-256 `efaa02faf7940065702700b08ff868b13e2e3d5dae51a9f2b56a4ad6451d4b2c`. TONE PR 48 was steward-merged at 14:24:26 UTC. Its exact reviewed source head was `e0958beee25db8fb6703e66e9159e856e932a3f0`, merge commit `851e4ce448e2d2a6cf37c0d79061933468e4b09d`, and all seven checks including native macOS acceptance succeeded. The PR48 repair suite ran 102 total tests with 100 passed and 2 skipped. Its Astra receipt is `astra-e0958beee25db8fb6703e66e9159e856e932a3f0.md`, 713 bytes, SHA-256 `50237d3daf141f898d0bb2d809b2d7a3f0318c582dc8eeec3e96b114806f790f`. Only those four manifest receipts were verified on this host. Other historical or external evidence remains subject to independent verification. This status is documentation-only and does not establish SDK eligibility, A2 realtime support, package signing, notarization, live-host verification, or publication.


At 14:34 UTC, the current TONE PR 44 head was `68ea8238420c2bcba0fbfc590ff58097781d505c`.
The exact-head CI snapshot had CodeQL, Linux x64, Analyze (c-cpp), Analyze (python),
and Analyze (actions) successful, with Windows x64 in progress and native macOS
acceptance queued. The standing reviewer later approved this exact head at 14:38:19
UTC. The pre-repair Astra exact-head review of this head was a HOLD because the
checked-in PR44 receipt manifest was not scoped as historical-only, omitted this
current head, and kept its validator source revisions unverified. Its receipt is
`review.md`,
1,677 bytes, SHA-256 `5568bfb442ae43657de15a2cb61485b2052b4dc8f7c1598d3204f66fc18a69ee`.
The repair at exact head `ba3d53194ffad2bc34bf964482caf12968a9eccf` received Astra
APPROVE with no actionable findings. Its receipt is
`review.md`,
1,042 bytes, SHA-256 `425c6faeaa1252e5041c5d2f921700f3950a03a5a4c32bbe0140d11d19f504ef`.
The current-head review and CI observations do not upgrade the historical receipts,
SDK eligibility, A2 realtime support, live-host verification, signing, notarization,
or publication status.

Independent recovery evidence recorded after the preceding PR44 update remains bounded. Pulp PR 14294 exact source head `8f5bf5d1098948c32dd3016046f7f404fa8824d8` received an exact-head Astra APPROVE for its release-profile executable-input registration. The receipt `review.md` is 1,923 bytes, SHA-256 `a50442db36a853d48d898645f24d00eebe2c9de5d2e0483014a9cd8cdabb281a`. Astra explicitly limited this to source-level registration and fixture logic, with no editor, live-host, signing or release qualification.

A private A2 candidate at source head `3db0f4c5cca06a555a9b59312bd88964fa0a6ba6` has a candidate bundle at `candidate.bundle` (165,393 bytes, SHA-256 `3b3b76cd5cda052231f002a5314e3fa2cd0374fc08484b9581853e92a717d8d9`), candidate patch (247,838 bytes, SHA-256 `4612f10e6690f9036c6572f791101bc75a25094376367b0d001b4f17b1d0ac5c`) and patch roundtrip receipt (1,215 bytes, SHA-256 `ded7a258dc7911a1e200958918db468008d55552880fd398b73d4761718a5035`). Its governed M1 owner log is `governed-3db0f-owner.log` (149,772 bytes, SHA-256 `97c7e918ff979f9dfad6d83833766171da8eb49984e90aaa4b6dd7df913785f9`), its bound identity JSON is 1,357 bytes at `a2-bound.json` with SHA-256 `8198caa5279d13c72876c2d17c8711bc7efd6550f07a5f6806f32f261aa86f5d`, and its private probe binary is `pulp-gpu-dawn-shared-io-a2-probe` (11,232,480 bytes, SHA-256 `66205364749303be42aff673ec667070ba82c1ff6f81fcc863dae5e180d1084a`). These artifacts remain private, unmerged and diagnostic. The probe is not a realtime receipt and does not establish A2 realtime support, corrected SDK eligibility, live-host behavior, signing, notarization or publication.

The current M5s ownership sweep found no current corrected TONE source, live Logic/REAPER/Pro Tools receipt or v0.0.4 artifact. Workspace `1000290000` / surface `1000290001` was paused after a Claude 503. This is a coordination observation only. It does not upgrade any prepared or historical evidence.

A fresh Astra exact-head review of the bounded recovery update at `d4dc1d47769ebf69c04e5f5d05e5a7489084569c` returned APPROVE with no actionable findings. Its receipt `review.md` is 752 bytes, SHA-256 `ce541a33fa18c281552d9786c724c1db10d37aba4aeac10b0b30eb23ae4d278b`. The review verified the supplied PR14294 and private A2 artifact hashes, while preserving all unmerged, diagnostic and non-realtime boundaries.

Pulp PR 14299 at exact source head `a30e53f165a5eabb184b76d4f9d70cccc0ebb2aa` received a source-only Astra APPROVE. The final review receipt `review-final.md` is 2,426 bytes, SHA-256 `afef4d909acc5111844018bcab0edeadf3bc7cb0ff3a5ef6cecf073234371d70`. Astra found a nonblocking deterministic fault-injection coverage gap for reset failure and poisoning. Review-verdict is still failing, and the PR remains draft and unarmed. No build or test was run for this review. It provides no A2 realtime, SDK, physical-device, signing, or release qualification.

The 12:28 UTC scan (historical) recorded that TONE PR 43 had merged source `01dfdd93f87a8d3e6fa265c6ca0190b0202ef566` as `4fd27e8b99f5d00369ea64e840257650ac57f162`. PR 42 merged eligibility and status changes from `c72a392bb4ba0eaa452c9c3ab96049b984fd395b` as `ccfd02edc02f2e553fc6ba2491bad2e0713bef0d`. PR 45 had already steward-merged at 11:02:26 UTC in merge commit `65d0ddddf69d3388360314f6b2252da84074457c`, carrying source head `bdefe8fd2979d010c381101e8f61a26df6861528`. A later 12:32:43 UTC PR 48 observation, separate from the 12:28 scan, recorded draft head `410aff36808516b09ab810d51434a07968df6ab2` with a validator HOLD under repair as of 13:00 UTC. At that time, PR 46 was approved at exact head `2ddd159aa70728033c2dacea4dd07762f9762a7a` and steward-merged at `a6f24f70fd2b6e63632e3fd04001fd291f5a31e0` at 11:23:06 UTC. PR 44 was observed draft at historical head `40cff37bf0004954d22e3f82330b1330db54b248` during the 12:28 UTC scan. Repair commit `9208743d5a577a7b62392a4298f8df181b0aa5ea` was pushed at 12:28:23 UTC, followed by provenance repair commit `cf84c1c08db94630692b5788155ab59a0543d254`; PR 44 was still draft while that historical exact-head check ran. Astra reviewed the preceding head `752faebb88d6ccbf8ca47a0c69d022352f6bd2b1` and found three wording findings. The receipt is `astra-pr44-752fae-review-2-receipt.md`, 715 bytes, SHA-256 `d273468df78658a99b8ee5ca0bc590138d0844def1142a3b1d1bc1e19d27f079`. The historical `40cff37` snapshot recorded the signing-readiness inventory. That `cf84c1c` repair added refreshed wording and evidence. Astra approved exact head `cf84c1c08db94630692b5788155ab59a0543d254` with no actionable findings. The receipt is `review.md`, SHA-256 `b36602fea94ebcf78d15ae49323284a9e4d8285449043fa5beccea21e1809c84`. PR 44 was draft until its then-current checks were green. Astra reviewed exact head `d18b5c41d6f8f0acbbe34a452346c813044cb6e4` and found one low-severity wording finding. The receipt is `review.md`, SHA-256 `059a22bf711a80185b5381fcb3b2030a9af5275a2bf39a6021a63133889c0b7e`. PR 43's five-format receipt SHA-256 is `d36159951533b07c6599e044dd69eda7dc1d0dcd8c63db278559e47dbdf4914e`; its five-format index SHA-256 is `de3c88b6cacff9be6287869e2a2a22636372ab6d5db87014bb0ac6f155cf41dc`.
The 13:46 UTC historical scan found TONE PR 44 still draft at exact head `f1603cc5cfdc3f36ebc67237f4eda1c51da4d5fe`. CodeQL, Linux, Windows and the three Analyze checks are green, while native macOS acceptance remains queued. The exact-head Astra review is a HOLD at `review.md`, 2,774 bytes, SHA-256 `57e0c557d8ee9bf7c357ab1622e8dcc17efd3370c9f2730691fb50c8821f25a5`. TONE PR 48 is non-draft at exact head `4e9903b344e6eebc9794827492b9a932a784b783` with all seven checks green, but the standing review at that snapshot was a HOLD at that exact head. Its earlier Astra no-actionable note is superseded by the newer standing HOLD.

Pulp PR 14187 is draft and behind at `5dba434eb22c6397e3243e25af561723eeaa7f22`, with a failing review-verdict check. Pulp PR 14294 is draft and blocked at `8f5bf5d1098948c32dd3016046f7f404fa8824d8`, with a failing review-verdict check and Editor-host, Vellum SDK and other CI slices still in progress. A local repair commit `6080c9f015` adds release-profile watcher binding tests but is unpushed pending exact-head review. Its governed build is blocked before compile by the external Dawn lock mismatch expected `dd3b0b925d35c05198e8a0b322cc8cd665c003b50a4072058d69796b67fdf060` versus actual `9012e32207a540c5eaa8f60afb3377381a3d5de66d3fa57e5ae029ec57b494bc`. These are held source and SDK lanes, not publication permission.

The official Pulp v1.314.0 release is public, but its darwin-arm64 SDK candidate remains held for marker contamination and an absent A2 provider. The ZIP is 195,941,624 bytes with SHA-256 `77a806c92814960de02028c4baf679f8df19589683eda8af16090e99bcd64f44` and its inner SDK is 197,085,994 bytes with SHA-256 `e299ed1b8829f69ea34f3f18d14bd980b9c23766cda57e0ee2626822092c5ad9`. The inner `libpulp-format-core.a` marker scan fails with archive SHA-256 `691dc8776e6df12e8d74c870fa48753116f0f8d40a444610d43982a1a9fe32ef`, finding `watcher_loop`, `PULP_RELOAD_DEV_WATCHER_ACTIVE` and `PULP_RELOAD_LOGIC_PATH` markers. The M3 candidate scan transcript is `candidate-1314-tagged.log`, 2,908 bytes, SHA-256 `4be2dc6d3cb906fc4b37f664176c41d7741bd464fb0ac6210069b2ae5e486ecf`; it establishes the three marker hits. A separate official-release preflight at `official-release-preflight.log`, 3,865 bytes, SHA-256 `3fcb879885948f9a74f1ab67cb8859487709ac96246974e017c4c7bd7f20fe72`, found no A2 entry points in 25 GPU headers or public archive symbols, with 183 `DawnSharedIoProvider` lines and 0 A2 matches. The candidate remains held. Do not publish or build release bytes from it. The signed Pulp v1.314.0 tag object is `67ccc3b930f8810a82463410bdc4ff50fec9164d` at commit `865fb491d98940bb41e4355e4dd17d107dbcc040`. The official release is now public at https://github.com/Generous-Corp/pulp/releases/tag/v1.314.0 (release ID `498400988`, published 2026-12-26 12:45:39 UTC), but the darwin-arm64 SDK asset remains held because the marker scan above fails. The corrected Vellum 0.2.13 darwin-arm64 archive was independently downloaded at `vellum-sdk-0.2.13-darwin-arm64.tar.gz`, 75,520,545 bytes, SHA-256 `9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`, matching the v1.314 lock.

The Pulp-owned identity repair lane is `fix/a2-provider-identity-repair-20261226` at local head `5dba434eb22c6397e3243e25af561723eeaa7f22`. It carries only the six-file physical observer identity repair and does not close the remaining Astra findings. The Pulp owner must produce separate reviewed fixes and proving tests for A2 executable fixture binding, CPU prepared-slot membership, oversized logical tail bytes, the A2 fault-hook matrix, reset error-scope ordering, and lifecycle wildcard/incarnation invalidation. A historical Astra review of earlier source head `cda16503` is recorded at `review.md`, 9,147 bytes, SHA-256 `6b00f52a76202b4fac9f934f0231a52c1436608f83366413345e2fc9ce702f07`. It does not review successor head `5dba434eb22c6397e3243e25af561723eeaa7f22`, whose matching review remains unverified. These are concrete Pulp follow-up work items. TONE3000 ownership stops at tracking and release gating, and A2 realtime remains disabled until the provider owner supplies exact-head code, fault proofs, and independent review.

Pulp PR 14299 is now the first concrete follow-up, draft and unarmed at exact head `a30e53f165a5eabb184b76d4f9d70cccc0ebb2aa`, stacked on the identity lane. It moves A2 reset submission under the active error scopes and adds two-settled-reset coverage. The diff SHA-256 is `d02584982c21ab68a8340a6afe0908055127f5b4d0d6b4ea0478d758e76754ef`. Its focused build remains blocked before compile by the same Dawn lock mismatch, expected `dd3b0b925d35c05198e8a0b322cc8cd665c003b50a4072058d69796b67fdf060` versus observed `9012e32207a540c5eaa8f60afb3377381a3d5de66d3fa57e5ae029ec57b494bc`. This is source progress and a documented external build gate, not merged or qualified A2 support.

Pulp PR 14301 is a separate stacked draft and unarmed follow-up at exact head `41b357e53a92bca89e4533da6d3657ed68062820`. Its focused no-skip gate passed 4/4, and the integration control changed 77 to 1 while the failure control stayed 0 to 0. Governed gates remain blocked by missing VST3, AudioUnit and JSX dependencies plus the same Dawn lock mismatch. This is source/test evidence only. It has no physical-host or A2 realtime proof and has no review approval. An independent no-skip rerun passed 4/4 at 12:15 UTC. Its log is `pulp-no-skip-1215.log`, 506 bytes, SHA-256 `042cd565b8ec5eb813181d33ed6c3963dab3e34830f591294a34e18ca25ccceb`. This remains source proof only.

Pulp PR 14294 has a local source proof at exact head `8f5bf5d1098948c32dd3016046f7f404fa8824d8`. Its release-profile archive is 4,046,400 bytes, SHA-256 `e7b2357d5b4a7746079be3b173513376606244d483590b84a484ab02aaf1487c`, and clears all 18 forbidden markers. The development archive is 4,060,792 bytes, SHA-256 `dc06c1e6e2813baedfe879f0811b81dc2ccbd6af77bf0e668094bf8768500ca6`, and is rejected for `watcher_loop` markers as expected. The comparison log SHA-256 is `4f6cd52dc06f2d82d6e097e2b6a4d6b19a87ae5a3d9341ddcb73618aec72d7a4`. Dev CTest passed 5/5, editor proof passed 54 assertions across 5 cases, and shell proof passed 31 assertions across 4 cases. A prior note reported an Astra exact-head review of source head `8f5bf5d1098948c32dd3016046f7f404fa8824d8`; the original receipt was unavailable during this recovery, so that earlier review status is historical and unverified. A verified historical candidate review is available at `astra-14294-1176c.md`, 2,015 bytes, SHA-256 `c23b9cdd98d8a5d75b08475f071bf6f4415302615b04aabae87176845f5279c1`. It is context only and does not replace a current exact-head review. This remains source proof only, with no package, physical-host or A2 realtime qualification.

A private A2 integration candidate is local at commit `8a1adc4b7900477101448d183f49031e2ee56d6a`, tree `44b174d1e0896ae1f4c5e517b99b35a8f3f10800`. Its 8-file diff is 40,065 bytes, SHA-256 `07e2f733ca6014956cf7da83d6b5f81cc604874b9fec452c4f0e8ae069154607`, with +554/-22 lines. It is not pushed or reviewed, and a partial-skip weakness remains under analysis. Do not treat it as merged, approved or A2 realtime support. The mixed Catch2 wrapper incorrectly accepted 16 passed, 1 skipped and 335 assertions with exit code 0. Its log SHA-256 is `f8de7c20f50d445c9db0c43b2aed1bc272cc4b96776d029e2fab575acbebf3c5` and XML SHA-256 is `cccfffc3ba89d13de010b285ad0a1ed6bd531b3b52de349556fd43b58c698b45`. The initial wrapper acceptance was a historical failure. Integrated controls also passed CPU 577/33, Dawn 471/7 twice and CTest 5/5, while the swapped binary was rejected. Mixed and all-skipped controls exposed the partial-skip weakness, so this candidate remains under repair and unqualified. Astra's latest integration report has SHA-256 `52ba4131ed2f4a3c3defbba25d13687f653718d6d9da703025076fe18da8b8d4` and finds P1 mixed skip, P2 missed device-loss signal during scope collection, and P3 same-index slot replacement while the plan stays prepared. The strict wrapper now rejects mixed 16/17 with exit 2 and all-skipped with exit 1, while all-pass 334/16 and Dawn 471/7 succeed across six wrapper tests. The live wrapper SHA-256 is `50498e6876bb4ec472c01c3ae13755f781a502cd09ae25328f1b6f5dbe0e45de`. These remain unmerged and unqualified. A private A2 successor on M5 ref `fix/t3k-14187-integrated-1203` is commit `28471ac531fabdeb74c4282a477611fafee5efac`. The original loss injection was accepted with red-log SHA `82c83226c043814cc01e5ad1208fe27e048140eb95dc125afdd667b895093d71`; after-fix focused proof 124/2 has SHA `319f09e0824c598dd64a872a7158d393e1f70090339a628b0b4502235e5c39c5`. Replacement mutation still failed at line 527, with 39 assertions restored. Control SHA is `491ea49a461da380df6ac8b34ad21db78b7449d7ac8f90ce47de91c0a70fa186`. CPU 577/33, Dawn 554/8 twice and CTest 5/5 are recorded in log SHA `5caa9c8aa19583ba0b74b940f32757bd35c98976fdc9554c04642a05179f0a4b`; probe is 11,177,744 bytes, SHA `7075ee78016b9ea5af7376251243e28228e3172ef682e0034f9fb4d57968bdd9`. It is unpushed and unreviewed, with unregistered-wrapper and stale-generated-family issues remaining. Do not qualify it. The latest private A2 successor is commit `f5db7acf43db352d835e4f6a018a89637c727981`; it registered and regenerated the generated family, synced the 739-script inventory, and passed identity plus strict-skip CTest 2/2. The transcript SHA-256 is `000e2637389ed38c8f151a7183e847371351707f12e147c14fa5399332223529`. Its `.shipyard/changed-surface-families.toml` diff is +50/-0, 3,027 bytes, SHA-256 `729ddb3ecc434a4baaaa954396cd31959a9909817b362e06a97a9fe4c640c72e`; the combined generated input and registration diff is +63/-0, 4,490 bytes, SHA-256 `a3daf005d3f686b007b5065c0ab1e54e9a737424d3b4d22e34ea8a5fba8f9cd1`; and the bundle is 49,821 bytes, SHA-256 `5f947c5e9757dfb5cc83952a6e650feb3f89ff4d89c1298ac5dcc586d1b49415`. The lane synced 266 generated families and 739 interpreter tests, with 22 identity and 6 strict-skip Python tests plus CTest 2/2. Exact-head controls, governed gates and Astra review remain in progress. It is unpushed and unqualified, and A2 realtime remains disabled.

The local CPU and logical-tail repair is at Pulp commit `fef6ff0e47072a55150093d2b40c8f9cff575ca6`, with bundle SHA-256 `aecb0e7310ac250eb4581cce69e2e0027409a2584ad0e4f1f25d977eb8f59d47`. Its post-commit Release-O3 transcript SHA-256 is `034deefc1051c967d1788d3a888bf20c3a7c441a5666f86cc739ae4ceb7926b3`. The CPU proof passed 577/577 with log SHA-256 `5c155020e7d85778c1fe81cc07dcdb07e5f939455bbc9523634d3eb76bca0efe` and binary SHA-256 `8fc01e37e7699c96513f2f32b5804afb6c82f55b90916f8d610248e357905cdf`. The Dawn proof passed 367/367 with log SHA-256 `5fb9d917113fb47e7684cec83c9ca346c2d2cc75bb50c2670874892feef95f3d` and binary SHA-256 `c718360fbc2bc59461ccbc0704dbfcbed7a0eabe0586fcdb5abe96834081eda9`. Astra exact-head review is in progress. These are local source proofs only, not merged code, live-host evidence or realtime A2 qualification.

The A2 executable and fault-proof follow-up is local commit `f19c5c4d29a392ffe4236f40d9e083405cdbda60`, diff SHA-256 `58ef43562c755e43932d741248ded0b3df47fc5b16a932c2381c8dc486037d68`. It adds an A2-specific prelink and bound-identity fixture plus tests for `FailFirstA2HistoryFence` and `CancelA2ReadbackBeforeQueue`. Its focused build log is `pulp-a2-exec-fault-focused.log`, 22,853 bytes, SHA-256 `e6766e664b1fb4eb70848aad4957211513bcb725e6956f05f1f2c930ff72630a`. The build is blocked before compile by the exact Dawn lock mismatch. No PR or push exists yet, and this remains source preparation rather than merged or qualified A2 support.

The SDK marker repair is TONE PR 47, steward-merged at `d9c48c89ff90fa2a728318e13b59e0dc7a981c92`, carrying exact source head `878dd1477097cb0b430f482d898a97b646434b1f`. Astra's read-only receipt is `astra-878dd14.md`, 1,079 bytes, SHA-256 `5fc882327135bac6df078fd742a91ac8ee13436d9bfac9df3ab6c82ff2296463`, with no actionable findings. Its macOS focused run passed 75/75 tests with zero skips, transcript SHA-256 `c867f125eb9d60b8dbda0115468b855b13fc73a173009369fee205a44eb951b6`. The held Pulp 1.313.0 negative control rejected `watcher_loop` in `libpulp-format-core.a`, transcript SHA-256 `898cec9c6ed3ff4a62d8331aa19e0d9b67d88b9a073dcb1d76a6586b950dbfba`. PR 47 is validation hardening and does not make the held SDK eligible for publication. Its exact head had all checks green, including macOS acceptance, before steward admission. The exact Astra receipt remains SHA-256 `5fc882327135bac6df078fd742a91ac8ee13436d9bfac9df3ab6c82ff2296463`.
The private TONE hold commit `43c8dc031768756b217aaece322a4bcbfdd48b57` records rejection of the Pulp 1.313.0 arm64 SDK digest `6c792063343954555111e64afd88d8c7199a11a7bbfe3447460746793eea7532` and the Pulp v1.314.0 CI inner-SDK digest `e299ed1b8829f69ea34f3f18d14bd980b9c23766cda57e0ee2626822092c5ad9` under original and relabeled version controls. The v1.314.0 CI artifact is bound at the ZIP layer (195,941,624 bytes, SHA-256 `77a806c92814960de02028c4baf679f8df19589683eda8af16090e99bcd64f44`), inner-SDK layer (197,085,994 bytes, SHA-256 `e299ed1b8829f69ea34f3f18d14bd980b9c23766cda57e0ee2626822092c5ad9`) and `libpulp-format-core.a` layer (SHA-256 `691dc8776e6df12e8d74c870fa48753116f0f8d40a444610d43982a1a9fe32ef`). The exact candidate scan rejects `watcher_loop`, `PULP_RELOAD_DEV_WATCHER_ACTIVE` and `PULP_RELOAD_LOGIC_PATH`, and the GPU archive has no A2 provider. Its clean Astra receipt SHA-256 is `e9f842a6756956f3b98c5ef18502b8d4cd244511fa19b9f1eff1311811063a1a`, and the macOS test transcript passed 82/82 with SHA-256 `f6d03867c88e4eaa63626ab4fb60c227d98f1dac27fd1f11f017307cfaba8074`. This remains a hold and does not authorize publication.

Astra's fresh exact-head review of ledger commit `00c21a373e790ba3ff2b3f2f2e8f4ee20e19174a` found no actionable findings with 0.98 confidence. The persisted receipt is `pr44-astra-00c21a3.md`, 575 bytes, SHA-256 `cacef4ea7906312bb04e82113bb8239bb546e8fef01f7499f01f3a48ed7452ca`. The review was documentation-only and did not execute a build, launch a host, validate an SDK, sign or notarize an artifact, or establish live DAW behavior.

Synthetic manifest tests use placeholder identities. Separately, merged PR 43 inventoried five held Pulp 1.313.0 bundles from `e3e5515911d248cd495c6777af37df67ce1953dd`. All five were `prepared_only` with `live_host_verification` and `realtime_a2` false. No live verification is implied. The post-merge receipt SHA-256 is `d36159951533b07c6599e044dd69eda7dc1d0dcd8c63db278559e47dbdf4914e`; the inventory index SHA-256 is `de3c88b6cacff9be6287869e2a2a22636372ab6d5db87014bb0ac6f155cf41dc`.

The 11:16 UTC ledger-repair rerun passed 67 native-tools tests with zero skips. Its transcript is `ledger-repair-tests-1116.log`, 20,939 bytes, SHA-256 `081e2ce6c8ebd827061a3827be48776b6e80e2e8b4198022e09060b014b008b4`. This is synthetic receipt-handling evidence. The M5s host-readiness preflight at `host-readiness-1111.md`, 849 bytes, SHA-256 `51f7b9d90226fe28b786418424ff563b0b3af929b4b7332053ee180c90dc5c8a`, found signed Logic 13.0.1 and REAPER 7.86 installed and Pro Tools absent. Its scope is inventory only, with no plugin load or audio verification, so it is an external readiness observation rather than a live-host receipt. The 52-test host-preparation rerun is `host-prep-rerun-1112.log`, SHA-256 `5b1d17a527884451fa3b560b4b8ddf8804a4ec720c15699b4baad1adacbaeb13`, and explicitly keeps `prepared_only`, `live_host_verification: false` and `realtime_a2: false`.

Origin/main host-preparation inventory tests at merged PR46 head `a6f24f70fd2b6e63632e3fd04001fd291f5a31e0` passed 52/52 with exit code 0. Its transcript is `host-prep-tests-1211.log`, 16,970 bytes, SHA-256 `0e9840f4864098cab4377829ba8400d426d7c09333b971534e522cf0568aabae`. Generated manifests explicitly remain `prepared_only` with `live_host_verification=false` and `realtime_a2=false`; this is synthetic preparation evidence only.

A release-main rerun against merged TONE PR46 head `a6f24f70fd2b6e63632e3fd04001fd291f5a31e0` recorded 68 passed, 2 skipped (70 total) and exit code 0. Its transcript is `release-main-tests-1210.log`, 10,744 bytes, SHA-256 `287370302083f9b51ea97a47605e2604cc810be5ef745d0bc54f492f0a6b4f60`. This is synthetic release validation, not a package, signing, live-host or publication receipt.

An independent release-validation lane at 12:10 UTC passed 25 tests with exit code 0. Its transcript is `release-validation-1210.log`, 3,333 bytes, SHA-256 `23b8e9b47866ded1f8c18ba1670b73b81cc80c3b861d6a726523e8ed042ac4ca`. This remains synthetic/fixture validation and does not establish a signed package, notarization, live host load or publication.

The 12:03 UTC local synthetic release recheck on source head `6b6bfa02c6ed0a5b55443bcaaf177c9ad151557a` passed 68 validator tests with 2 documented skips and exit code 0. Its transcript is `ledger-recheck-1203.log`, 563 bytes, SHA-256 `9cdf8b6a38dc2819b7c4c58a5c09c615320322047f7be6c9b00a44dbb0de4c77`. The 12:22 UTC rerun on source head `4cbb31f348b3cbf1ce22423d998b2f32af178593` passed the same 68 tests with 2 skips. Its transcript is `ledger-recheck-1222.log`, 534 bytes, SHA-256 `23367862c6ed54b4623012996d4ddcc5098df06443fc532d476c31803af755f6`. The 12:24 UTC rerun on source head `0f384c82a0160bd475d20e0cbc474a20adf1fcb6` passed 68 tests with 2 skips. Its transcript is `ledger-recheck-1224.log`, 534 bytes, SHA-256 `c43909476e4ad4061f42458fd0ae5f8600f075b0118ed761e50808c83fa57d06`. The 12:26 UTC focused rerun on source head `40cff37bf0004954d22e3f82330b1330db54b248` passed 68 tests with 2 skips (70 total). Its transcript is `ledger-recheck-1226.log`, 10,744 bytes, SHA-256 `f70a873275379c20949d7d7047f41d5784110b57c48edeb96cc7f86d0ffddd63`. These runs did not build, sign, notarize, install or publish a release package. The focused repair rerun on source head `cf84c1c08db94630692b5788155ab59a0543d254` with `PYTHONPATH=tools/release` also ran 70 tests, 68 passed and 2 skipped, at exit 0. Its 10,744-byte transcript is `ledger-final-tests-1245.log`, SHA-256 `3566b265fee7e0804657f0f4e6af3bafbb2e24e0192dfaaee4035c9fa3af0fc7`. A 13:07 UTC rerun after the Pulp release-status correction ran 68 tests, 66 passed and 2 skipped, at exit 0 against ledger commit `6854c67b23a3f57f1b172197a0f14596d34fceb3`. Its transcript is `validator.log`, SHA-256 `e385fdfbf5e99ef5b92ca525d45e2da57bf6a8da57fabf2fcd94deff69ac2a5d`. A 13:25 UTC rerun after the M5 fallback note ran 68 tests, 66 passed and 2 skipped, at exit 0. Its transcript is `validator.log`, SHA-256 `9ca9e65ae2a1e87eece4ae7e01e0aac511225b99960e7225366d608baf10fda7`. A bounded macOS CI wait hit ENOSPC before disk recovery. Only already-trashed temporary build directories were removed, and `df -h /` then reported 24 GiB available.

The 11:32 UTC release-validator rerun recorded 68 passed, 2 skipped (70 total) and exit code 0. Its transcript is `release-validator-1132.log`, SHA-256 `72db47ecde7364e08f57d73e30aececff9c7c2519e0dc9b3e099643ebd53f592`. The run exercised synthetic fixtures and negative controls, including held-SDK rejection. It did not build, sign, notarize, install or publish a release package, and it does not change the held SDK or live-host gates.

A separate M5 host inventory at `host-readiness-m5-1127.md`, 1,054 bytes, SHA-256 `d899cd44225121722555f43f6823546c508a34ce583a5314b2212cc6319d03d9`, found signed Logic Pro 13.0.1, REAPER 7.86.0_f6d0464u and Pro Tools 26.4.1.179/26.4.1d179 on the M5 laptop. This is inventory-only readiness evidence and does not establish plugin load, audio execution or any live-host release receipt.
The 13:19 UTC read-only M5 host inventory is `host-inventory-1319.md`, 985 bytes, SHA-256 `f99480f45e8d76b873ca486d5c4120ff56df0cf9bdb6f5f63420e340e4fd5403`. On M5s and the M5 laptop it checked four named system-wide paths only and found no TONE3000 component, VST3, CLAP or AAX payload there. It did not inspect user-level paths. This is read-only readiness evidence, not live-host verification.
A separate 13:25 UTC inventory at `host-preview-inventory-1325.md`, 5,434 bytes, SHA-256 `5ef839a61ab1e5a12fbcbc252ae7efc0cf55b1da4fd107f60c339d71833ea4e5`, found `TONE3000 Native Preview` bundles on the hosts. Those are distinct preview/prepared bytes and are not live v0.0.4 payload or host receipts.

At 11:43 UTC, the M5 ownership scan observed workspace `55E23091-2959-4880-9955-13FD91499808` active while its Claude cwd was `drain-lead-2`; Codex TONE sessions last updated 2026-12-25 21:03 UTC. This historical scan found no live TONE-specific M5 agent or log activity. Host and signing inventories remain readiness-only, with no live Logic, REAPER or Pro Tools receipts.
The recovered M5s workspace `55E23091-2959-4880-9955-13FD91499808` on surface `1000290001` was observed paused after a Claude 503 in that historical scan. A later Codex fallback PR4 head `6dff22b3f7af4260a966e7bf2acad9d698a4703e` is `prepared_only` with `realtime_a2=false`; it has no publication, signing or install evidence and is not a release artifact.
M5s Vellum source proofs are recorded at `vellum-release-legs-test-recovered-1322.log`, 18,103 bytes, SHA-256 `4a5274d995a6b450b5a2ec7b321fb646057e674fd3205297885d14456121158f` (109 tests), and `vellum-editor-async-tests-recovered-1322.log`, 1,750 bytes, SHA-256 `554c133253474ad4ddac171420b7f66e82b91d181a1aee0fad9ec433787835e6` (6 tests). These are source/unit proofs only and do not establish a live host or shipped SDK.

The M5 signing-readiness inventory at `signing-readiness-m5-1133.md`, 1,593 bytes, SHA-256 `d8e00aa4b60e2f39cb63567198bee1f9b77666524dceb6f423db5782cb0d5260`, found Apple `codesign`, `xcrun`, `stapler`, `notarytool`, Developer ID Application identity `D10A184D5A207EAA926955447DC27E2AD965DFB8` and `/usr/local/bin/iloktool` version 6.0.1 GM. This confirms tool readiness only. No signing, notarization, stapling or Gatekeeper action has been performed.
A 13:31 UTC signing-readiness receipt is `signing-readiness-1331.md`, 2,624 bytes, SHA-256 `229ed3b323d69131ae9f95f910c3de7e20c5194cfa8b51c41070c78d91d3a9dd`. It confirms Developer ID, notarytool, stapler and iloktool availability on M3 and the M5 laptop only. No signing, notarization, stapling, installation or Gatekeeper verification has occurred.

At the 2026-12-26 10:00 UTC recovery pass, the recovered M5s editor-contract lane was
reviewed at exact head 8883640b6d27bbd4ecf4a8bb90fa0a7a6ac44b7d. Astra found one
documentation ambiguity about prepared_only. That wording was repaired and carried
through the merged five-format manifest lane. The focused proof passed 49 host
contract tests, 68 release-validator tests with 2 skips and 2 checklist tests.
The final test transcript SHA-256 is
1fe1e2a0bb42f12a67e4cdfca8ef660558859a4a8a9d819a953de4c8d1efc6bf. This historical contract evidence is retained for context only and is not used by a current release gate.
TONE PR 43 is steward-merged at `4fd27e8b99f5d00369ea64e840257650ac57f162`,
carrying exact source head `01dfdd93f87a8d3e6fa265c6ca0190b0202ef566`. This
remains contract evidence only. It does not establish live-host verification or
A2 realtime support.

At the 2026-12-26 08:37 UTC recovery pass, v0.0.4 is still not public. TONE
PR 38 merged at `06845602e6c0625dbe639f9bf96343d4ee32dd1b` after exact-head
Astra approval. The generic SDK hold-list rule is now on main, while the held
archive digest remains separate data and remains excluded from publication.

TONE PR 30 is steward-merged at
`b1a025aaad2f40db65669e5c2bcfbeaa97eaa5bb`, carrying exact reviewed head
`6682d9434025cc1e14b658bf58dd37dcaddd1904`. Its 49-test Python matrix passed
on Python 3.12.13, 3.14.6 and the default Python lane. Transcript SHA-256
values are `29f8a3da58c27374f21f7d532979cf97760f3a18d7c3a5398bfef3359645e86f`,
`d71a9d16e00ef6aa0d7ab7a0e01f966ebddff3f48ede7d6ada99eddbed72c675`, and
`e599079c0279dc59f6afd6b3798748cc37394a31877f5373dd1712fb68738d27`.
This is source and test evidence only. It does not establish a release SDK or
live-host verification.

The private A2 ownership repair at Pulp commit
`0d5737cb9d73704d6b42605e058b63db1ec7e6f9` passed 9/9 lifecycle cases,
1,393/1,393 assertions, and zero skips in the independent M3 proof. Its exact
binary SHA-256 is
`9bdc370794d6ca9e68ee292ad3b9d167b2d1e7521709d597c6e34ad8afaf2e4d`.
This remains private diagnostic evidence. A2 realtime support stays disabled.

A later recovery note reported that the replacement M5s Claude session was alive and building, but this is a historical coordination report. It still had held Vellum SDK staging and no live editor/grouped receipt. The user-provided session identity is workspace `1000290000`, surface `1000290001`. The queued ownership handoff remained unacknowledged.

No eligible corrected official SDK, clean five-format package, signed or
notarized v0.0.4 artifact, live Logic/REAPER/Pro Tools receipt, or public
publication exists yet.

This reconciliation was carried by [TONE PR 40](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/40),
which steward-merged at `aed3e90af87dd5620573b761142501f6c5b201e7` carrying exact
head `be0e1ad5c26521c08dbcebc2ff5f3313453ae297`. Packaging audit [TONE PR 41](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/41)
steward-merged at `70c5ef82934b83437a5b13d5fedcd8b4fcdce1dd` carrying exact
head `d37b5f3f31f9fce42da374cccccca1b71ab8694b`. The validator rejects held
Pulp 1.313.0 version and digest `6c792063343954555111e64afd88d8c7199a11a7bbfe3447460746793eea7532`.
The pre-admission focused run completed 68 total tests with 66 passed and 2 skipped on Python 3.15.2, with transcript SHA-256 `c4ab4e4e80d1393b12a7c3702028fbb4879f89e6b66538add08dfcadb2de82ba`. This receipt predates steward admission by 37 minutes. These are gate repairs only and do not make the held SDK eligible for publication.

Fresh Astra review of the private A2 repair
`0d5737cb9d73704d6b42605e058b63db1ec7e6f9` found no actionable source defect.
The corroborated proof remains 36 ownership assertions, 1,056 fault assertions
and 1,393 randomized assertions, with binary SHA-256
`9bdc370794d6ca9e68ee292ad3b9d167b2d1e7521709d597c6e34ad8afaf2e4d`.
Astra did not execute the build, and this evidence establishes neither a
physical-device result nor A2 realtime support.

Host-rate and matrix work has an additional private repair at
`2e43d3ffd3842c4451bebfaefa96b0e8b1f51fad`. Its worker and matrix suites passed
30 matrix and 16 worker tests on Python 3.9.6, 3.12.13 and 3.14.6. A forced-
unavailable 44.1 kHz / 127-frame serial readmission mismatch remains under
isolation, so no release gate is promoted from this work.

The same repair received a fresh Astra matrix review with no actionable
findings. The review receipt SHA-256 is
`665e6503273198ecd42b119b9ac90938a334bded842c19891c8e510def0c8505`.

## Release plan

| Gate | Evidence | Remaining work |
| --- | --- | --- |
| Pulp A2 | [Provider contract](https://github.com/Generous-Corp/pulp/pull/14187) is open. Controlled synthetic Lite and Full tests delivered 22 of 22 GPU blocks each. Both paced runs delivered zero of 254. A2 stays off in the product. | Land the reviewed provider and verify model-specific equivalence, reset, isolation, fallback and deadlines. Blocking readback supplies no realtime evidence. |
| Eligibility and authentication | [Eligibility](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/16) and [authentication](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/15) merged. The M3 diagnostic passed 119 eligibility assertions. | Verify the actual control, reason text, explicit CPU selection, unavailable provider, persistence and logout in each live host. |
| Host rates | [Rate changes](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/17) merged. The [96 kHz converter repair](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/33) merged. The private headless run passed at all three rates. | Repeat impulse, tail, latency, fallback and restore on the release SDK and in the three hosts. |
| Independent matrix | [Harness](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/18) merged. [Receipt checks](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/24) [merged](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/73c1919c89101216a9116c808be82728907422c6). [Deadline and fixture checks](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/28) merged. All six cells passed on the private A1 build with scoped Mach scheduling. Earlier builds missed deadlines or substituted CPU audio. | Repeat on the release SDK with one and four independent instances at 32, 64 and 128 frames with CPU/GPU/GPU/CPU order. Require A/A agreement, per-lane residual at or below −95 dBFS, p95 callback duration within the buffer budget (0.667, 1.333 or 2.667 ms at 48 kHz, rounded here), zero deadline misses and zero unexpected fallbacks. |
| Editor and grouped execution | Vellum 0.2.13 includes [Dawn initialization](https://github.com/Generous-Corp/vellum/pull/1606) and [mixed-provider isolation](https://github.com/Generous-Corp/vellum/pull/1627). Neither proves the reported Logic warning has cleared. The Vellum owner retains the editor and grouped work. | Verify editor open, close, reopen and multi-instance behavior in Logic, REAPER and Pro Tools. Keep editor rendering separate from audio acceleration. |
| SDK | [Vellum 0.2.13](https://github.com/Generous-Corp/vellum/releases/tag/v0.2.13) is pinned by [Pulp's merged update](https://github.com/Generous-Corp/pulp/pull/14270). The [macOS shipping issue](https://github.com/Generous-Corp/pulp/issues/14167) is open. | Hold Pulp 1.309.0 through 1.315.0, including 1.314.1. The 1.313.0 provider is clean but the static format archive still contains development markers. Require an official release containing the reviewed A2 implementation. Verify the tag, source commit, lock, Pulp and Vellum archive digests, AAX identity and the actual headers, libraries and provider used. Repeat shipping scans on the complete SDK, provider and products. Exclude source installs. |
| Packaging | [Validator](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/20), [checklist](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/21), [PACE policy](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/25) and [bundle reads](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/29) merged. | The [arm64 validator](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/34) merged. Rebuild clean Standalone, AUv2, VST3, CLAP and AAX, verify all component bills of materials and bind executable and archive hashes. |
| Signing and live tests | No eligible signed package was verified in this snapshot. Prepared manifests are inventories only. | Verify PACE on AAX, strict Developer ID signatures, notarization acceptance, stapling and Gatekeeper. Match the installed bytes to the final payload and loaded modules. Collect separate Standalone, Logic AUv2, REAPER VST3, REAPER CLAP and Pro Tools AAX receipts. |
| Publication | No eligible release has passed the final review. | Obtain independent release review of the final source, package and receipts. Publish only those verified bytes and verify the public URL, SHA-256, source commit, SDK, Pulp and Vellum versions. |

## Recovery and next actions

The [verified main commit](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/1bde8c49050c85432572d8680e054ea0b808a5e2)
included the [A2 importer](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/26),
the deadline harness and the 96 kHz converter. The [rate checker](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/30)
was steward-merged at `b1a025aaad2f40db65669e5c2bcfbeaa97eaa5bb` carrying exact
head `6682d9434025cc1e14b658bf58dd37dcaddd1904`. The [renderer restore change](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/35)
merged at `36d03f5a2a5ba878eb8ed0029857e354a373a5f6`. The [ownership plan](https://github.com/danielraffel/pulp-planning/blob/main/architecture/2026-12-24-tone3000-gpu-release-goal.md)
assigns the editor and grouped execution to M5s. No live editor or grouped receipt
exists.

### Official SDK investigation

- [Pulp 1.313.0](https://github.com/Generous-Corp/pulp/releases/tag/v1.313.0)
  matches the [tagged source](https://github.com/Generous-Corp/pulp/commit/d7d72625dba68845680594aa26109bf8af814ce5).
  The 197,058,147-byte arm64 SDK tarball from the release job matches
  the published asset digest `6c792063343954555111e64afd88d8c7199a11a7bbfe3447460746793eea7532`.
  The 75,520,545-byte Vellum 0.2.13 archive matches the lock and bundled
  record at `9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`.
  The SDK preflight compared all 7,342 entries with the extracted tree.
  Its 467-byte log hashes to `64f583534f8a0ef5a2b9d50c060b5694bd24fba7090add02ebc78e76a2d8ca02`.
- The tagged scanner cleared all 18 markers for the Vellum provider,
  GPU audio archive and wgpu dylib. The 752-byte scan log SHA-256 is
  `a0aaa77293063adda9e38c6e2eaeaf28d7f6f7bcfe76fe47b001aa875d2c4ae3`.
  A broader scan found `watcher_loop`, `PULP_RELOAD_DEV_WATCHER_ACTIVE` and
  `PULP_RELOAD_LOGIC_PATH` in the 4,028,536-byte `libpulp-format-core.a`,
  SHA-256 `0677adf425d810bf7502a51c7d5cbb629cf1268d06b7bafa23f5aa6c6397c6fc`.
  All three hits came from `reloadable_editor_shell.cpp.o`. Of 95 primary libraries,
  91 cleared both checks. Two empty archives and one anchor library lacked
  conclusive symbol evidence. The 15,145-byte inventory has SHA-256
  `3660bfe9c7dea15dc59a9947caa63bcf89152f790e33acf7810789ba0ff520f9`.
  Keep 1.313.0 out of publication. The SDK also lacks the new A2 provider.
- The [SDK provenance PR](https://github.com/Generous-Corp/pulp/pull/14279)
  remains a draft. Local successor `c7a686966627b7fcfc01d593b7115d1497438510`
  returned zero from the M3 gates with 33 checks unavailable. The log hashes to
  `35cd4d96521ffee4a82f00cf902f258903724f3637fcfabd961ab93fea52aec3`.
  The next private commit `ad10012abf1eb694f6c2a998b37a15f97ab67fb3`
  passed both readers on the real release marker. Review still found different
  Vellum inventory requirements at package load and bundle attachment for source installs.
- At local packaging test commit `29dea715f36742d629d4b4d91d10b40b09be116d`,
  the clean macOS SSH run passed all 122 tests without skips. The 11,723-byte
  transcript hashes to `90740c97c78de5f72da908d1c56b33f57591bf5b0afa261856e7f595e1bc8766`.
  These tests use fixtures. No signed product was accepted.

### Held SDK link diagnostic

[Clean TONE3000 source](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/e3e5515911d248cd495c6777af37df67ce1953dd)
linked all five formats with the held 1.313.0 SDK. All five executables and
their five bundled providers cleared the 18-marker scan. The provider SHA-256
was `8ec77457224ea5eaab4c15b063ab595116709523f3c260a67603831483b2576c`.
The 5,551-byte diagnostic inventory hashes to
`1a253f07b1694df0efa9d2222e90803ba7289d86b9906bb89cc151187e527303`.
No distribution signing, installation or live verification used these bytes.

| Diagnostic executable | Bytes | SHA-256 |
| --- | --- | --- |
| Standalone | 6,976,696 | `f85ccb0a10254640e892bb0a70d63b458ebef63d4974f219dba4a8a2b20270f7` |
| AU | 5,283,736 | `7e2c53e1f4f9232b47328ffb9834990bd1779ee0bef526e7753606d149f58431` |
| VST3 | 5,351,288 | `d7c4dd2bd8fd36c821c8761cbd7042d58ef1b3160b57834a8f9e1e01f42c363b` |
| CLAP | 5,344,856 | `df2ae5eaa2636954005d8f41bed6f3087fbce4ea665d0dfe4f79ded8f0886e2f` |
| AAX | 6,051,560 | `a14b4c49baacfb8272c9db09cc34b7ecb42d5e5c407e6fce2ce8b144589448d4` |

The local plist repair at `52b5751d0b08a6618f2967f97b3debad72e24696`
passed 65 macOS tests with no skips. The transcript hashes to
`d9a09dca63a0a44933851d54e4a8383c5e6076d91fafcc87936d301bc87e3d80`. This
is synthetic receipt-handling evidence. Follow the [five-format checklist](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/main/docs/release-v0.0.4-checklist.md#live-host-receipts)
for sign-in, persistence, logout, editor, DSP, identity and all three rates. No
prepared manifest substitutes for a live Logic, REAPER or Pro Tools receipt.

### Private A1 rate and independent matrix results

The M3 run `a1-vellum-0637` used local TONE3000
`a8942a3b78f01a59638893c64f53fefff5402167` and a development SDK
with the GPU audio library and headers from Pulp
`465b4a6df1e647b8b962adf42ac997d1a6a93fbf` and Vellum 0.2.13.
The 1,391,848-byte GPU audio library hashes to
`334d3db019081b3d30d6c69eb153923b0fa6bee8c492b3034e633a7dce319334`.
The 265,976-byte rate receipt hashes to `3d7f7dc35f104a342fdea08f04214cbca13d3245f6d5b360a58e5954baa82fe4`.
The 8,248,440-byte renderer hashes to
`2898fe5d6c716abda4d98ae14f3813611e3c0c36d512f9af7a7e31dad5803d3e`.
At 44.1, 48 and 96 kHz, respectively, the impulse and tail comparisons
covered 88,200, 96,000 and 192,000 frames, peaked at −114.95, −128.75 and
−104.91 dBFS and reported 382, 384 and 844 frames of latency. Each delivered
748 GPU blocks without misses or fallbacks.

The matrix used the same model and input as the earlier matrix below and
the opt-in Mach scheduling policy for the benchmark thread. The 8,249,768-byte
paced renderer hashes to `8245f71a09543b7d24b742fdfcb2f0501386889a9feef5b186169662744e6a31`.
The 37,412-byte matrix receipt hashes to `75c44107df32f01c5c98e7a5397693fd038a62076e717fbea2cd57b28777527d`.
All 24 runs restored the thread policy. Independent rechecking covered
424,424 timing rows and 194 files across both runs. The 31,628-byte checksum
list hashes to `8722894bcd78777a19a9f3b7080a98b74f54040cb56846168fefa4276c71b8d1`.

| Instances | Frames | Callback p95 in µs, CPU / GPU / GPU / CPU |
| --- | --- | --- |
| 1 | 32 | 62.46 / 3.46 / 4.46 / 63.67 |
| 1 | 64 | 124.25 / 7.00 / 7.17 / 124.54 |
| 1 | 128 | 459.33 / 9.38 / 8.25 / 457.46 |
| 4 | 32 | 236.79 / 10.71 / 10.79 / 241.17 |
| 4 | 64 | 506.17 / 17.00 / 16.25 / 512.92 |
| 4 | 128 | 879.01 / 23.04 / 26.38 / 1009.00 |

All lanes matched their own repeat. Peak residuals were −100.85, −100.51,
−100.67 and −100.60 dBFS over 969,722 aligned frames. Each GPU lane delivered
7,576 blocks with 384 frames of latency. There were zero scheduled misses,
callback overruns and CPU substitutions. These results apply to this private
A1 source combination only. Repeat after the numerical fixes and on the official SDK.

An earlier scheduling run had zero scheduled misses but three substitutions
on the third lane in the second four-instance GPU run at 64 frames. It
failed A/A. Its 66,519-byte diagnostic hashes to
`f9432c25dc4e49ecc496263a2a730732341bdb531b5d0025a872023d63461e5a`.

### Earlier private M3 diagnostics

These runs used TONE3000 `395a14dfe471247e8e8cda123a2703b9c19afa8e`,
Pulp `c52ff8cf53c330a88c4da3a7a824140908c3db0e`, Vellum 0.2.13
and a non-distributable source build. The 8,248,296-byte renderer hashes to
`d19662d75f98902af1ac4bb7e51f937fddeb05cbff2c050b617790c7b11d0d21`.
The M3 receipt root is `a1-telemetry-0616`.

The 265,655-byte headless rate receipt `rates/summary.json` hashes to
`916055b3a4e515b607f5adf2d768ae4098fe6b7c2656e9f7733785c3114976cd`.
The restored impulse and tail tests used 128-frame callbacks.

| Host rate (Hz) | Compared frames | Peak (dBFS) | Latency (frames) | GPU blocks | Misses | Fallbacks |
| --- | --- | --- | --- | --- | --- | --- |
| 44100 | 88200 | -114.95 | 382 | 748 | 0 | 0 |
| 48000 | 96000 | -128.75 | 384 | 748 | 0 | 0 |
| 96000 | 192000 | -104.91 | 844 | 748 | 0 | 0 |

The 56,240-byte independent matrix receipt `all-cells/diagnostic.json`
has SHA-256 `b563b163beb20097d2e7cf1790f722452526329e47e9a248b28b6d3375cdfcad`.
The model and input WAV hashes are
`ceb53469a19ce278e2235da982ae676cb8d5451a8de22a7ecc7a2617d07224d1` and
`dc83b0f90c0ee5032cd4147c20532296ec4e2d7a742dcf1ff57ce32134a52f80`.
Columns use CPU, GPU, GPU, CPU order at 48 kHz.

| Instances | Frames | Callback p95 (µs) | Scheduled misses | Callback overruns |
| --- | --- | --- | --- | --- |
| 1 | 32 | 72.12 / 3.75 / 3.72 / 80.92 | 4 / 0 / 2 / 11 | 0 / 0 / 0 / 2 |
| 1 | 64 | 145.21 / 8.67 / 6.83 / 136.13 | 0 / 0 / 0 / 0 | 0 / 0 / 0 / 0 |
| 1 | 128 | 501.92 / 10.71 / 8.25 / 500.64 | 0 / 0 / 0 / 0 | 0 / 0 / 0 / 0 |
| 4 | 32 | 274.46 / 33.00 / 28.33 / 274.21 | 19 / 0 / 0 / 3 | 6 / 0 / 0 / 3 |
| 4 | 64 | 487.21 / 112.39 / 86.39 / 461.63 | 1 / 10 / 4 / 6 | 1 / 9 / 3 / 3 |
| 4 | 128 | 999.67 / 36.79 / 43.75 / 864.75 | 4 / 0 / 0 / 0 | 3 / 0 / 0 / 0 |

A/A matched on each lane. The peak residuals were −100.83, −100.52,
−100.67 and −100.60 dBFS over 969,722 aligned frames. Each GPU run
delivered 7,576 blocks per lane, with 384 frames of delay and no fallbacks.
**The matrix failed on deadlines.** Keep original raw scheduling and
callback timings when testing audio-thread policy. Rerun against the
approved SDK and independently verify live hosts.

### Open implementation findings

- Private Pulp format repair `332c1500e6e82c93ff80b04f36039070998e64f8`
  passed the four shipping scan gates on the 4,046,480-byte release-profile
  archive, SHA-256 `a7ff9cc7d65641cebbcc89d94ea83db4b8ff510b6313f9d6965308177e775d70`,
  and installed consumer. The development control failed as required.
  Reload checks passed 33 assertions in five cases. The build used the
  in-tree Pulp UI. The official Vellum-mode SDK gate stays open.
- Private TONE3000 `608f8a22784a2e029f62de98eb6c936ffd519f7a` compared
  the real A2 capture with SHA-256
  `2d2d744516dc0197737a2c5001010429692d4cb20d72b08264781de626fcf4ca`
  against a provider-disabled Pulp build based on
  `f3f46cf413e7bb3730f06e8d9122cf6fcd59f627`. Cold scalar peaks differed by
  0.0641502 (Lite) and 0.0601436 (Full). After 50 silent 128-frame blocks,
  the maximum difference over 16,384 samples per tier was 8.9407 × 10⁻⁸.
  The 8,011-byte report hashes to
  `cf3c9373616855e905f133e10e31f2dffbace41eb8e344c32de5e7ba0d80368a`.
  Verify matched prewarm on the actual GPU path.
- Private worker commit `9846aa37da4c249d81b48eafff6175d0732fb749`
  separated offline deliveries and passed the playback, bounce and return
  control without re-preparation. The 7,311-byte transcript hashes to
  `257d625554219eb209ab85a901b4d0c300a0bca0f9946d4b68bc0513b5d00053`.
  After the bounce the GPU remained fenced as required by this SDK.


- A2 adapter repair `86f3655bb407406cd12931147b0fa8e65a0c1057` addressed
  backend ownership and delivery accounting. The tests used synthetic temporal
  weights for both tiers and an off-callback wait for controlled publication.
  They establish no actual-capture GPU parity. Metal passed 36,023 assertions
  in 135 cases. GPU-disabled passed 31,686 in 121 cases. Each model delivered
  22 of 22 controlled blocks and 21 GPU plus one CPU block under forced
  underflow. Maximum absolute error was 3 × 10⁻⁸. At 48 kHz and 64 frames,
  each paced trial delivered zero GPU blocks after two priming callbacks.
  All 254 due blocks used CPU. The 2,054-byte timing summary hashes to
  `c7206535c94f5ecc80a376afba3bcdedf06288ff9c9eb763e62d64b246a7d051`.
  Parallelize the serial kernel and verify actual deadlines before considering opt-in.
- Worker test commit `9bbe01f8a89415d83fed3272dacb0969d915bf61` supplies
  an explicit realtime context to paced headless callbacks. The prior host
  overload rendered offline. On M3 each of 32, 64 and 128 frames delivered
  all 766 due GPU blocks. The intentional burst produced 30 double misses.
  The 5,845-byte transcript hashes to
  `98cd26918831535ff6a51f2c9de2e7c69b99f598ef701c0aa49ef5c6d59f148d`.
  Resolve converted block limits, deferred retirement and
  per-stage receipt validation before advancing the worker draft.

### Previous implementation checkpoints

- The private A2 contract successor `87338100c1df16271292c866aa2b84840c7b548c`
  fixes stale sequence and causal history after reprime. The regression
  failed before the change. The focused A2 suite passed 156 assertions
  in 10 cases afterward. Full gates and independent review are separate.
- The adapter at `206a1e5a815c161a88d860ee91eced5b3990ced7` fixed session
  creation. The direct provider passed 3,841 assertions in 12 cases.
  The factory test passed 17 assertions but delivered **zero GPU callbacks**.
  Review found that a non-owner could release a live backend. Require
  owner isolation, positive Lite and Full deliveries, causal equivalence
  under fallback, watchdog progress and a fresh GPU-disabled build.
  The 3,534-byte M3 summary hashes to
  `ba4e289699ac5c850e44da845df07001e3b10d85ca23e98674a135e893c8a704`.
- The [worker PR](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/27)
  is still a draft. Local `3163a727b14efabff1ff8bae7d861b72320d57ef` fixed
  CPU-only setup and silent miss accounting. The 6,265-byte M3 receipt
  hashes to `14e459ac80ce0187306ea7c9497d8ab72f5a3fc3acf0445dea4890d8f3bdf7f4`.
  Review requires offline and large-block safety, bypass teardown,
  accurate degraded status and deterministic rejection of silent misses.
- Renderer commit `0c7e0f9cc6b556f1020b5f1e926990d2652c81ad` rejects
  aliases of both restore inputs and collisions between outputs. The old
  renderer overwrote the test WAV. The repair passed 8,193-frame comparisons,
  the complete 1,200-frame fade and direct T3R2/T3R3 settings checks on M3.
  The 8,224,840-byte renderer hashes to
  `0dd95632cd8c1b5dd2f0c2b2d9886ae379335848709c13db093be18e4fb52e3b`.
  The 2,620-byte log hashes to `a8c3ff92476e7e1e0b0eb1c1e621a27d7aed1a5545c8aed621a03586d237e72f`.
  Restoring a GPU request does not prove GPU delivery.

### Earlier observations

- Local Pulp commit `0e7ac32cde399180281ceebaccd8c6714ffa5913` passed
  3,554 assertions in 73 transport cases and 61,110 assertions in the private
  GPU group (188 passed, one provider-disabled case skipped). The 95-target
  census passed. In the private M5 log directory
  `recovered-0312`, the 6,212-byte
  `pulp14187-0e7ac32-focused-tests.log` has SHA-256
  `1e0b43318abe1f6fb30595447ff9b63dc958305d15fd6dede2339d45086afd14`.
  The 117-byte `pulp14187-0e7ac32-census.log` hashes to
  `c1890a1e755dce53c42357d50509c8b281c9e62749b66f7adffc5a78b269c11e`.
  These are focused tests on a local successor of the PR.
- Separate private A2 adapter commit `73f35ebb38e671483b68fb8d11f9e3c526880105`
  moved the session out of the creation result before checking that result.
  The success predicate then failed. Require direct GPU deliveries with the
  real Lite and Full paths, an independent CPU oracle, fault recovery and
  a Dawn-disabled link test. Keep A2 off in the product.
- The M3 generic A1 control used TONE3000 `837da15b6ef33c9f5828f5bd962512b2a865c855`,
  Pulp audio `b3d8a10b979d4664c005b90a97da8935d9299ad0` and Vellum 0.2.13
  from a private source build. The 8,224,104-byte renderer SHA-256 was
  `0f403104a8c28077a70175f0980f4d3ed73046e43fd5d8642aa374d73d77cc13`.
  Each restored 128-frame run covered two seconds. The peak residuals were
  −103.08, −117.14 and −96.94 dBFS at 44.1, 48 and 96 kHz respectively.
  GPU latency was 382, 384 and 844 host frames including conversion.
  Each GPU log reported 748 GPU blocks, zero fallback blocks and zero
  scheduled misses. The 3,242-byte M3 receipt
  `a1-integrated-0549/rate-baseline/diagnostics.json`
  hashes to `715ef237137855ba706d326f39491ffbe9c56882afd48444b5cfa954b23deb0d`.
  The provider dropped the requested arithmetic mode during setup.
  Repeat this control with verified kernel selection, the full recording and
  a qualified SDK before drawing any release conclusion.
- The previous renderer rejected a valid T3R2 rig during preparation.
  Local tests at `a16f382f11836caac34f71dd4daaf38b52dc1476` restored
  T3R2 and T3R3 rigs and compared all 8,193 frames of the GPU-requested
  seed and restore with zero peak difference. A saved preference alone
  cannot establish GPU delivery. The M3 transcript
  `restore-canonical-0607/compact.log`
  is 1,278 bytes, SHA-256
  `d85027d9b2b5f3ee37a449bd2e767ec23b661b41ece35c0b8c35290af0f2df0e`.
  This preceded the output checks above.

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
  repair, with a byte-identical valid control. At local TONE3000 commit
  `c205d99635bc6644493607e89b57096813acf6d0` the importer passed 119 synthetic cases and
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
  metadata in the expected AAX layout. A separate change must validate
  that layout. A [Pulp build-info repair](https://github.com/Generous-Corp/pulp/pull/14279)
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

Set `T3K_RECEIPTS` to the absolute path of the private M3 receipt directory
containing `matrix-pacer-0350`. Keep its audio private.
In that directory, verify the saved receipt and each driver, input, executable
and library it names. This checks the original evidence without launching a host.

```sh
set -eu
cd "${T3K_RECEIPTS:?Set T3K_RECEIPTS to the receipt directory}/matrix-pacer-0350"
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
run=$(mktemp -d "${T3K_RECEIPTS:?Set T3K_RECEIPTS to the receipt directory}/repeat.XXXXXXXX")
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

## Merged-main validator fallback 2026-12-26 15:45 UTC

A fresh isolated worktree at source commit `4d5bd413721d26eb1e480b7d63ad154455e25587`
reran the merged-main release validators and matrix helper tests. The combined
transcript is `merged-main-validation-1545.log`,
12,778 bytes, SHA-256
`f51b117a510762ea32e97775ed9990cbeea7f508e16d563d0ae7db59c8315eb2`.
`tools/release/test_validate_v004.py` ran 94 tests with 92 passed and 2
skipped, `tools/release/test_v004_checklist.py` ran 2/2, and
`tools/release/test_verify_v004_publication.py` ran 6/6. The live-host
preparation helper ran 52/52 and explicitly reported `status=prepared_only`,
`live_host_verification=false`, and `realtime_a2=false`. The hosted-GPU
comparison helper ran 26/26. These are source and validator proofs only. They
do not qualify the held SDK, create signed artifacts, verify a live host, or
permit publication.

## Validator ledger review 2026-12-26 15:48 UTC

The merged-main validator ledger update at source head
`efeb8a28008a81e9691521bea365b14a277031c2` received an independent
review by `gpt-6.3-astra` through Subrouter with no actionable findings. The
receipt is `codex-release-validation-1545.review`,
46,436 bytes, SHA-256
`239e888d1386a58bbec5d4449a7a7d93ad6683b4b1532ccbaa6c03f7628ae275`.
The review covered only the validator results recorded in that commit.

## SDK marker recheck 2026-12-26 15:53 UTC

A fresh archive scan rechecked both candidate SDKs without building or
publishing. The transcript is
`sdk-vellum-recheck-1553.log`,
601 bytes, SHA-256
`5198753d9b9219d3e26df5b876399a4f77514b1706f697b3589b344573d7c6fb`.
Vellum 0.2.13 arm64 archive SHA-256 is
`9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`; 27
binary files scanned with zero forbidden-marker hits. Pulp v1.314.0 arm64
archive SHA-256 is
`e299ed1b8829f69ea34f3f18d14bd980b9c23766cda57e0ee2626822092c5ad9`; 117
binary files scanned and `libpulp-format-core.a` still contains
`PULP_RELOAD_DEV_WATCHER_ACTIVE` and `PULP_RELOAD_LOGIC_PATH`. The Pulp SDK
remains held and is not eligible for a build or publication.

## Recovery validator rerun 2026-12-26 16:40 UTC

The focused rerun passed 25 selected tests from
`test_validate_v004.InstallerChecks` in 1.554 seconds. The transcript is
`release-validation-rerun-1640.log`,
3,333 bytes, SHA-256
`0a4acec25e1d82d6f96b5fb46bc0bbff751962530faf6ecdf6b170b89d6b22b7`. This
proves only the validator behavior. It does not qualify the held SDK, produce
release artifacts, establish live-host verification, or authorize publication.

## Pulp A2 proof reviews 2026-12-26 17:03 UTC

[Pulp PR 14301](https://github.com/Generous-Corp/pulp/pull/14301) was a draft
stacked on [the provider contract](https://github.com/Generous-Corp/pulp/pull/14187).
[The inventory update](https://github.com/Generous-Corp/pulp/commit/ed380902a55f9f98b7d8ad8524c37d53186553e6)
was local at 16:40 UTC. The push at 17:02:49 UTC made it the PR head.
The Git reflog and GitHub PR records are in
`pr50-timeline-67975f1b15-175415.log`,
3,056 bytes, SHA-256
`d086e6f118579c87e1bb3102f8ab19d9b23878f51ad7bec94baca712381e4aaf`.
Two reviews of that commit covered different scopes.

- The `gpt-6.3-astra` review began at 16:57:58 UTC. It covered only the
  Three.js inventory change and found no defects. The transcript is
  `pr14301-astra-ed380902.log`,
  102,814 bytes, SHA-256
  `4302de33f35e9898579566f5cebe195450281f72ece6193cc8724b8ad9f03614`.
- The full PR review by `gpt-6-astra` began at 17:01:51 UTC and returned
  **HOLD**.
  The configured scan exited 2 because it could not resolve `SkData.h`,
  `SkImage.h`, or `SkImageInfo.h`. The transcript is
  `astra-pr14301-ed380.log`,
  515,371 bytes, SHA-256
  `6b38d96c5eec60d28e818c25bc3df50cb4b080b743fd34b09027a092ba39818d`.

The next step is to rerun the configured scan after the scanner repair and
review the resulting PR head. A2 realtime operation remains unverified.

## TONE3000 worker repair 2026-12-26 17:48 UTC

The standing reviewer [held the earlier worker revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/27#issuecomment-8098550380)
at 17:06:19 UTC. After [the repair and hardware tests](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/27#issuecomment-8099128943),
the reviewer [approved the replacement](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/27#issuecomment-8099221324)
at 17:39:31 UTC. The steward [merged PR 27](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/579ad7e6a2fca5bfb6a36af662904c527d3350c9)
at 17:48:08 UTC. All four files on the merge commit match
[the approved head](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/71f06d171e7a4dd436f20f84d22f5820ab3b1217).
The verification receipt is
`pr27-postci-71f06d171e-175057.log`,
1,290 bytes, SHA-256
`9c3a0f471acbad57dc12ce9397b1b19ae2b3279ab30f2d7826aa6e46fef95180`.
The hardware checks used diagnostic Pulp 1.309.0 for the A1 worker.
The [Pulp neural node](https://github.com/Generous-Corp/pulp/blob/6b0f9bdacec5cb1eee6a6a2a9ff9511b2d8c0266/core/gpu_audio/src/gpu_neural_realtime_node.cpp#L457)
still lacks GPU admission tracing. Live DAW checks and release qualification
remain open.

## 2026-12-27 execution-loop update — 13:05 UTC

The exact v0.0.4 package remains the single qualified build candidate. The
post-staple package at
`TONE3000-0.0.4-signed.pkg`
is 92,548,804 bytes with SHA-256
`461e793be1ca366c8fd915b985e80a70296326fd21c163badb5f978eefa3c5f7`.
`pkgutil --check-signature` reports a trusted Developer ID Installer signature
and trusted Apple notarization, `xcrun stapler validate` passes, and
`spctl --assess --type install --verbose=4` reports `accepted` from Notarized
Developer ID. This is package evidence only. It does not qualify live DAW
verification or the runtime matrix.

PR76 exact head `84cc594e910f1d5cb643f3af8955b736bea4b813` has the Astra
APPROVE receipt and 31 passing focused tests, but GitHub currently reports
`mergeable=false`, `mergeable_state=dirty` against `main`. The review-verdict
workflow startup failed on the current head. A separate repair lane is merging
`origin/main` with rerere disabled, then will rerun the focused tests and seek a
fresh exact-head Astra review. No package files are involved.

PR73 exact head `b7f90cf5fcd8936942592b46c438b998e945d939` has all seven checks
green and the standing reviewer `APPROVE head:b7f90cf5fcd8936942592b46c438b998e945d939`.
It remains under steward admission. PR75 stays draft at
`c9fb564a5738068ff418a9b7fc21eab0d3f9bc62` until its latest ledger additions
receive exact-head review.

The matrix lane has started a fresh public-SDK A1 diagnostic from the exact
installer source. It is diagnostic until all 18 one/four-instance cells at
44.1, 48 and 96 kHz, 32/64/128 frames, meet the release residual, deadline,
fallback and provenance gates. Vellum editor fixes are confirmed as ancestors
of locked Vellum 0.2.13 at `f86cb468d7abda91c18bfb6428f4d1a08ea47ebe` and
`34ae8fbca5f0e00899fc2d861a8b9b0ee09379c9`, but live editor verification in
Logic, REAPER and Pro Tools remains open.

## 2026-12-27 execution-loop update — 13:12 UTC

A new exact-package validation pass exposed a release-blocking packaging defect.
The current r2 package's component BOMs were regenerated with `mkbom -s`, which
stripped file modes from all 187 BOM entries. The repaired validator therefore
fails closed on the package root with `BOM mode or link mismatch: .` under both
normal and restrictive umasks. This is a package defect, not a validator waiver,
and the current package is held from publication.

The diagnostic transcript is
`pr76-bom-diagnostic.log`,
5,848 bytes, SHA-256
`32db122c8536376d5ddf262bf611b806b4d538da9ad08348fcf515eb21abf660`.
The native pkgbuild control transcript is
`pr76-bom-controls.log`,
1,747 bytes, SHA-256
`6720051c430aa379d7f1612732c7630aa0692c3e3327833f88932c611450e506`.

The package lane is rebuilding from native pkgbuild output while preserving the
same exact source, official Pulp 1.317.0 SDK, Vellum 0.2.13, component payloads,
and provenance. It must produce fresh signed, notarized, stapled and Gatekeeper-
accepted bytes before any release review or publication. The prior package hash
`461e793be1ca366c8fd915b985e80a70296326fd21c163badb5f978eefa3c5f7` remains a
recovery reference only.

## 2026-12-27 execution-loop update — 13:13 UTC

The fresh public Pulp 1.317.0 A1 runtime matrix completed as a diagnostic run
and failed the release gates. It recorded all 18 cells, 582 files and
233,716 callbacks. Across the run there were 2,838 deadline misses and 793
callback overruns, 70,312 GPU blocks and zero reported fallbacks. Repeated WAVs
and isolated CPU controls matched, but lane 4 at 44.1 kHz exceeded the residual
limit in all three buffer cells, with peak residuals from -92.1282 to -92.1859
dBFS. The 96 kHz GPU first signed-sum check also failed at
`-1.6026659762355848` versus `-1.60268`. Only the 48 kHz single-instance
128-frame cell retained a comparison. No matrix cell qualifies v0.0.4.

The verified diagnostic receipt is
`diagnostic.json`,
1,082,312 bytes, SHA-256
`ec0118ef97cbda13f0962c68c50d7582bff37f64f40dc5123cb26df665abf44d`.
The matrix lane is auditing the overrun classification and will open a small
harness repair only if the finding is locally actionable. The failed runtime
result remains diagnostic and does not claim A2 realtime support.

## 2026-12-27 execution-loop update — 13:22 UTC

**Public release remains on hold.** The replacement r3 installer passed package
validation. The failed runtime matrix, A2 provider and live Logic, REAPER and
Pro Tools gates remain open. This installer supersedes r2 for package checks.

The [product source](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/626220dd9cab0906cefc018c0b8a5246c021c8bf)
uses the [Pulp 1.317.0 release](https://github.com/Generous-Corp/pulp/commit/8b1b9422ff330b27eef47efd45978b03c2195ce4)
and Vellum 0.2.13. The validator scanned 117 SDK libraries and
matched both pinned archive digests.

| Verified input or output | Bytes | SHA-256 |
|---|---:|---|
| Pulp SDK | 197,195,252 | `1e0cb1621e52b3e331ce1e138ed558a8c07481e582a589500b1a8dfb5280a406` |
| Vellum SDK | 75,520,545 | `9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98` |
| Signed installer submitted to Apple | 92,727,349 | `7a0b9b62ae5ab1009743f428b423c2dd0823e3e069e3848328920faa0785e112` |
| Stapled `TONE3000-0.0.4.pkg` | 92,729,160 | `4dc04f22c8b0edb17bb125366be73f861c11d68a154b16a5a88cb089dfa47acf` |
| `TONE3000-0.0.4.pkg.sha256` | 85 | `b7b55af60bf226a7768a6cf70fb89c09e177be40d42894fb81cfeb6ec3762374` |

Native `pkgbuild` preserved the full BOM for every component. All 187 entries
have matching modes and root ownership in the BOM and cpio. All 133 regular
files match the original signed bundles. The five format executables and their
five Vellum providers match the Apple tickets by path and CDHash. Standalone,
AUv2, VST3, CLAP and Apple-only AAX passed strict Developer ID verification.

Apple accepted submission `cd20deba-bcc5-46ff-9f6f-f4c5c6fe8dbf`.
`stapler validate` passed, `pkgutil --check-signature` reported a trusted
notarization and `spctl --assess --type install` returned `accepted` from
`Notarized Developer ID`. The [repaired validator](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/cde2830e163ef5dabccd2af9d0f2451c380de1af)
also passed all 230 release tests in a clean session with the tagged SDK source.

The local installer is `TONE3000-0.0.4.pkg`.
The following receipts are under `native-r3-1313`.

| Receipt | Bytes | SHA-256 |
|---|---:|---|
| `native-r3-manifest.json` | 12,084 | `8f9795e7356249f0919925c82e5cb08ee5b96a96d446c1f2c6df53e4fdfacc74` |
| `apple-log.json` | 6,302 | `e4d9eaba67b7a93084d616d209597502101ea59b352101e8b2b7a340a721cf23` |
| `staple-gatekeeper.log` | 1,701 | `cddf7692ac5a976b982d20cf21a60aed18bbda0da1ceadaba7429f5cf0970b38` |
| `validator.json` | 536 | `fda08884d58b78ffc8aeadd0d39b107f8b9c18f17e9b47e68e85419607bf6b9d` |
| `validator.log` | 9,462 | `90bf249d66f2e8cb948232e497fca792c77fc221c52274cf0b4b1401e8cef975` |

The [validator repair](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/76)
has a clean-session transcript at `pr76-clean-full.log`,
25,192 bytes, SHA-256 `fdfe36ffe2d9c9b13864514320cbe7ba957707be79081a75f584b6eca6c99f94`.
No host or publication receipt is implied.

## 2026-12-27 at 13:38 UTC, reconciled through 13:41 UTC

**Release held.** [Validator PR 76](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/76)
[merged](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/21b9f52c68671560c303b58a9d63abd972ab8303)
at 13:35:44 UTC. Its second parent and all three changed files match the
[reviewed revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/cde2830e163ef5dabccd2af9d0f2451c380de1af).
The merged validator reproduced the r3 receipt byte for byte. All 230 macOS
release tests passed without skips in 102.848 seconds.

| Open work at this checkpoint | Evidence and limits |
|---|---|
| [Matrix PR 77](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/77) | The [diagnostic repair](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/9fead264d567e4a03276e1ae43b1a5516fffac5a) preserves the four-instance overrun failures. The failed matrix still disqualifies r3. |
| [Checklist PR 78](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/78) | The [two proposed files](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/3f4ec0fea6f7f534343c3c7777260867a86a9102) and merged validator passed 10 focused tests in 12.716 seconds. Seven CI checks and the integrated Astra advisory passed. Standing review requested. |
| [Editor PR 79](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/79) | The [catalog sign-in change](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/75a1a5c7f17c777b4f36daca506f7570f852a496) defers the saved-session lookup. Verify editor startup and rendering on the final build. |
| [Pulp PR 14357](https://github.com/Generous-Corp/pulp/pull/14357) | The [CPU A2 declaration repair](https://github.com/Generous-Corp/pulp/commit/3b1d3dbcb29d155ade7ceaca4100774054a2df65) and [realtime admission guard](https://github.com/Generous-Corp/pulp/commit/67b90a0a6db85ed11590346c711b1659f8578c54) await admission. The [review verdict](https://github.com/Generous-Corp/pulp/actions/runs/52116637606/job/161151658869) failed. Neither CPU fallback nor blocking readback qualifies A2 GPU execution. |

M5 recorded the four installed plug-in executables at 13:28 UTC. At 13:40 UTC
all five installed executables and their five Vellum providers matched the r3
manifest by path, size, SHA-256 and CDHash. Strict signature checks passed.
The four recorded inodes were unchanged. These checks establish installed
identity only. Receipts are under
`drain-1119`.

| Receipt | Bytes | SHA-256 |
|---|---:|---|
| `native-r3-1313/m5-installed-r3-receipt.json` | 1,651 | `b55cd798d6f9cb5353ffd78291646cf4b284cb4118781e73038c77afc746d3b6` |
| `drain-1303/installed-r3-all-1340.json` | 5,364 | `d4fbe679bf2065181b2a8830ce1da108289ac8b72899bbac6d0d94be7643e907` |
| `drain-1303/pr76-merged-validator.json` | 536 | `fda08884d58b78ffc8aeadd0d39b107f8b9c18f17e9b47e68e85419607bf6b9d` |
| `drain-1303/pr76-merged-clean-suite.log` | 25,192 | `b8ae546a4714efecf7e226f3b862aceb238aad1b72eb10eb31352200d8e8be06` |
| `drain-1303/checklist-merged76-focused.log` | 996 | `0f8a6d3fb674d7d11c501aa1b7e67157ca377e190c53b5c0883c87535d20d23f` |

The M5s provider team owns the A2 GPU path and calibration. A clean SDK with
that path, eligibility checks and independent one- and four-instance runs at
44.1/48/96 kHz with 32/64/128 frames remain required. The r3 AAX carries only
Apple signatures. Retail Pro Tools acceptance depends on access to a
configured PACE signing host and a live test of the resulting payload. Fusion
copy protection is optional. Rebuild, sign, notarize, staple and revalidate any changed payload,
then verify those exact bytes in Logic, REAPER and Pro Tools before final
Astra review and public publication.

## 2026-12-27 at 13:52 UTC

**Release held.** M5s selected [Pulp PR 14358](https://github.com/Generous-Corp/pulp/pull/14358)
as the canonical CPU A2 implementation. The [compared revision](https://github.com/Generous-Corp/pulp/commit/16e9ce26764d4b3f43a3e19bafa0d93fb0c1b6c6)
validates one stream, limits aggregate ring memory and adds Full reference samples.
Only the arena can submit, reset or release the program. [Pulp PR 14357](https://github.com/Generous-Corp/pulp/pull/14357)
is held. Preserve its [provider lifetime and realtime safeguards](https://github.com/Generous-Corp/pulp/commit/90ddbd9bc74943390655414b311de877933a7d05)
before closing it. Test the `provider_alive` check and the refusal of CPU
fallback when `realtime_required` is set. The diff from the held revision to
the selected revision is `pr14357-vs-14358-1349.diff`,
21,324 bytes with SHA-256 `be794736c43ee1aa55081cbd80fe534d3f834d95037259b7aa0f850277d56575`.
Neither revision establishes A2 GPU delivery.

[Matrix PR 77](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/77)
[merged](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/4782779ddd2db0a77d3183f0c5c9a251c365c93c)
at 13:44:34 UTC with both reviewed files unchanged. The merge passed 57 tests.
The 157-byte transcript is
`pr77-merged-tests.log`
with SHA-256 `2319d9df793660bd1d021774bedcc1cec3d394745781ec9d1f4715e20697ff17`.
The failed runtime cells remain disqualified. The [standing reviewer approved the checklist](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/78#issuecomment-8121768832).

[Editor PR 79](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/79)
passed seven checks and advisory Astra review at the
[tested revision](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/75a1a5c7f17c777b4f36daca506f7570f852a496).
On M5, the offscreen AUv2, CLAP and VST3 diagnostics opened 33 times, verified
101 frames and ran 18,189 empty-rig callbacks at 48 kHz and 128 frames without
errors or overruns. **Lifecycle failed.** One VST3 layer survived the two-second
close check. All 234 layer observations in the separate TONE3000 and PulpGain
controls showed detached 1×1 layers without contents, delegates or post-close
drawing. These builds establish no live sign-in, DAW, GPU audio or package result.

Editor evidence is under
`editor`.

| Receipt | Bytes | SHA-256 |
|---|---:|---|
| `ten2-results.json` | 3,153 | `26178bce09c72a434c7c35fdaeb41bb90911462ac67be65ac740e7dfb0d8a6fc` |
| `layers-all.json` | 68,959 | `b149a644677262f38104929306022f0594b306d99ca93574e45c5b9fdc664ad3` |
| `editor-2.md` | 2,387 | `6d7c10f704b0fccec984cae44b7a45e576b643c44951d64c9bf1393b3fcfe70e` |

## 2026-12-27 execution-loop update — 15:31 UTC

The release loop remains active with independent provider, shader, benchmark and
release-preflight lanes running in parallel.

Pulp PR 14362 is a draft and remains unarmed at exact head
`e614872e0cf1b893f36dfcc460d53b4f0a37d9f4`. The A1 physical regression passed
532/532 assertions on both the M5 Max and M3 Ultra. Astra passed the exact head.
The CI snapshot has 33 checks, with native checks still running. The A1 lane
reported five 44.1 kHz diagnostic renders below -103 dBFS, but the diagnostic
runs still missed scheduled deadlines and one 32-frame repeat reported 16
fallbacks. This does not qualify the runtime matrix.

The A2 provider lifetime repair is committed at
`abb22c5da607657d8d78054468e420365e69875b`, and its exact-head Astra review
passed. The focused official-Dawn transcripts currently available were built
from the merged A2 contract at `be3106b6dcdcb996bd847bd686e01db59e38f266`.
They passed 400 assertions in 33 convolution-session cases, 7 release-refusal
assertions, 27 lifecycle assertions in 3 cases, and 4,834 assertions in the
merged A2 filter. The repair's full gates and source-to-binary test receipt are
still in progress. This CPU contract and lifecycle work does not establish A2
realtime GPU support.

The official Pulp version-bump PR 14361 is at
`7c339ec82fd6424b265096a62abd967286fadcba`. CI is still building and the only
current review-verdict failure says the standing reviewer has not yet named the
exact head. Shipyard reported that release automation owns the next action.
The held Pulp 1.317.0 SDK remains unsuitable as the final SDK because it predates
PR 14358. No build or publication uses the held SDK.

Perfetto follow-up evidence remains diagnostic only. The archived M3 timing run
read back 164,608 slots and 164,608 callback slices with all SQL checks matching.
It recorded 143 GPU-mode deadline misses, including 68 in the 96 kHz four-instance
64-frame cells. Astra passed the offline review. The evidence is retained under
`perfetto-followup`.
The benchmark harness parser regression suite passed 29 tests. Its transcript is
`benchmark-harness-1530.log`
with SHA-256 `238c357197628fd318557c174a646641162fb41ffbe7a498e13b58e163ef25ee`.

The registered `T3K_CATALOG_CLIENT_ID` is not present in the current shell and
must come from the authorized GitHub secret route before a distributable
catalog-sign-in build. Live Logic, REAPER and Pro Tools receipts remain open.
AAX PACE customer number and wrap configuration remain externally owned. The
existing Apple-only package is a recovery artifact and is not the publication
candidate.

## 2026-12-27 evidence correction — 15:37 UTC

The preceding 15:31 update is backed by the following immutable receipts.

- [Pulp PR 14362](https://github.com/Generous-Corp/pulp/pull/14362) is the draft A1 shader repair at exact head `e614872e0cf1b893f36dfcc460d53b4f0a37d9f4`. Its CI snapshot is `pulp-pr-14362-ci-initial.json`, 7,025 bytes, SHA-256 `f6c026693fbdfcd5c33f1101e5f9f83a57ee13099fc113027d4e7356a97057d4`. The Astra exact-head receipt is `astra-final.md`, 1,274 bytes, SHA-256 `63f2a55b297b67a03cf32b888b8276382eaf9712225b18707a15a1e098072da9`. The five 44.1 kHz diagnostic renders are `diagnostic.json`, 24,706 bytes, SHA-256 `c921832791e109b348da8d0dceaf4bc5175a1c556098f9775f5c5cab689b7741`.
- The A2 arena repair is exact head `abb22c5da607657d8d78054468e420365e69875b`. Its exact-head Astra PASS is `astra-abb22c5.md`, 3,117 bytes, SHA-256 `9145b2ec99ef19b051c11803e570a1c24dfa6bc7871186373129b5bdf94374fa`. The second full gates run is still executing, so this repair is not represented as an admitted PR yet.
- [Pulp PR 14361](https://github.com/Generous-Corp/pulp/pull/14361) is the automation-owned version bump at exact head `7c339ec82fd6424b265096a62abd967286fadcba`. The status snapshot is `pulp-pr14361.json`, 23,910 bytes, SHA-256 `4ba93c0118ab3d3b70c490d9577427a45396a046c19962baf879d866c11b593e`. The review-verdict failure is the expected pending-standing-review state and Shipyard identified automation as the next actor.
- The Perfetto evidence index is `README.md`, 8,260 bytes, SHA-256 `1afb2410230ef4f1300fb8be4db5a24c56c60259a0e58b24a8550713bbb93093`. Its Astra advisory is `astra-review.md`, 1,041 bytes, SHA-256 `7db78adfa343757294dcfa2c62fa5e2481cd0ce587d4560dbcd65c8e15768065`, and the manifest is `evidence.sha256`, 40,010 bytes, SHA-256 `e30e2f12979d8ee2b47ce7462cf381e080fe02f75c8f8a3b3bc63d59168d8f37`. Those records describe diagnostic host timing only.
- The 15:30 benchmark harness transcript is `benchmark-harness-1530.log`, 128 bytes, SHA-256 `238c357197628fd318557c174a646641162fb41ffbe7a498e13b58e163ef25ee`. The clean merged-source preflight replay passed 231 tests with no skips at `main-clean-tests-replay.log`, 27,617 bytes, SHA-256 `f2601057390e9083184a6306d6f98f1f685cec477f0d077d72291e025435ea18`.
- The GitHub Actions metadata receipt is `catalog-config-metadata.log`, 433 bytes, SHA-256 `1dfc75fb7632e01b5f7eaf946d9a6ea3e2eaa77e93c94944e82211114b5543f8`. It proves that the `T3K_CATALOG_CLIENT_ID` secret exists and gives no value or digest. The value therefore remains restricted to the authorized release workflow or build host.
- The 15:36 M5 installed sweep is `m5s-installed-sweep-1536.log`, 4,743 bytes, SHA-256 `7e5414be458598059c4c0a4c8f2fea13c120b6573c56436126be8d97f859b856`. The companion build-info receipt is `m5s-installed-build-info-1536.log`, 9,203 bytes, SHA-256 `d00ed1bed05e1dedce1e74e6052750d22529f1790afe9e4510899a20e24a4561`. It reports version `0.0.1`, Pulp SDK `1.301.0`, and source `c1bb619d85140f29f3bfb73edb229ca7da306932`, so those installed files are not v0.0.4 and cannot serve as live receipts for the release candidate. No Logic, REAPER or Pro Tools process was running on that host during the sweep.
- The Apple-only recovery package remains `TONE3000-0.0.4.pkg`, 92,729,160 bytes, SHA-256 `4dc04f22c8b0edb17bb125366be73f861c11d68a154b16a5a88cb089dfa47acf`. It was notarized and Gatekeeper-accepted, but it predates the corrected A2 SDK and is not eligible for public publication.

## 2026-12-27 Astra correction — 15:45 UTC

The exact-head Astra HOLD on commit `37eaa76423a4024c2b872030ddf8cacdc2062772`
was repaired as follows.

- The installed sweep was performed on **M5s**. It was not the M5 laptop that previously held the r3 package. The host identity receipt is `m5s-host-inventory-1538.log`, 85 bytes, SHA-256 `bea6ae1e4bd487f8e18848e115878940097a91dda3126436c0d35210b4c50d33`. The detailed M5s bundle sweep is `m5s-installed-sweep-1536.log`, 4,743 bytes, SHA-256 `7e5414be458598059c4c0a4c8f2fea13c120b6573c56436126be8d97f859b856`, and the build-info record is `m5s-installed-build-info-1536.log`, 9,203 bytes, SHA-256 `d00ed1bed05e1dedce1e74e6052750d22529f1790afe9e4510899a20e24a4561`. Those files report v0.0.1 with Pulp 1.301.0, so they remain installed-identity diagnostics and are not v0.0.4 receipts.
- The 400-assertion convolution-session transcript is `session-guard-fix-tests.log`, 68 bytes, SHA-256 `73ee828a834b693a016c1f6aa083e4398c398bc4e63ad1ef8ab84ffd019d3de1`. The 7-assertion release-refusal regression is `release-refusal-7-tests.log`, 1,829 bytes, SHA-256 `5bc6d70d69734ec3a5c525c5d0f51ed76bc41751e6d79045677c39e0e32339a1`. The 27-assertion lifecycle tag run is `lifecycle-tag-tests.log`, 196 bytes, SHA-256 `62ba726d26f3a6be1555659d166b381c2016dc12cbb56513a2831f0f8404ac37`. The 4,834-assertion merged-A2 filter transcript is `a2-merged-be3106-tests.log`, 83 bytes, SHA-256 `f150e0896626e9ad5aae71e474c16cf25868e65f980de11969e84ecded51c314`. `governed-proof.sh` and `receipt.log` bind these transcripts to source `be3106b6dcdcb996bd847bd686e01db59e38f266`, the merged A2 contract. They do not establish that the binaries came from repair head `abb22c5da607657d8d78054468e420365e69875b`; that repair remains pending its own gates and source-to-binary receipt. These tests do not claim A2 realtime GPU support.
- The Shipyard bounded wait receipt for [Pulp PR 14361](https://github.com/Generous-Corp/pulp/pull/14361) is `shipyard-pr14361-wait.json`, 1,641 bytes, SHA-256 `6fba14b5579280fb0589a9ece9406206700ffdf3588a628ceb0b2411d887c255`. It records exact head `7c339ec82fd6424b265096a62abd967286fadcba`, `blocked_on` `unmanaged:automation`, `merge_state` `CLEAN`, and next actor `automation` with the message that the release automation lands it. No author action is pending in that receipt.

## 2026-12-27 gate and review correction — 16:01 UTC

- The exact-head review of ledger commit `7350a9b7917b79bb933184915961eb63492e941a` passed after the A2 provenance correction. The review transcript is `7350a9b-ledger-astra-review.log`, 5,872 bytes, SHA-256 `ce71e247edd07a02b49cd9f654c5e6db9c1b34a34364d0a0280d55bd759ea981`.
- The A2 repair gate run for `abb22c5da607657d8d78054468e420365e69875b` completed with all runnable source, workflow, safety and sync suites passing. The durable transcript is `gates-repair-1600.log`, 42,261 bytes, SHA-256 `253d3f25964fc7884af615f8bf9a0ca489982a2164deaea89e34a82546cb8d0c`. It is **passed with 30 not checked**, because this dev-overflow host refused configured-build, compile, diff-coverage and related consumer checks. CI or a light TARTCI host must cover those checks before admission. The run does not establish A2 realtime GPU support.

## 2026-12-29 release-loop checkpoint — exact current gates

The release loop was re-established from the merged TONE3000 source at
`8ab090ee34af901f0d616bea0b4c2bcee4748322`. Pulp's A2 proof-contract change
landed at `0e1efbb563a97a7294b56fbd4aac7ffbf0469c8e`, and the relevant TONE3000
PRs are merged. The public release is still `v0.0.3`. No `v0.0.4` tag or public
release exists.

The official Pulp SDK archive is present at
`pulp-sdk-darwin-arm64.tar.gz`
with SHA-256
`6a31b32f0846da7576731eba28e23fc060f18947820a7c9f9c9bc90d0f457624`. The
Vellum 0.2.13 archive has SHA-256
`9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`. The
private unsigned stage archive has SHA-256
`ee220452d109c0d25132a3d9a2903274f38380c97461b79260759e0c8301e24e`.
These are provenance inputs, not a release artifact.

M5's 11-file timing kit is fully staged and all kit checks pass. It has not
started a physical run. No qualifying live Logic, REAPER or Pro Tools receipt
exists. The planned run needs about 40–45 minutes of setup and at least three
hours of live playback across the required observations. The diagnostic kit
cannot establish A2 realtime support by itself. A2 realtime remains unclaimed.

The repaired signing script is
`private_sign.py`
with SHA-256
`e9df69bec3c0850ddc44597aa091b9d7421f0e6710a6a45da59f66fc407f6ab3`. The
private no-Fusion investigation is recorded in
`no-fusion-signing-race-report-20261229T0558Z.md`
with SHA-256
`d6a4e13720f942836cdc57ed8ba35dfd88b9b754e729c0eef26e4eb637e87f72`. The private receipt records a PACE sign-only invocation with `--dsigharden`
and a vendor result of "signed, but not wrapped", with `copy_protected: false`.
The PACE installation directory may be named `Fusion`, but this ledger records
receipt evidence only and does not independently verify the helper
implementation.

**Open gates** remain the physical A2 timing matrix, the exact live-host
receipts, final calibrated release-byte notarization/stapling/Gatekeeper,
final Astra release review, and public publication. PACE sign-only is locally
available and is no longer an external route dependency. The release still has
no defensible calendar date until the physical run starts and the corrected
package clears all remaining checks.

The 2026-12-29 private preflight replay passed the corrected SDK archive,
117-library forbidden-marker scan, Vellum archive and five-format unsigned
input checks. Its 580-byte transcript is
`preflight-20261229T0604Z.log`
with SHA-256
`c6f013c3729e1b7282dbe11c4a8889abd843cc1ff9540aa9887e93e90d899b91`.
This is preflight evidence only and does not create a signed or publishable
artifact.

### 2026-12-29 sign-only PACE receipt update

The private sign-only receipt records use of the documented AAX path, a PACE
`sign` invocation with `--dsigharden`, a vendor result of "signed, but not
wrapped" and `copy_protected: false`. This docs PR records receipt evidence
and does not make an implementation-enforcement claim.

The private five-format sign-only evaluation completed with signed receipt
SHA-256 `8b33f95dff704621256ae384268d19c7d8e38180a38fcc5a10445a5bf6503e23` and
approved-map SHA-256 `58f4073bd9b7e9d2ac0a3e12f92335f9e9fffe444960b0be5ed56adb3378c6b1`.
The sign transcript is
`sign-pulp-signonly-20261229T0608Z.log`
with SHA-256 `7f49ac910e76c7c49273dd7be00b6901cd8fb82c9766fabd31a5eab76d6e5a45`.
The AAX tree is `b528856b39b48fa5232b16ae8d5beec647dabb9bec97a04652b432673475a285`,
with `pace_verified: true` and `copy_protected: false`.

The independent Avid suite passed `describe_validation`, `load_unload`,
`parameters`, `data_model`, and `parameter_traversal.random.fast`. Its
transcript is
`avid-pulp-signonly-20261229T0610Z.log`
with SHA-256 `de4f368f3595af7b5737763440da401d6ac85f64cdebb6abf8009a23af342bfc`.
The Avid result receipt has SHA-256
`32d368ec1094a4f775a74b39ea1518733974eec5d7fa6de5183afcceba460ec8`.
These are still private evaluation receipts until exact-head Astra review,
notarization, live-host verification and publication are complete.

### 2026-12-29 Astra receipt repair

Astra HOLD `e61a072e4032794f2c840accc35cff9b9158210f2d7a3361ed59ea540dfcb42e`
found that the earlier receipt described a six-argument adapter as discarding
company and signer arguments. That receipt is superseded. The repaired private
script removes the redundant adapter and calls the pinned Pulp helper directly.
The repaired script SHA-256 is
`d92e6fceee86851241cf07d1f1ada8351b05d6aedaa43056243bcc48d3151a05`.

The fresh direct-helper sign-only evaluation has signed receipt SHA-256
`f555f44440b3cac84cf30d00ece3b288017f40cdc800daa4a76859340c932985`, approved
map SHA-256 `84fcf104c294c5dc173c834a07c56f1c120f62778ed93ce8cd0d7b62b8ec5fc0`,
and AAX tree SHA-256
`bbedf57640afa4da99c0d0a4810bb21d0a3be111fa24f7e39c230dfd4887ab2b`.
The sign transcript is
`sign-direct-helper-20261229T0614Z.log`
with SHA-256 `bb3a2154184bea0d138a24f8355f4ba14f5104b2cf8a0dc7fbb46ab9c04ea0e1`.

The direct-helper Avid suite passed all five checks. Its transcript is
`avid-direct-helper-20261229T0615Z.log`
with SHA-256 `358c11168f6ff264ecc893b9ad02c12196b87f0eadd5ed8f5be150c8e237d5ef`.
The Avid result receipt has SHA-256
`8d97e198041c08ca48b28cb1e482cfa0f1116d406b3a3c8dfaa40f28248890e5`.
The new set records PACE signed/unwrapped, `copy_protected: false`, the exact
helper path and hash, the full six-argument contract, vendor hash and driver
hash. Astra exact-head re-review is required before this receipt set is treated
as release evidence.

Astra exact-head review of the direct-helper receipt set passed the contract
repair. The report is
`astra-review-direct-helper-20261229T0616Z.md`
with SHA-256 `8cf9034fe3b80f50f8738b6a38447644c30198b7b64b356612b0025b5cd8720a`.
It verified the driver, helper path/hash, complete six-argument contract,
PACE signed/unwrapped state, `copy_protected: false`, and all five Avid groups.
Its release verdict remains HOLD only for the physical A2/live-host receipts,
corrected-byte notarization/stapling/Gatekeeper, and final publication.

### 2026-12-29 private installer preflight and notarization submission

The direct-helper package driver passed its private-only checks with the
corrected SDK, 117-library marker scan, Vellum archive, five-format inputs,
PACE receipt, approved map and Avid result. Its driver SHA-256 is
`2422d398a6461eaeb4e4344bdddf94352c15cfbc5f0e19c20018c1c8d171b910`. The
unsigned assembly produced five clean components and 200 BOM records with no
AppleDouble members. This private unsigned package is 93,199,637 bytes with
SHA-256 `8ba6e6f22786ce4ddc27208cd06306e31854a1c10afbc818c40b4b178302437f`.

The sign-only PACE package was created without a Fusion wrap operation. The
private package is 93,212,732 bytes with SHA-256
`6c6f4db86b51f5c1a2d51610825398ecb55203ba26f82eeb20dd878b7e3ae7dc` and its
packaging receipt is 1,254 bytes with SHA-256
`a8ae2c4456563c4b1de249bdd5ba1b707ff3dad2fc6de3a9b3ef1a2f87855153`. A
second independent inspection passed all five strict codesign checks, the
expanded 137-file marker scan, BOM checks, signed-tree pins, public-negative
checks and staged/expanded PACE checks. Its unsigned-assembly transcript SHA-256
is `0d7face9f25e1d0bc4e29f60398e2c5c93344f01737a185755dacaf4cef17e81` and
its inspection transcript SHA-256 is
`c5004d52f3b6ce952c7d5d4c16f1c9db0d383bc933c7672b3499376757b5cfbf`.

This package retains the private evaluation title and CPU-A2/uncalibrated
status. The private-package receipt records a public-validator rejection for
publication. This ledger records that observed result and does not
independently inspect validator implementation. Apple
notarization submission then started for this private candidate. The acceptance
and stapling results are recorded below. No public-release claim is made.

The private candidate was accepted by Apple under submission
`b2e8d84a-5d13-4f6a-85b7-a4315da55cf6` at 2026-12-29T06:38:55Z. Apple accepted
the exact submitted package SHA-256
`6c6f4db86b51f5c1a2d51610825398ecb55203ba26f82eeb20dd878b7e3ae7dc`.
Stapling and final private inspection passed. The stapled package is 93,214,585
bytes with SHA-256
`e35ab84ee36441647a265eaf5f56f7c34a493a68b7b905673aa59ce8a4fdb577`, the
stapler ticket SHA-256 is
`1a6e1e2f20c7179402b1d968975187c76026851a8136ccf01c35f89bf33a4634`, and
the checksum sidecar SHA-256 is
`eb24592fc210867060b2a67230116fe3f0fb81fbb9be59d6d16d11dfe4b07689`.
`stapler validate` and Gatekeeper installation validation both passed. This
remains a private CPU-A2, uncalibrated evaluation package and is not a v0.0.4
publication candidate.

The private packaging provenance binding records source
`f1dad743e5f1403741f89634340f9baedc42afd3`, Pulp SDK 1.321.0 archive SHA-256
`6a31b32f0846da7576731eba28e23fc060f18947820a7c9f9c9bc90d0f457624`, Vellum
0.2.13 archive SHA-256
`9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`, provider
SHA-256 `8ec77457224ea5eaab4c15b063ab595116709523f3c260a67603831483b2576c`,
vendor SHA-256 `b895cca606a1bf34d0e5c2344c02b49d0274a7245b67ab7e8090935d2e31b77c`,
direct-helper SHA-256
`d92e6fceee86851241cf07d1f1ada8351b05d6aedaa43056243bcc48d3151a05`, AAX
helper SHA-256 `f427371ada1bbf4c936bcef7da82a970ef65e126489f6a0b46cf43000e6599c3`,
signed receipt SHA-256
`f555f44440b3cac84cf30d00ece3b288017f40cdc800daa4a76859340c932985`, approved
map SHA-256 `84fcf104c294c5dc173c834a07c56f1c120f62778ed93ce8cd0d7b62b8ec5fc0`,
and Avid receipt SHA-256
`8d97e198041c08ca48b28cb1e482cfa0f1116d406b3a3c8dfaa40f28248890e5`. The
binding SHA-256 is
`f2612a242de3353b8d639e731f2cd5212eb7da8272cdbd7d79d9d42ab1e3718c`, and the
fail-closed verification receipt SHA-256 is
`8f713ac012e56ce0384dc672eb81344171b13618d409632c0a6172ee92125dc5`. It
passed all eighteen provenance checks and records `publishable:false`,
`calibration:false` and `copy_protected:false`.

### 2026-12-29 documentation gate replay

With `PYTHONPATH=.:tools/release`,
`python3 -m unittest tools.release.test_v004_checklist tools.release.test_validate_v004`
ran 160 tests in 152.643 seconds with two documented skips and returned `OK`.
The sanitized transcript is
`docs/release-evidence/receipts/tone3000-doc-gates-3e7f764.log` with SHA-256
`594194dedb0d2a9515a01d59515bdba2f5d882bea110beab8c4dfc2f4912150c`. Its
header binds the replay to source head
`3e7f764261b33168fc9cf459cf4fe43528bcf85c`. This validates the checklist and
validator documentation only. It does not qualify A2 realtime, live hosts, or
publication.

### 2026-12-29 M5 installer handoff recheck

The M5 drain-lead performed a read-only inspection of the private five-format
installer and reported it signed, notarized, stapled, and Gatekeeper-accepted.
The exact package is 93,214,585 bytes with SHA-256
`e35ab84ee36441647a265eaf5f56f7c34a493a68b7b905673aa59ce8a4fdb577`. The
sanitized owner receipt is
`docs/release-evidence/receipts/m5-lead-0705Z.txt` with SHA-256
`b9e85fdd27204d4c823e3602dd31fa55933c6c3b70ca6e3a006cc2ebd80260c7`.

This is still a private CPU-A2, uncalibrated evaluation package. M5 timing is
explicitly not cleared, no live Logic, REAPER, or Pro Tools run has started,
and the receipt does not qualify A2 realtime support or publication. The next
owner action is written timing clearance from the M5 coordinator, after which
the physical A2 matrix and exact-byte live-host receipts can run. No heavy M5
build was started during this recheck.

### 2026-12-29 final-main staging harness replay

On final `origin/main` at source head
`8ab090ee34af901f0d616bea0b4c2bcee4748322`, the downstream staging harness
replay ran
`PYTHONPATH=.:tools/release python3 -m unittest tools.release.test_stage_v004 tools.release.test_stage_a2_timing tools.release.test_stage_a2_calibration`.
It ran 119 tests in 121.046 seconds, had four documented skips, and returned
`OK`. The concise receipt is
`docs/release-evidence/receipts/tone3000-final-main-stage-tests-20261229.log`
with SHA-256
`4db8a137008b5b898ba0b18e515644e93f4087d25c346a760f3f7fce84860e6f`.
This keeps the final-main staging path ready for insertion of an approved A2
timing and calibration manifest. It does not qualify A2 realtime, live hosts,
notarization, or publication.

### 2026-12-29 host-selection and calibration boundary

The merged timing implementation explicitly marks the M1
`MacBookPro18,4-26C62` Lite and Full records as `_EVIDENCE_ONLY` and omits them
from measured approval output. The source-bound receipt includes verbatim
control-flow excerpts and exact source file hashes for that exclusion, the
same-hardware pairing rule, and the `hw.model`/`kern.osversion` lookup. M1 is therefore suitable for
staging and inventory work only. It cannot substitute for the M5 qualification
target.
The M5 coordinator still requires written timing clearance before the matrix
or any live host run starts. The sanitized recheck is
`docs/release-evidence/receipts/tone3000-host-selection-20261229.log` with
SHA-256
`570d8186b3d88dbc9f4a3f094c746d505305822abc89823012c432dff5199e8b`.

This preserves the exact `hw.model` and `kern.osversion` ownership boundary.
No timing, DAW, build, install, or publication was performed during this
recheck.

## 2026-12-29 exact M5s four-format CPU-A2 package checkpoint

M5s produced a separate four-format private package from the corrected CPU-A2
source. This is a package-review checkpoint and does not replace the earlier
five-format evidence or qualify v0.0.4 publication.

- The package is identified by release-log name
  `v004-cpu-f30ebb5/apple-only-package-no-aax-m5s/TONE3000-0.0.4-CPU-A2-Private-Test-0.0.4.pkg`.
  It is 74,000,680 bytes with SHA-256
  `253b14230db6294553d822649bba2ebd0d7d1208a55e89d6eb196df836f3f9c4`.
- Astra exact-head review found exactly four payloads, AUv2, VST3, CLAP and
  Standalone, with no AAX choice or payload. The expanded package has zero
  AppleDouble files, zero `.DS_Store` files, zero unsafe BOM paths, zero
  symlinks, zero setuid/setgid files and no installer scripts. All nested
  Developer ID signatures and the Developer ID Installer signature validate.
- Each payload embeds `pulp-build-info.json` with source
  `f30ebb53f1eb366b551ec96a8cd4ff836a3a186f`, `source_git_dirty=false`, Pulp
  SDK 1.321.0 archive
  `6a31b32f0846da7576731eba28e23fc060f18947820a7c9f9c9bc90d0f457624`, Pulp
  source `235132f6f963a7aed8a2f1f8505a7eb780dca90f`, Vellum 0.2.13 archive
  `9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`, and
  `provenance_kind=release`. Shipping manifests make no A2, GPU or realtime
  claim.
- The exact package has no notarization ticket. `xcrun stapler validate`
  reports no ticket and Gatekeeper rejects it as `Unnotarized Developer ID`.
  It is held from installation and sharing until notarization, stapling and
  Gatekeeper validation pass. After those checks pass, Daniel may install the
  exact bytes for the required live-host receipts. Publication still waits for
  those receipts, final review and the complete five-format package. This
  package has no AAX, so it cannot be the final five-format release.
- PACE sign-only remains the approved route and explicitly does not use Fusion.
  The package notarization and AAX signing gates are tracked separately. The
  earlier quarantined five-format candidate with SHA-256
  `2fedb3eb6b1dc23451eac5ec04db4718694feb090ad699b349b4baa4edb57a9a` must
  not be installed. It selects Apple-only AAX by default and could replace an
  installed PACE-signed copy, contains 182 AppleDouble entries and lacks the
  required SDK and Vellum provenance fields. A prior private five-format
  candidate has an accepted Apple ticket in the historical evidence above, but
  that candidate is not interchangeable with these corrected bytes.
- The first documentation draft was closed because it was based on a stale
  1,047-commit branch and produced a non-small diff. This checkpoint is based
  directly on current `origin/main` and is intentionally a small unarmed PR.

## 2026-12-29 final five-format CPU v0.0.4 package and M5s matrix

The corrected five-format CPU release was packaged, Apple-notarized, stapled,
and validated from source `f30ebb53f1eb366b551ec96a8cd4ff836a3a186f`.

- Installer
  `m5:v004-cpu-f30ebb5/package-1/stapled/TONE3000-0.0.4.pkg`
  is 93,214,527 bytes with SHA-256
  `060b597c68c70ed149ca3f454efedfec3630adcfe669fbd338ef1a7ff831a9bb`.
- Apple submission `78233b13-583e-4332-8923-e7be4b2e7083` was accepted for the
  exact pre-staple package SHA-256
  `18aded6717a819986b3af7fbf416c7d78560840b2fd926a0ad9ae7d34c6f0c80`.
- Final receipt
  `m5:v004-cpu-f30ebb5/package-1/receipt.json`
  has SHA-256
  `1c7e2bf92a9fb2874a47663d3077fb15ca26d31d5288281248179f7aa956ea69`.
- The receipt binds Pulp SDK 1.321.0 archive
  `6a31b32f0846da7576731eba28e23fc060f18947820a7c9f9c9bc90d0f457624`, Pulp
  source `235132f6f963a7aed8a2f1f8505a7eb780dca90f`, and Vellum 0.2.13 archive
  `9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`.
- Bundle hashes are Standalone
  `0b3b59628e8ca2f2a34e42b4045b6f7c2cf84ff2133d0886e8431efb0f49c082`, AU
  `c6f5388fc61232e4c0265fe686b778aa1af314ee80374b432287a8f90a7f57ae`, VST3
  `a76539f2c55897b2272d78aa94b5510dabd8f31e7f6648d79bf0b632f0465c85`, CLAP
  `eec4d0cb6bd0321d9cc7929645654803109fee376723677087f5fe4ad75a263c`, and
  AAX `e50f8635f6ce6a39df302bf79d03390efbe0041f0999b0663f9041a704bcf62d`.
- The final validator passed the clean SDK marker scan, five payload provenance
  checks and Apple signatures. `spctl -a -vv --type install` accepted the stapled
  installer and the installed Standalone app with `source=Notarized Developer ID`.
  The M5 preflight index `m5:live-m5-060b597c-bva0czno/SHA256SUMS` has SHA-256
  `1ca08203428bb381bad06e9593dde938b8a5ccd26fc0f358732c177188f40b84` and all
  ten entries verified. The signed AAX also passed all five pinned Avid
  validator groups. A post-validation recheck log
  `m5:v004-cpu-f30ebb5/package-1/stapler-and-signature-recheck.log` has
  SHA-256 `d08735002d692e2a1937d5417263b212623542130a3692e670f77fddcd5c81fc`
  and records trusted notarization plus a successful stapler validation.
  PACE sign-only was used. Fusion and wraptool copy-protection
  workflows were not used.
- The frozen M5s CPU check ran against the exact signed VST3, CLAP and AU bytes
  for 825 seconds and passed all 108 distinct settings in 110 attempts, covering
  44.1, 48 and 96 kHz, 32/64/128 frames, one/four instances and Lite/Full tiers.
  Two CLAP settings at 44.1 kHz and 64 frames (Lite/one and Full/four) each
  logged one late callback with correct audio and passed on its first permitted
  retry. Its report is
  `m5s:live-v004-cpu-20261229T205924Z/report.json`
  with SHA-256
  `014440cd0cfd89bc508dac03acecfd81afdf5b20052a8535be13df5bfce240a8` on M5s.
  The approved frozen check program SHA-256 is
  `faa1541efc0d9020ea2a7981bc191f8cc22b1fefcb7ade68661ec7092c2d4512`.
  This is CPU A2 evidence only. It explicitly records that A2 GPU was not
  tested and does not support an A2 realtime GPU claim.
- M5 installation and preflight matched all five installed formats to the
  stapled package. Logic Pro 13.0.1, REAPER 7.86.0_f6d0464u and Pro Tools
  26.4.1.179 are present on M5. Live DAW observations, sign-in/session
  receipts and public publication remain open. PR 183 remains deliberately
  held until those exact-byte observations and final release review complete.

## 2026-12-29 catalog shutdown investigation and repaired PR 185

Three M5 AUHosting crash reports reproduced the same catalog background-worker
failure while the user was navigating the TONE3000 UI and reopening Logic. The
reports are retained under `m5:DiagnosticReports` with these exact SHA-256
values:

| Report | SHA-256 |
|---|---|
| `AUHostingServiceXPC_arrow-2026-12-29-142541.ips` | `734636892e6436f3b261c37277ca9ee831ec7efcafbadfa3e0ab719f4e07b73f` |
| `AUHostingServiceXPC_arrow-2026-12-29-142751.ips` | `a86e3c5dbbdb097d0ef814c64e4a09f3372a44b759577a9edb2a769eae76a1b1` |
| `AUHostingServiceXPC_arrow-2026-12-29-142807.ips` | `722a7214281aa0a18e8fb16588307eeecd9f25865e84b00aafa2ebd6791d1a63` |

Each report is `EXC_CRASH/SIGABRT` with the faulting worker ending in
`pulp::runtime::BackgroundJobService::~BackgroundJobService()` and
`std::terminate`, after `CatalogSignIn::submit` called `catalogRequest`,
`catalogTransfer`, and macOS `curl_easy_init`/OpenSSL initialization. The
faulting worker was entering process teardown, so an unconditional editor
`job_.wait()` was rejected by Astra because a legacy Keychain read can block
without observing cancellation. The first repair therefore remains held and
was superseded in-place by the transport repair below.

PR 185 merged at exact head
`ffa986a49b9a8c00c8ab83c7d81f7e400f665b66`. The repair removes the macOS
libcurl/OpenSSL catalog branch and its direct CMake link, uses Pulp's verified
mbedTLS `http_request` path with cancellation-aware chunk handling, and removes
the account-menu auth refresh so opening Settings does not start a Keychain
lookup. Explicit catalog entry still performs the auth refresh. The focused
catalog harness passed 10/10 governed runs with test-binary SHA-256
`b030ac4b498628127a1b8dd1c1a26c9f9c1444a67457a90a23df5b61699c9555`, and the
linkage check passed with no `libcurl` dependency and Pulp mbedTLS present.
Astra exact-head review PASSed on final head
`ffa986a49b9a8c00c8ab83c7d81f7e400f665b66` with no actionable findings. The
final repair wires account-menu and transport-linkage checks into macOS
acceptance, rejects partial transport bodies before auth parsing, proves
case-insensitive redirects stop after a failed transfer, and proves device-code
retention with deferred polling after transport failure. The governed focused
harness passed 10/10 runs with final binary SHA-256
`1d5d3e6449d7796e24ad82eeebc3dfaec6952f3e34ebd2020aa197cf757db557`.
The merge commit is `7dbccb586fa5761ce29af4a8e1b5f401d4256525`, with
`ffa986a49b9a8c00c8ab83c7d81f7e400f665b66` as its reviewed second parent.
The corrected catalog repair is now on `origin/main`. Rebuild the corrected
release bytes, sign the exact five-format package, obtain notarization, staple
the ticket, verify Gatekeeper acceptance, install those exact signed bytes, and
then collect live catalog/sign-in proof before final publication.

The following AU and module hashes are historical pre-PR185 bytes from source
`f30ebb53f1eb366b551ec96a8cd4ff836a3a186f`; they are not corrected-head live
receipts and must not be reused for publication. A corrected-head bundle hash
must be recorded after the signed package is installed. The historical AU
bundle is
`c6f5388fc61232e4c0265fe686b778aa1af314ee80374b432287a8f90a7f57ae`, and its
historical loaded module is
`36b95137b9ed91d9994f0473a25cb130a448757bdb01d829e5f6a99c955b61e5`. An
earlier whole-bundle value `eb9b4ac...` was unverified and is discarded.
No live host receipt or sign-in record has been completed yet. The required
collection remains 0/10 for Standalone, Logic AUv2, REAPER VST3, REAPER CLAP,
and Pro Tools AAX. The separate Logic crash at 14:37:15 was an
`AU3PlugIn::Prime()` fault with no TONE3000 or catalog frames and is not
attributed to this plugin. A2 realtime remains unclaimed.

## 2026-12-30 branch hygiene process

Branch cleanup is now part of each release cycle. After every meaningful merge or
publication milestone, run a read-only audit before creating new work. The audit
must read the open PR heads, remote refs, and every worktree HEAD. A remote ref is
eligible only when its head is an ancestor of `origin/main`, it has no open PR,
and that exact head is absent from every active worktree. Print a small candidate
list, remove at most ten verified refs with `git push origin --delete`, and run
`git fetch --prune origin` afterward. Preserve `main`, any release branch in use,
and every ref with an active worktree or open PR. Record the deleted names and
head SHAs in the next ledger update.

The 2026-12-30 cleanup removed the ten merged branches below. The audit
found no active worktree or open PR for any of them.

- `onboard/managed-review` at `3b0cb6594d737cae288af7dfeb128efa2b9808f3`
- `lane/tone3000-admission` at `254e98a318811164814ffd82ef2a55d686f573e8`
- `docs/released-vst3-benchmark` at `e0dffe80d2c7bae16cc3a7332d8675cb4a25babe`
- `ci/native-macos-acceptance` at `608543bb221fd70aa09716c7d481fc89e3ea59ce`
- `feat/vellum-editor-parity` at `5bdaddb39ddbb5610b6262463c77c789a5100755`
- `fix/au-editor-sizing-icon` at `d1f2aeb8486d9c452c13f428f499afd0c74f3709`
- `feature/tone3000-aax-preview` at `1de5d63e0359835b8cf009c426d6caf421f79153`
- `lane/t3k-desktop-engine` at `67485f527e66850d358002b7577ae06a26be20aa`
- `docs/tone3000-pace-signing` at `9ce0848885c3e8ac5e048c1a0f7488fd98107951`
- `lane/t3k-android-engine` at `70998edb4e42c5095ebb429b0b09d6e913b4e60e`

The next audit must start from the merged `origin/main` head and must not delete
branches solely because they are old or merged without checking worktree and PR
ownership again.
