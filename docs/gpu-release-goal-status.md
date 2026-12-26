# TONE3000 GPU release goal status

This file is the working status ledger for the release goal. Each phase stays active until its evidence is recorded or an external dependency is the only remaining gate.

## Execution loop

1. Read the current heads, CI, SDK issues, and worktree state.
2. Select the highest-priority actionable phase.
3. Delegate independent work to a bounded `sr codex` agent.
4. Implement locally owned work and run the narrowest proving tests.
5. Run an Astra adversarial review at each milestone head.
6. Repair every finding with a test or receipt.
7. Keep PRs small and draft until exact-head CI and review are green.
8. Let the standing reviewer and steward admit approved PRs. Never self-approve or self-merge.
9. Re-scan every phase before reporting a blocker.

## Phase status

| Phase | Status | Evidence or next action |
| --- | --- | --- |
| A2 provider contract | In progress | Pulp PR 14187 at `c2717a51db4e5e288807ba700693c4e8e4c9a441`. `NeuralA2` contract kind and validation tests landed. Implement provider-owned A2 program, history, bind groups, submit, reset, fallback, and device-loss lifecycle. |
| A2 correctness proof | Diagnostic only | CPU reference, shader-plan invariants, and WGSL source checks are registered. No Dawn/Metal execution or independent oracle claim. |
| Eligibility UX | Passed locally | 8-case eligibility test passed. Exact binary SHA-256 `2cde8c50a95329a90e47b5c3bc72995554d140c7ddff414cc6e20d6c7ef9f06a`. |
| Host matrix harness | In progress | TONE3000 PR 18 last verified at `d4e1314`; reread the remote head each cycle. Pinned A1 fixture, format checks, fail-closed telemetry, A/A, residual, lane, aggregate, and stale-output gates are implemented. Runtime matrix is still unexecuted. |
| 44.1/48/96 kHz | Code ready, runtime pending | Host-rate code supports all three rates. Direct DAW receipts remain required. |
| Vellum editor | External owner | M5s handoff and corrected Vellum SDK are required. |
| SDK shipping health | Blocked externally | Pulp issues 14167 and 14168 remain open. Do not use v1.309.0 for release. |
| Candidate package | Rejected | Existing candidate is signed/notarized but has AppleDouble payload entries, dirty-source provenance, SDK mismatch, and forbidden provider markers. Rebuild from one clean exact SDK/source identity. |
| Live hosts | Pending corrected build | Verify exact shipped bytes in Logic, REAPER, and Pro Tools, including auth, reopen, rates, GPU messaging, fallback, and multiple instances. |
| Publication | Not started | Publish v0.0.4 only after all prior gates pass. |

## Open PRs

- Pulp PR 14187 remains draft. Current head `c2717a51db4e5e288807ba700693c4e8e4c9a441`. CI and exact-head adversarial review remain required.
- TONE3000 PR 18 remains draft. Last verified head `d4e1314`; reread the remote head each cycle. CI and exact-head adversarial review remain required.

## External blockers

- Pulp issue 14167 blocks macOS shipping because the released provider library contains forbidden development markers.
- Pulp issue 14168 blocks Linux and related shipping paths because the released SDK contains development markers.
- The m1 host has only Pulp SDK 0.982.0, below the required project minimum. Matrix execution needs the corrected SDK on a governed host.

## Release evidence requirements

- Clean source head and exact SDK/Pulp/Vellum versions.
- All five formats in the package payload with zero AppleDouble entries.
- PACE signing for AAX, strict bundle verification, accepted notarization, stapling, and Gatekeeper checks.
- 44.1, 48, and 96 kHz live host receipts.
- One/four-instance matrix receipts at 32/64/128 frames with fixture hashes, A/A controls, lane residuals at or below -95 dBFS, zero unexpected fallbacks, zero deadline misses, and timing telemetry.
- Logic, REAPER, and Pro Tools verification against the exact shipped bytes.
- Public release URL and checksum.


The status ledger is committed on PR 18, so its own commit changes that PR head. Never infer the current PR head from this file. Read the remote PR before each cycle and record the previous verified head here.

## Latest CI observation

PR 18 at the last remote read had Linux x64 and all analysis checks green. Windows x64 was in progress and macOS acceptance was queued. The six-cell runtime matrix remained unexecuted.

## A2 provider seam audit

The next coherent provider implementation is `Impl::A2Plan` plus `DawnSharedIoA2Program`, with five provider-owned bindings, persistent per-stream history, slot bind groups, a new submit kind, reset/release, device-loss, fallback, and lifecycle tests. The current branch has no safe partial implementation of that seam. A placeholder would falsely advertise A2 support and is rejected.

## CI milestone

At exact head `d142796`, the TONE3000 PR reported macOS acceptance, Linux x64, Windows x64, and analysis checks green. Astra exact-head review and ready-for-review admission remained pending. This ledger update creates a new PR head, so the checks must be rerun and reread.

## Harness hardening

The matrix renderer now emits per-instance GPU stage/block/fallback telemetry, and PR 18 validates every instance in four-lane cells. Exact-head CI and Astra review must rerun after this code change.

The harness now also validates per-instance telemetry indices and finite nonnegative timing samples before accepting a matrix receipt.

## Execution loop update — 2026-12-25

- TONE3000 PR 18 is merged at `980f473` (merge commit), with source head `efbb6e891cc95e3ad812fb3f12237e619159b38e`; matrix harness code is landed. Runtime six-cell receipts remain unexecuted.
- TONE3000 PR 19 exact head `7c03379da094c57f6b08764fce1b619b2f4cab59` is draft. Linux and analysis checks are green, Windows is in progress, and macOS acceptance is queued. The repair includes deterministic bundle hashing, host/format mapping, stereo 48 kHz fixture validation, host overrides, and provenance fields.
- TONE3000 PR 20 exact head `322b454605c64f401085ca4c28f1c73c1b812689` remains draft. Its validator syntax and rejected-candidate proof pass. The Windows check is being retried after an external GitHub raw fixture HTTP 503.
- Pulp PR 14187 exact head `220251fb5cc88f8cb881f28943f4ec79f6ae29e1` remains draft. Focused A2 test evidence is 6 cases and 81 assertions. Full Dawn/real-GPU execution and exact-head Astra review remain open.
- Pulp v1.311.0 SDK archive `d8b9218af2ea7eaf3527c0627b6f3d3a2388f91383941a4dfcdd43dca3b68db4` remains held because the provider dylib scan still finds forbidden development markers. No release build or publication uses it.
- Live Logic, REAPER, Pro Tools receipts, corrected SDK, clean five-format package, signing, notarization, stapling, Gatekeeper verification, and public v0.0.4 publication remain open.


## Execution loop update — 2026-12-25T20:15Z

- PR 19 review found a provenance gap where `codesign_identity` was null. Repair pushed at `1bab28218a45541c13beb327b86ce83a2aca7542`. New CI is running and the PR remains draft.
- PR 20 exact head `322b454605c64f401085ca4c28f1c73c1b812689` is green, and its validator correctly rejects the existing candidate because forbidden development markers remain and stapler validation fails.
- No local source repair remains for Pulp issue 14167. Pulp and Vellum fixes are merged. A fresh Pulp SDK must be built against Vellum SDK v0.2.12 and rescanned.


## Execution loop update — 2026-12-25T20:18Z

- Fresh SDK investigation used clean Pulp `origin/main` at `f58fb1c04be8baa367700b0e005fa31a8dd33b5d`. `pulp.lock` pins Vellum v0.2.12 with archive SHA-256 `3f872f077284de30f1003883d1fef3e91e3372d61d90386b5a5b52e09b200c15`.
- The staged Vellum v0.2.12 provider dylib SHA-256 is `4ed7720b670713a4fb4e3a3b98ddec3a84cd6a47f53c3b008a72ae3dda5e2cd0` and still contains `register_platform_services_exec_api`, `execAsync`, `PULP_SKP_CAPTURE_DIR`, `PULP_TEST_POINTER_DRAG`, `PULP_PARTIAL_REPAINT`, and `PULP_PARTIAL_RENDERING_DEBUG`.
- Vellum fix commits are present locally at merge `ee4237c85` with version bump `11c620702`, but no v0.2.13 release exists yet. The external dependency is a Vellum v0.2.13 release or governed equivalent artifact.
- Pulp PR 14187 remains draft and its exact-head review verdict is pending.


## Execution loop update — 2026-12-25T20:20Z

- PR 19 exact head `1bab28218a45541c13beb327b86ce83a2aca7542` has Linux, Windows, and analysis checks green. macOS acceptance run `51841450042` has remained queued since 20:10:25Z with no runner start, so this is an infrastructure queue delay.
- The PR remains draft until the queued macOS check and standing exact-head review complete.


## Execution loop update — 2026-12-25T21:18Z

- Reconnected to the M5s host. Its release planning scratch records the Vellum v0.2.13 release plan, including staged workflow, Linux/Windows producer runs, release rehearsal, tag, and publication gates. GitHub still lists v0.2.12 as the latest Vellum release, so v0.2.13 is not available to Pulp yet.
- M5s did not expose a new TONE3000 live-host receipt or corrected SDK artifact during this recovery pass. Existing M5s `tone3000-m5s-aax-pilot` remains an older v0.0.3 pilot and is not evidence for v0.0.4.
- Astra review of Pulp PR 14187 found one actionable lifecycle gap. CPU fallback has no reset seam matching the Dawn provider. A repair agent is working on the reset contract and proving test.


## Execution loop update — 2026-12-25T21:22Z

- Vellum v0.2.13 tag now exists at `8200f01579f39ba10d3f8e868c72268ead3e219e`, pointing to main `b3a316e926cab262e3c41890e8393b795f0bad4d`. GitHub has not published a v0.2.13 release or SDK assets yet.
- Vellum PR 1597 (version bump) is merged with green release checks. The remaining upstream publication workflow is external to TONE3000.
- The corrected Pulp SDK can proceed once the v0.2.13 archive is published and its provider dylib passes the forbidden-marker scan.


## Execution loop update — 2026-12-25T21:27Z

- Pulp PR 14187 advanced to exact head `3ec155fa0b033bcda0e62180816981c73fb81ac5`. The CPU fallback lifecycle claim is now explicitly bounded to prepare/release, matching implementation. Its focused governed build hit the known Vellum v0.2.12 GPU runtime archive hash mismatch.
- New PR 14187 CI is running. Review verdict is in progress and the PR remains draft.
- Vellum v0.2.13 tag proof `51843448711` remains in progress. The Intel SDK build passed its reproducibility stage, and the ARM64 job is executing native and sterile-consumer tests.

## Execution loop recovery — 2026-12-26T00:31Z

- Recovered after the host/session restart. The canonical ledger is in the `docs/release-status-cycle` worktree. The primary TONE3000 checkout remains on the v0.0.3 catalog branch with pre-existing uncommitted product changes; no release artifact is being built from that dirty checkout.
- Vellum v0.2.13 is now publicly released at https://github.com/Generous-Corp/vellum/releases/tag/v0.2.13, published `2026-12-25T22:43:04Z`. The release includes the darwin-arm64 SDK, universal SDK, GPU runtime archives, `SHA256SUMS`, and installed-validation receipts. This replaces the previous stale "release absent" observation.
- Pulp issue 14167 remains open. A clean Pulp SDK built against Vellum v0.2.13 has not yet been proven, so the held v1.311.0 archive remains disallowed for release use.
- Pulp PR 14187 remains draft at exact head `3ec155fa0b033bcda0e62180816981c73fb81ac5`, behind current `origin/main` `e023194c72c9c391e503a8e08214162d52c958b4`. An isolated repair worktree merged current `origin/main` without rebase and is running `tools/scripts/gates.sh --bootstrap origin/main`; no push or admission claim has been made.
- TONE3000 PR 21 checklist repair was pushed as exact head `9c9f909cb0b96fff723f9d5d078816457b70afda`. The recipe now enables the AAX preview target, pins SDK/version inputs, separates 48 kHz matrix from DAW-rate evidence, and preserves PACE ordering. Static checks passed. Astra exact-head review is still required.
- The prior candidate package remains rejected. Path `/Users/danielraffel/Code/tone3000-on-pulp-native/build-v0.0.3-check/eval-candidate/TONE3000-0.0.4.pkg`, size `97271515` bytes, SHA-256 `eeb9feb7402ff0c58599d315669caa4e4e481f38fe28f2f818e8b7e5de78331c`. The current validator reported forbidden development markers and stapler failure. It is not a v0.0.4 release artifact.
- M5s coordination was re-established through the supplied surface message. The remote session is active but currently focused on broader Pulp/Vellum drain work. No corrected TONE3000 package or live Logic/REAPER/Pro Tools receipt has been observed yet.

## Execution loop recovery — 2026-12-26T00:38Z

- Vellum v0.2.13 release asset verification is available. Public `SHA256SUMS` gives `9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98` for `vellum-sdk-0.2.13-darwin-arm64.tar.gz` and `26f609dc8a96a21eb97f90ea813ed9c3fdacc13f2a4cb324fc97753698901a6e` for the universal archive. The extracted universal provider dylib `sdk/lib/libvellum-skia-dawn-provider-d7578929598a.dylib` hashes to `052d972a9af6736ab18397172b4c3eea6fdf47d857e62f33a8693c088d530313`; binary `strings` scans found none of the six forbidden development markers. This is upstream binary evidence only and does not replace Pulp governed SDK proof.
- TONE3000 PR 20 advanced to exact head `eaaa1ef09a701b2ede58d722672948652cdc0c0f`. Its 11 synthetic validator tests pass on Python 3.14.6. The validator now checks every component BOM, all bundle identities, binary markers, full provenance, PACE AAX verification, installer signing, stapling, and Gatekeeper. CI has Linux and analysis green, Windows in progress, and macOS queued. PR remains draft.
- TONE3000 PR 21 is exact head `9c9f909cb0b96fff723f9d5d078816457b70afda`. Static recipe checks passed. The recipe enables `T3K_AAX_PREVIEW=ON`, pins SDK/version inputs, separates 48 kHz matrix evidence from DAW rates, and preserves PACE ordering. CI has Linux, Windows, and analysis green, with macOS queued. PR remains draft.
- TONE3000 PR 23 is the recovery ledger draft at exact head `b0686a2435b87020e15a3652fe7abca6ff35ed60`; its CI is running. TONE3000 PR 24 is the independent matrix receipt hardening draft at exact head `cbb46f90225aced87101f58c8ea5fdbfde63622d`; it has synthetic proof only and makes no live GPU or DAW claim.
- The matrix repair reproduced seven pre-fix failures and now passes 4/4 synthetic tests on Python 3.14.6 and 3.9.6. Renderer harness SHA-256 is `6bb4c4ce9a5a83862ebcd96128fd545ab7fc9761441c0e4ad4df6d5b726edf25`.

## Execution loop recovery — 2026-12-26T00:44Z

- Astra exact-head review completed for the release-validator/checklist milestone. The `./` BOM-path concern was tested and withdrawn because `pathlib.Path` normalizes those paths correctly. The actionable findings were exact outer component/Distribution validation and an unset `PULP_SOURCE` recipe dependency.
- PR 20 repair is now exact head `1dbaedf4e3c8cc90fbcc03caee5bb56aee16e3c6` (verify via remote before use). It enforces the outer Distribution title/version and exact five component package set, with two new synthetic regressions. Python 3.14.6 suite passes 13 tests. The SDK/Vellum archive identity gap remains a separate provenance-schema decision and is not claimed fixed.
- PR 21 repair is now exact head `354ab33` (verify via remote before use). The governed-build recipe now requires and validates `PULP_SOURCE` before invoking its build wrapper. The extracted shell block passes `bash -n`; checklist SHA-256 is `a1a7581aba244b57cef4bac237d9eb17ebd1b2959b8a4b6ca7fd17def90ac8e8`.
- A fresh Pulp lock repair is locally complete at `357096d19413577c1d71f677ead5a5a3e7d5983f`, based on current Pulp `origin/main` `e023194c72c9c391e503a8e08214162d52c958b4`. It pins public Vellum v0.2.13 and passed 24 lock tests, 49 updater tests, strict dependency audit, 78 SDK provenance tests, 21 development-provenance tests, 53 bundle tests, 59 staging tests, 99 consumer tests, 240 release-artifact tests, and 8 shipping-workflow tests. It remains unpushed pending exact-head Astra review.

## Execution loop recovery — 2026-12-26T00:51Z

- Astra reviewed the matrix milestone and found one actionable telemetry gap. The parser accepted `gpu_blocks>0` while `completed_blocks=0`. PR 24 was repaired and pushed at exact head `24eaaa0` (verify via remote). It now captures `completed_blocks` and requires it to equal delivered GPU blocks, with a regression case. Synthetic suite remains 4/4 passing in 0.131s on Python 3.14.6. This remains synthetic harness evidence only, with no live GPU or DAW claim.
- Astra reviewed the Pulp lock repair. Public v0.2.13 tag, commit, archive digests and manifest anchors match. Remaining gates are a governed Pulp SDK build and whole-tree forbidden-marker scan against the corrected archive. The lock update itself remains unpushed until gates and exact-head review are complete.

## Execution loop recovery — 2026-12-26T00:57Z

- Astra's exact-head review found that PR 24 still accepted duplicated four-instance lane outputs. The matrix parser now requires all primary and extra CPU lane hashes to be distinct and all primary and extra GPU lane hashes to be distinct. A synthetic duplicate-lane regression was added.
- TONE3000 PR 24 was pushed at exact head `073e3f3601f2e4a809574d3c4a1b093d99c1e7d9` after `python3 -B native/tools/test-compare-hosted-gpu.py` passed 5/5 and `git diff --check` passed. This remains synthetic harness evidence only, with no live GPU or DAW claim. The PR remains draft and unarmed pending CI and exact-head review.
- Astra continues to hold PR 20 because its validator does not independently enforce the approved SDK archive SHA-256 and Vellum version/digest in build provenance. PR 21 has no actionable documentation finding.
- The corrected Pulp SDK configure was started in `/Users/danielraffel/Code/pulp-tone3000-sdk-lock/build-v0213-sdk` against the public Vellum v0.2.13 lock. Build output remains unverified until configure, build, install, provenance stamping, and forbidden-marker scans complete.

## Execution loop recovery — 2026-12-26T01:03Z

- PR 20 validator repair was pushed at exact head `1ca22476aa28b922bdd39c3c667ab5688db72a03`. It now requires `pulp_sdk.archive_sha256`, `pulp_sdk.vellum_version`, and `pulp_sdk.vellum_archive_sha256` to match explicit validator inputs for every format. The synthetic suite passes 15/15 and `git diff --check` is clean. Astra exact-head review is pending.
- PR 24 lane-identity repair is pushed at exact head `073e3f3601f2e4a809574d3c4a1b093d99c1e7d9`. It remains draft and unarmed pending CI and fresh exact-head Astra review.
- The corrected Pulp/Vellum configure succeeded in `build-v0213-sdk-correct` after selecting the verified Skia cache generation with `libdawn_combined.a` SHA-256 `dd3b0b925d35c05198e8a0b322cc8cd665c003b50a4072058d69796b67fdf060`. The governed Release build is running with 1,508 targets. Toolchain differences are warnings from the host manifest and do not yet constitute a release artifact.

## Execution loop recovery — 2026-12-26T01:05Z

- PR 21 checklist integration was extended at exact head `f6f746e` to invoke the fail-closed v0.0.4 validator with explicit Pulp SDK archive and Vellum archive inputs. It now requires the corresponding build-info fields and retains validator output with the package hash. The PR remains draft and unarmed pending CI and exact-head review.
- M5s inspection found no new v0.0.4 corrected package or live Logic, REAPER, or Pro Tools receipts. Existing M5s publication candidates are older unsigned or v0.0.3-era artifacts and remain inadmissible for this release.

## Execution loop recovery — 2026-12-26T01:10Z

- PR 21 checklist repair advanced to exact head `42c6964`. The checklist now computes SHA-256 directly from the Pulp SDK and Vellum archive files before signing, passes archive paths to the validator, and runs the final validator after notarization and stapling so ticket, Gatekeeper, PACE, and strict-codesign checks apply to the final bytes. `git diff --check` passed before push. The PR remains draft and unarmed pending CI and exact-head review.
- The corrected Pulp SDK governed build is still active in `build-v0213-sdk-correct`, at approximately target 946/1508. Warnings are compiler diagnostics only. No SDK artifact is admitted until build exit, install, provenance stamp, full forbidden-marker scan, and archive hash are recorded.
- M5s recovery verified Logic 13.0.1, REAPER 7.86.0, and Pro Tools 26.4.1 are installed, but only an old rejected v0.0.3-era candidate is available. A prepared-only host manifest exists and is explicitly not a live receipt. No corrected v0.0.4 package or live host receipt has been found.

## Execution loop recovery — 2026-12-26T01:15Z

- The corrected Vellum v0.2.13 Pulp build completed successfully in `build-v0213-sdk-correct` at 1,508/1,508 with governed-build exit 0. It installed to `/Users/danielraffel/Code/pulp-sdk-v0213-corrected-diagnostic` for evidence only.
- Installed SDK provenance is `source-install`, `distribution_eligible=false`, source SHA `fd38d5e0cc9c08c0d4eba7002eba9f2d1130338b`, and build profile `release`. The source is not an official Pulp release tag, so this SDK cannot satisfy the TONE3000 validator's required `pulp_sdk.provenance_kind=release` and is held from package builds/publication.
- Vellum provenance is verified v0.2.13 with archive SHA-256 `9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98` and manifest SHA-256 `79860fa1d7b0374f761690a20fd4faad02076189cec6d501306adaafa72dc788`.
- The cache-derived scanner reported `js.runtime-import-literal (__pulpRuntimeImport__)` in `libvellum-skia-dawn-provider-d7578929598a.dylib`, but the active cache has `PULP_ENABLE_JS=ON`, so the `js-off` gate is inactive. This is not a release failure by itself. The build remains held because its provenance is `source-install` with `distribution_eligible=false` and the source is not an official Pulp release tag.
- PR 20 validator exact head is `1ca22476aa28b922bdd39c3c667ab5688db72a03`. It independently hashes both archive files, rejects omitted or byte-mutated archives, and passes 18/18 synthetic cases on Python 3.14.6 and 3.9.6. It remains draft and unarmed pending Astra exact-head review.
- The prior PR 24 short/full SHA was corrected to the verified remote head `073e3f3601f2e4a809574d3c4a1b093d99c1e7d9`.
- M5s recovery is complete. The supplied surface is closed, installed TONE bundles are v0.0.1, no AAX or live DAW process is present, and no v0.0.4 package or live Logic/REAPER/Pro Tools receipt exists. Prepared-only manifest SHA-256 remains `f06e4a1c0de4afd8eec1f4027570ef0b81b80eb2fd295d9395f42cfc73ea581f`.

## Execution loop recovery — 2026-12-26T01:19Z

- Astra exact-head review passed PR 20 `1ca22476aa28b922bdd39c3c667ab5688db72a03` with 18/18 validator tests, PR 21 `9933226895a15bf92f6f2eaa3f5c63ac88b62298` with source identity and SDK eligibility checks, and PR 24 `073e3f3601f2e4a809574d3c4a1b093d99c1e7d9` with 5/5 synthetic matrix tests. No further actionable findings were reported in these heads. All remain draft and unarmed.
- Current CI read shows PR 20 Linux and analysis green, Windows in progress, macOS queued. PR 21 and ledger PR 23 have analysis partly green, Linux/Windows in progress, macOS queued. PR 24 has Linux, Windows, and analysis green, macOS queued. No merge or publication claim is made.
- A second governed SDK configure is now running with the official release-profile shape for macOS arm64: `PULP_PROFILE=release`, `PULP_UI_FROM_VELLUM_IN_TREE=OFF`, JS enabled by the source default, development build and bridge off, and the verified Skia Dawn archive. This is a fallback candidate only. The release matrix requires the post-cutover darwin-arm64 Vellum UI mode, so a separate UI-enabled Vellum integration build and an official tagged Pulp source are still required before release use.

## Execution loop recovery — 2026-12-26T01:22Z

- PR 24 was repaired at exact head `c138b0099954f7af2c2d68cda693b1e3da80545b`. Each `instance_gpu.blocks` value must now equal that run's delivered GPU block count, with a regression that mutates one lane while keeping the aggregate total unchanged. The synthetic suite passes 6/6 and `git diff --check` is clean. Fresh Astra review is pending. This remains synthetic harness evidence only.
- Astra's earlier PR 20, PR 21 and PR 24 findings were repaired and rechecked. PR 20's new Distribution-ref hardening is in progress on the validator branch.

## Execution loop recovery — 2026-12-26T01:23Z

- Fresh Astra review passed PR 20 exact head `af3bfae66e051a6a6d2f76c83d998160136af6bf`. Distribution choice, receipt/component mapping, missing/duplicate/unversioned/cross-mapped refs, and historical pkgbuild manifest cases are fail-closed. PR 24 exact head `c138b0099954f7af2c2d68cda693b1e3da80545b` also passed review with per-lane block-count enforcement and 6/6 synthetic tests. Both remain draft and unarmed while CI and standing review are pending.

## Current exact-head summary — 2026-12-26T01:24Z

- Superseding the earlier historical observations, the current remote heads are PR 20 `af3bfae66e051a6a6d2f76c83d998160136af6bf`, PR 21 `9933226895a15bf92f6f2eaa3f5c63ac88b62298`, PR 23 `00ad5c7f3ecf1ac651c4abf1cdd9d876c710bba8`, and PR 24 `c138b0099954f7af2c2d68cda693b1e3da80545b`. Astra has reviewed PR 20 and PR 24 at these current heads. Earlier heads named in prior entries are superseded and are not approval evidence.

## Execution loop recovery — 2026-12-26T01:26Z

- PR 21 exact head `9a3c7dc466a77a5a1b6e99a48d6b87dbd53063e1` passed fresh Astra review. Archive hashes are computed and recorded before CMake, TONE/Pulp source SHAs are exact and clean, and the SDK provenance eligibility checks are fail-closed. The remaining producer identity dependency is the separate PulpBuildInfo change.
- PR 24 exact head `c138b0099954f7af2c2d68cda693b1e3da80545b` passed fresh Astra review with 6/6 synthetic tests. It remains synthetic-only.
- A diagnostic TONE3000 v0.0.4 configure succeeded against the corrected Vellum v0.2.13 SDK prefix. A governed focused build is running for Standalone, AU, VST3, CLAP, eligibility, rig-state, and renderer targets. This build is diagnostic only because the SDK provenance is source-install and not release-eligible.

## Execution loop recovery — 2026-12-26T01:30Z

- Diagnostic TONE3000 v0.0.4 build against the source-install SDK completed with governed exit 0. Eligibility executable reported `GPU eligibility: 8 cases passed`. Diagnostic bundle tree hashes are Standalone `44d5f524b6c5f8cddf076faf96cd2ac75d6e5839f0e51e63fc4b2b13fd507556`, AU `b22b2b57b5a4b5bb9541a4da5313f181e214e19d7675e17fe79bffb46f2132e2`, VST3 `1a5dd5698d0fc3ea9494c77e98746ae5c89a7e85ef5de0149a56ecc305249896`, and CLAP `b1d6e8e7b33270dbb75b4c4477a661a2b785084e0acc78769f0bb44836ba751a`. These are diagnostic only and carry `pulp_sdk.provenance_kind=source-install`.
- The real diagnostic matrix harness downloaded the pinned A1 model with SHA-256 `ceb53469a19ce278e2235da982ae676cb8d5451a8de22a7ecc7a2617d07224d` and generated a stereo 48 kHz input with SHA-256 `92c59ca63b1a32d88e5ec824bf2d478815584700993571ddfa31a0d892dc541b`. It failed closed at the first 1-instance/32-frame CPU cell because the host reported 5 scheduled deadline misses. The first GPU run also showed 373 delivered and 374 worker-completed blocks with zero fallback. No runtime matrix receipt is claimed.
- PR 24 advanced to exact head `9e5b33a` after auditing that Pulp's transport contract distinguishes worker-completed blocks from callback-side delivered blocks. The parser now rejects completed blocks below delivered blocks, permits legitimate in-flight completion above delivered, and adds a regression. Synthetic tests pass 7/7. Fresh Astra review is pending.

## Execution loop recovery — 2026-12-26T01:31Z

- Astra reviewed PR 24 exact head `9e5b33a7983ecc1dc6b5d57bc508b9898d22e6cd` and confirmed the `completed >= delivered` rule is semantically correct because render-model reports callback-side delivery separately from worker-produced blocks. The 7/7 synthetic suite and diff-check pass. No additional finding remains.
- PR 20 exact head is now `8acbad05e54eb36ae31bc77b7b934815e7fdb5ed`, with 25/25 validator tests and no material Astra finding. PR 21 remains `9a3c7dc466a77a5a1b6e99a48d6b87dbd53063e1` and is Astra-reviewed. These heads remain draft and unarmed pending CI and standing review.

## Execution loop recovery — 2026-12-26T01:34Z

- Diagnostic pre-signing staging against the source-install SDK verified four bundle identities, ad-hoc signatures, and the Vellum provider across eight Mach-O files. The cache-derived active-marker receipt is `/Users/danielraffel/Code/tone3000-on-pulp-native/.git/worktrees/tone3000-sdk-archive-staging/release-review/pre-signing-diagnostic.active.log` with SHA-256 `382c53a83ac9ff8bc9ebd3449ed4c5baa00a8a247e857dcf45cf45409cdf020c`. The helper rejected the source-install SDK and historical signed inputs. This is diagnostic evidence only.
- The failed diagnostic matrix log hashes are CPU first `7364abf15d1c63894fc20ff5fbc2523a116a0434d709b883f80f0b944bb9cd6b`, CPU repeat `2ad421e149a684c860f90679fe4cc6920f0669ec5656c0443f9c1e8185131aa8`, GPU first `ccaa3a90de1ff7e6f46ee2f67d9029c190fd250e0af45e282c4fd5cc19cdacbc`, and GPU repeat `e4082d157d24d2e70cc6c780320c0d8f0f57fc3732628607550a657bfe58876b`. The run remains rejected for deadline misses and is not a release receipt.

## Execution loop recovery — 2026-12-26T01:39Z

- Fresh exact-head Astra review found no actionable findings on TONE3000 PR 20 `8acbad05e54eb36ae31bc77b7b934815e7fdb5ed`, PR 21 `9a3c7dc466a77a5a1b6e99a48d6b87dbd53063e1`, PR 24 `9e5b33a7983ecc1dc6b5d57bc508b9898d22e6cd`, or ledger PR 23 `244fb23ccdc2bc8b3bff3d8fd5284322a3135724`. All remain draft and unarmed. PR 20 has six completed green checks with macOS acceptance queued. PR 21 has its desktop checks green with macOS acceptance queued. PR 24 has its desktop checks green with macOS acceptance queued. PR 23 desktop CI is in progress and macOS acceptance is queued.
- The A1 fixture hash in the diagnostic matrix record is verified against the local 407,452-byte fixture as `ceb53469a19ce278e2235da982ae676cb8d5451a8de22a7ecc7a2617d07224d1`. The failed CPU deadline-miss and GPU in-flight-completion receipts remain rejected runtime evidence, and no matrix gate is relaxed.
- PulpBuildInfo producer head `cca3a4eec2a6d046a150c363442e6946537d702f` passed the focused `cmake-bundle-build-info-contract` script, including installed SDK archive identity and Vellum archive identity cases. Its full gates exposed one stale generated-manifest input that is being repaired in isolation before any push.
- The official-profile Pulp SDK build remains active in `build-v0213-sdk-release` with `PULP_PROFILE=release`, `PULP_UI_FROM_VELLUM_IN_TREE=OFF`, and JS enabled. It has not yet produced an installed, release-eligible SDK. No TONE3000 package, signing, notarization, host receipt, or publication uses this build.
- The public Vellum v0.2.13 archive remains verified, while the only completed local Pulp SDK remains `source-install` and `distribution_eligible=false`. The held source-install SDK is still disallowed for publication.

## Execution loop recovery — 2026-12-26T01:41Z

- Pulp v1.312.0 is publicly released at https://github.com/Generous-Corp/pulp/releases/tag/v1.312.0. The darwin-arm64 SDK asset downloaded successfully with SHA-256 `2f99c4e7dd2e22116c62648f025b4a8b05a644b88c92ad9b8662f2f2193ed026`, matching the release asset digest. Its `sdk-provenance.json` reports `kind=release`, `source_git_ref=v1.312.0`, `source_git_sha=dd72be54ebc01cf663e7e800e398f0de9c929684`, and `distribution_eligible=true`.
- The official v1.312.0 SDK is still held from TONE3000 release use. Its installed Vellum record is v0.2.12 with archive SHA-256 `3f872f077284de30f1003883d1fef3e91e3372d61d90386b5a5b52e09b200c15`, and the bundled provider `libvellum-skia-dawn-provider-654ae8fbd3f9.dylib` contains forbidden development markers including `register_platform_services_exec_api`, `execAsync`, `PULP_SKP_CAPTURE_DIR`, `PULP_TEST_POINTER_DRAG`, `PULP_PARTIAL_REPAINT`, and `PULP_PARTIAL_RENDERING_DEBUG`. This is concrete evidence that the public Pulp release remains coupled to the stale Vellum SDK and cannot be published for v0.0.4.
- The release-validator review found two canonical marker strings not covered by the current TONE3000 matcher: `PULP_TRACING_COMPILED_IN__DO_NOT_SHIP` and `PULP_RELOAD_DEV_WATCHER_ACTIVE`. A local validator repair with synthetic regressions is in progress. No existing package or SDK is admitted based on this discovery.
- PR23 current branch head is `b7bc1d0fa900b182990e05774bd48182d4a2289c`. The ledger entries above are the current record, and earlier exact-head summaries are historical observations only.

## Execution loop recovery — 2026-12-26T01:42Z

- The official v1.312.0 SDK release was independently downloaded and its 197,048,178-byte archive hash verified as `2f99c4e7dd2e22116c62648f025b4a8b05a644b88c92ad9b8662f2f2193ed026`. It is held because its own provenance record pins Vellum 0.2.12 and the bundled provider fails the forbidden-marker scan. The public release therefore does not satisfy the corrected Pulp/Vellum gate.
- The long-running source-profile `build-v0213-sdk-release` was stopped after this official release inspection showed that completing it would only produce another untagged source-install SDK. No artifact from that build was admitted, and the host is available for independent tests and later corrected-SDK work.

## Execution loop recovery — 2026-12-26T01:44Z

- Read-only SSH inspection of M5s confirms the installed AU, VST3, and CLAP bundles are version `0.0.1`, built from source SHA `f2d6f5570b9215fa15623d1c2b6bc678aecf5d38` with Pulp SDK `1.301.0` and `provenance_kind=source-install`. They are not v0.0.4 evidence. The available M5s package hashes are historical only: universal package `5b0e32cf9068713825dacd375b2b7847d1beda2bb5506dd578bc6baeacdee8e5`, arm64 package `4fd5dab097d43898b0afe59c0f316074af78726a78814c91b09e6c5cb0773084`, notarized-install package `7397918f7ba8ac64457b93e9be28a590dc0b5dddbe12aa6d9644766c7f3eb220`, and another universal package `33d82369bce2d4c8f4576ef495f3b9c509915f8cab706bd71070fa1507d6497b`.
- No corrected v0.0.4 package, AAX bundle, or live Logic, REAPER, or Pro Tools receipt is present on M5s. These historical files remain excluded from release claims.

## Execution loop recovery — 2026-12-26T01:45Z

- Fresh exact-head Astra-style review of TONE3000 PR 20 `ed22e7bb1e1547e4de1d611c609a80809483e790` found no material finding. The validator now rejects `PULP_TRACING_COMPILED_IN__DO_NOT_SHIP` and `PULP_RELOAD_DEV_WATCHER_ACTIVE` in addition to the existing forbidden markers. `python3 -B tools/release/test_validate_v004.py` passed 25/25, `py_compile` passed, and `git diff --check` passed.
- Current open TONE3000 PR heads are PR 20 `ed22e7bb1e1547e4de1d611c609a80809483e790`, PR 21 `9a3c7dc466a77a5a1b6e99a48d6b87dbd53063e1`, PR 23 `ac3a3596896c63c86be37b61e1dca620f3785da9`, and PR 24 `9e5b33a7983ecc1dc6b5d57bc508b9898d22e6cd`. PR 19 remains open at `1bab28218a45541c13beb327b86ce83a2aca7542`. All are draft and unarmed. No PR has been self-approved or self-merged.
- PR 20 evidence is validator-only and synthetic. The corrected SDK, live runtime matrix, live Logic/REAPER/Pro Tools receipts, signing, notarization, stapling, Gatekeeper verification, and public v0.0.4 publication remain open.

## Execution loop recovery — 2026-12-26T01:46Z

- PR23 ledger branch advanced to exact head `692978772e6ef3715da7bbb94200ed953f86a155` after the exact-head review inventory. The 01:45 inventory line's `ac3a359` value was the immediately prior head and is superseded by this line.

## Execution loop recovery — 2026-12-26T01:47Z

- TONE3000 PR 19 exact head `1bab28218a45541c13beb327b86ce83a2aca7542` is fully green, including macOS acceptance. It remains draft because its helper is prepared-only and no live host receipt exists.
- Pulp PR 14271 exact head `7bf275f8e9ede8fbf97c9e843f0863b7c3e2daa8` pins the public Vellum v0.2.13 release and has an exact-head `review-verdict` APPROVE. Its Linux, Vellum, release-configure, and supporting checks are green. The editor-host slice and macOS checks are still pending, so no merge or corrected SDK publication is claimed.
- Pulp PR 14187 remains draft at `3ec155fa0b033bcda0e62180816981c73fb81ac5` with a failed/pending review-verdict from the old head. A local repair and current-main merge are still required before any new head can be reviewed.

## Execution loop recovery — 2026-12-26T01:48Z

- Astra repaired TONE3000 PR 21's checklist wording at exact head `5207e10d56a680d94c80a2c216786fc0da61e60`. The checklist now says to retain the governed build output containing archive hashes instead of claiming a file the pre-configure block does not write. `bash -n` and `git diff --check` pass, and Astra found no further material issue. PR 21 remains draft and unarmed.
- PulpBuildInfo producer repair head `d835059f02655420ef3b1ee42c18b2162d8ea649` passed the focused bundle-build-info contract, including installed SDK/Vellum identity, source null identity, provider selection, and retire-layout cases. It remains unpushed while current-main integration and the remaining gates are finalized.

## Execution loop recovery — 2026-12-26T01:56Z

- The recovered A2 implementation lane configured against the public Vellum v0.2.13 manifest `79860fa1d7b0374f761690a20fd4faad02076189cec6d501306adaafa72dc788` and verified the locked Dawn archive `dd3b0b925d35c05198e8a0b322cc8cd665c003b50a4072058d69796b67fdf060`. Its governed CPU/spec suite passed 81 assertions across 6 cases, and the Vellum Dawn bootstrap passed 14 assertions across 3 cases with `PULP_REQUIRE_GPU_ADAPTER=1`. Linked provider SHA-256 is `8ec77457224ea5eaab4c15b063ab595116709523f3c260a67603831483b2576c`. These are provider-contract and adapter-bootstrap receipts, not a claim of A2 realtime support.
- A2 raw log hashes are CPU/spec `60bb8ed455db2f396c728ea839435bcf2280d18bb65cba5614067f96b64597c8` and bootstrap `f4fd1b1329729308b2048e8f133f9513d4983a0003510ececed1231b3c8caae0`. Native A2 tests are still compiling in the isolated lane.
- The merged-current-main PulpBuildInfo gates ran all available static and contract stages, with the focused contract passing. The generated-manifest configure lane could not be completed on this overloaded host because the available Vellum/Dawn cache reported `expected dd3b0b925d35c05198e8a0b322cc8cd665c003b50a4072058d69796b67fdf060, got 9012e32207a540c5eaa8f60afb3377381a3d5de66d3fa57e5ae029ec57b494bc`. This is an environment/cache gate hold, not a code-pass claim. CI and a light gate host remain the proving route.
- PR24's current synthetic matrix harness passed 7/7 tests and diff-check at its exact head, still with no live GPU, DAW, or release-runtime claim.

## Execution loop recovery — 2026-12-26T01:57Z

- Pulp PR 14279 is open draft and unarmed at exact head `d835059f02655420ef3b1ee42c18b2162d8ea649`. Astra review found no actionable code or test finding. The focused `test_bundle_build_info_contract.cmake` receipt passed with `bundle_build_info_contract_verified=true`, including installed SDK/Vellum archive identity, source-tree null identity, provider selection, and retire-layout cases.
- A full `tools/scripts/gates.sh origin/main` run on this overloaded host passed the available static stages but was halted during generated-test-manifest configure because the available cache reported Dawn `expected dd3b0b925d35c05198e8a0b322cc8cd665c003b50a4072058d69796b67fdf060, got 9012e32207a540c5eaa8f60afb3377381a3d5de66d3fa57e5ae029ec57b494bc`. This is an environment/cache hold, not a full-gates pass.
- PR 14279 has no release eligibility or SDK publication claim. The producer remains unmerged and downstream TONE3000 packaging remains held until a valid gate host or CI proves the exact cache and provenance inputs.

## Execution loop recovery — 2026-12-26T01:59Z

- The isolated A2 Dawn provider lane compiled `pulp-test-gpu-dawn-shared-io-a2` and ran the native Metal session tests successfully with 2,012 assertions across 2 tests. The tests cover temporal taps across slots, independent reset behavior, and failure retirement without exposing output. This remains provider-owned execution evidence and does not claim A2 realtime support for the blocking-readback probe.
- The native build receipt log SHA-256 is `d0d199853466e50b102c8a22267c833689b11161825ffb9d4c51cc99284de4d0`. The corrected-oracle configure log SHA-256 is `000c4e80e8b8fff5c0444199f13df79ff7816378340c3450d629a09221c5978a`. The isolated branch still needs its exact commit and Astra review before any PR update.

## Execution loop recovery — 2026-12-26T02:00Z

- Pulp PR 14279 exact head `d835059f02655420ef3b1ee42c18b2162d8ea649` is now open draft with CI running. Its focused producer contract and Astra review are complete, while the required review-verdict and release-path checks remain pending. No SDK or release artifact is admitted.
- TONE3000 PR 21 exact head `5207e10d56a680d94c80a2c216786fc0da61e60` is fully green, including macOS, but remains draft because the required standing `review-verdict` is absent. PR 20 and PR 24 still have their macOS acceptance checks queued. PR23 ledger head is `643713a3738296ed4f5d178ebadd70b0297e0ecd` with macOS acceptance queued.

## Execution loop recovery — 2026-12-26T02:01Z

- A2 native provider test changes are committed locally on the isolated Pulp branch at `9b76caea5efa8f3b3ca627c29d83acec04131274` with tree `7b7b064c4d5ad23bc93b0c0aa130696f5e5bdc`. `git diff --check` and dead-test guard pass. The governed Release arm64 test binary is 1,474,816 bytes with SHA-256 `742a3fd1db0ba9861036bc4af08db765b9eabd461d0b1ea90f89b20d02d899f2`.
- With a required GPU adapter, the native A2 test passed 2,012 assertions in 2 tests across three consecutive CTest repetitions. Final receipt logs are `native-final.log` SHA-256 `7d4e4e8b1c77a9ccd65f86692365e5d5a895c7a96dd4d713614ea4c8dd536aab` and `native-ctest.log` SHA-256 `adf553aea2fa10b0077c28ad1c7bebb3cdc1caca6ca96843d5368c785bd3b686`. Astra exact-head review is in progress. No push, approval, merge, or A2 realtime claim is made.
- A private real-fixture render completed 612/612 terminal completions per model on the Apple M5 Max with no runtime copies, maps, writes, or fallbacks. Residual calculation and exact fixture hashes remain in progress, and this private diagnostic is not a blocking-readback or public realtime receipt.

## Execution loop recovery — 2026-12-26T02:01Z correction

- A2 artifact paths are explicit. The governed build transcript is `/Users/danielraffel/Library/Logs/tone3000-release/a2-session/a2-native-build2.log` with SHA-256 `d0d199853466e50b102c8a22267c833689b11161825ffb9d4c51cc99284de4d0`. The 2,012-assertion test output is `/Users/danielraffel/Library/Logs/tone3000-release/a2-session/native-final.log` with SHA-256 `7d4e4e8b1c77a9ccd65f86692365e5d5a895c7a96dd4d713614ea4c8dd536aab`, and the three-repeat CTest transcript is `/Users/danielraffel/Library/Logs/tone3000-release/a2-session/native-ctest.log` with SHA-256 `adf553aea2fa10b0077c28ad1c7bebb3cdc1caca6ca96843d5368c785bd3b686`.

## Execution loop recovery — 2026-12-26T02:04Z

- Astra exact-head review confirmed the A2 test commit `9b76caea5efa8f3b3ca627c29d83acec04131274` is structurally sound and has no actionable finding. The exact governed binary hash `742a3fd1db0ba9861036bc4af08db765b9eabd461d0b1ea90f89b20d02d899f2` belongs to that prior build output and is no longer present in the current worktree after later isolated edits. It remains historical evidence tied to the commit and receipt logs, not a current-file identity claim. The current uncommitted binary hash is `bc5387...` and is not release evidence.
- The A2 lane is extending coverage for a healthy second session while one fails, explicit fault-callback consumption before drain, and observable sample position across wrap seeds. No A2 realtime, eligibility, live-host, or shipping-SDK claim is made.

## Execution loop recovery — 2026-12-26T02:04Z

- Exact-head review of the 02:01 A2 entry confirms commit `9b76caea5efa8f3b3ca627c29d83acec04131274` has tree `7b7b064c4d5ad23bc93b0c0aa130696f5e5bdc`, and the preserved `native-final.log` and `native-ctest.log` hashes match the recorded 2,012-assertion receipts. The binary digest `742a3fd1db0ba9861036bc4af08db765b9eabd461d0b1ea90f89b20d02d899f2` is historical build output and is not present in the current worktree. The current uncommitted binary is a different hash and is not evidence for the committed test head. No current binary identity is claimed until the exact file is preserved or rebuilt from the exact commit.

## Execution loop recovery — 2026-12-26T02:08Z

- Re-ran the exact current TONE3000 PR 20 validator head `ed22e7bb1e1547e4de1d611c609a80809483e790`: 25/25 tests passed, `py_compile` and `git diff --check` passed. Captured output `/Users/danielraffel/Code/tone3000-release-validation/artifacts/recovery-20261226/pr20-validator.log`, 124 bytes, SHA-256 `178f2c89c3613e5c8326f438da8b9d892a02c1e232acd7aaf7c58e5394d24bf9`.
- Re-ran the exact current TONE3000 PR 24 matrix harness head `9e5b33a7983ecc1dc6b5d57bc508b9898d22e6cd`: synthetic suite 7/7 passed and `git diff --check` passed. Captured output `/Users/danielraffel/Code/tone3000-gpu-matrix-receipts/artifacts/recovery-20261226/pr24-matrix.log`, 105 bytes, SHA-256 `880d419a972862dceff1145b03b458e7b9eb2d904723af5cb30bed03157407ce`. This remains synthetic-only evidence.
- Current remote PR heads were reread. TONE PR20 `ed22e7bb1e1547e4de1d611c609a80809483e790` has Linux, Windows, and analysis green with macOS queued. PR21 `5207e10d56a680d94c80a2c216786fc0da61e60` is fully green including macOS but lacks standing review-verdict. PR23 `8f682953ce41285bf785257b246a08b7242b6c1b` has desktop checks in progress and macOS queued. PR24 `9e5b33a7983ecc1dc6b5d57bc508b9898d22e6cd` has desktop checks green with macOS queued. No PR was armed, approved by this session, merged, or used for publication.

## Execution loop recovery — 2026-12-26T02:09Z

- The A2 current-main source-selftest sweep recorded 341 entries, with 340 passing and one `clean-lane-builds-selftest` CTest timeout at its 120-second limit. The direct source-selftest script independently passed 185 tests in 168.563 seconds. This is host/test-timeout evidence and is not a release-gate pass.
- The isolated A2 test head `afa0de0c02a294635a6055f1ae50a7499e424761` still needs the bounded failure-consumption isolation fix committed and reviewed. Its healthy-peer and failure-retirement checks remain provider evidence only.

## Execution loop recovery — 2026-12-26T02:12Z

- Reconnected to the supplied M5s host over SSH after the restart. Installed TONE3000 AUv2, VST3, and CLAP bundles are all version `0.0.1`. Their executable/provider hashes are AU `dbe4a1b3b60facdc3d0d8d0098961def42448aa9c7be037d7568a5b3740f609f` / `2341479aadfcde130009709cde7708e6e37626dcdf8fd0ff6e68ef39048aa4a2`, VST3 `f9c002076cda59465e64dfd88c5a091998e866c6ae361f076457be32b3a47c64` / `346af47d30290c4574636e5a59d2d11d0eea2252292eb924bbd26201e17b9185`, and CLAP `1bf99567ccfd768c326e767fb27e916dacd674143740d3503e4c1f8334c2059b` / `3de6620a44d5922944b242c9a49faf0743532f90c314cadfe436af7e07958b4e`. No AAX bundle or running Logic Pro, REAPER, or Pro Tools process was observed. These are historical/pre-release install facts and cannot serve as v0.0.4 receipts.

## Execution loop recovery — 2026-12-26T02:13Z

- Astra exact-head review passed the isolated A2 test head `0746988e2588539f6478d526a289310c68be16c4` with tree `5640975ed302f1f75849af5557a00a3a6740edb0`. The bounded callback-consumption loop, healthy-peer isolation, and opt-in quiescent position probe have no actionable findings. Focused Metal tests passed 3,137 assertions across 3 cases, with three consecutive CTest repetitions. The test binary is 1,476,736 bytes, SHA-256 `b86f73366da7562e31d6311879811cee1447aadf6d9b4ec119285df16cabae44`.
- Private real-fixture diagnostic receipts for that exact head are `/Users/danielraffel/Library/Logs/tone3000-release/a2-session/position/metrics.json` (30,159 bytes, SHA-256 `d3e26ef8c828f05208f751041709158ca1de29e7d89b7f6ce1035aaa0b5f73f5`), `environment.json` (5,308 bytes, SHA-256 `edde00f216cd7998b2be36851889fa5ab3104a98f4d4468092efa5c2a9a4c9c0`), and `tone-a2-private-oracle` (531,320 bytes, SHA-256 `1735ae64235a23abfbfa26300d7c0ea5a3b6237807f1384fa87f55d270b420ba`). These are provider-only and diagnostic. They use blocking host-side waits and make no A2 realtime, eligibility, live-host, or release claim.
- The reviewed test commit is being applied to the locally owned PR14187 integration lane after a current-main merge. No push, approval, merge, SDK admission, or publication claim has been made yet.

## Execution loop recovery — 2026-12-26T02:13Z correction

- The 3,137-assertion run is preserved by `position.log` SHA-256 `a991249d840b03a72edddbc042a0aaba50238c8558fd76f8ecde825a2fcbe8c2` and `position-ctest.log` SHA-256 `2e3d498232edb436c62815301a1354b53f8f2bec668815f54e08e8870846f85d`. The earlier `native-final.log` remains limited to the pre-position 2,012-assertion run.
- The reported 1,476,736-byte binary digest `b86f73366da7562e31d6311879811cee1447aadf6d9b4ec119285df16cabae44` is treated as historical output for commit `0746988e2588539f6478d526a289310c68be16c4`; the exact binary is not currently preserved in the worktree, so it is excluded from current-artifact identity claims.

## Execution loop recovery — 2026-12-26T02:14Z

- Downloaded and verified the public Vellum v0.2.13 darwin-arm64 archive at `/Users/danielraffel/Code/tone3000-release-validation/artifacts/recovery-20261226/vellum-sdk-0.2.13-darwin-arm64.tar.gz`, 75,520,545 bytes, SHA-256 `9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`.
- Ran the fail-closed validator against the existing candidate `/Users/danielraffel/Code/tone3000-on-pulp-native/build-v0.0.3-check/eval-candidate/TONE3000-0.0.4.pkg` using the official Pulp v1.312.0 archive and verified Vellum v0.2.13 inputs. It exited 1 with `FAIL: invalid or held Pulp SDK version`. The rejection transcript is `/Users/danielraffel/Code/tone3000-release-validation/artifacts/recovery-20261226/held-candidate-validator.log`, SHA-256 `019cc42e1c4d0969de213e137dcad83e550a2ffd1b7e9648a2f13a212b290838`. No held SDK or rejected package was used for release work.

## Execution loop recovery — 2026-12-26T02:17Z

- M5s inspection found an older AAX pilot under `/Users/danielraffel/Code/tone3000-m5s-aax-pilot` at source HEAD `ba85fe0f135f9ae1ce0d5c12af4df890ddf0a9cd`. Its `build-aax/TONE3000 Remote Signed B.aaxplugin` reports v0.0.4 but embeds Pulp SDK `1.305.2`, Vellum `0.2.8`, and provider `libvellum-skia-dawn-provider-2756d2a8b0e4.dylib`; the build log uses `~/.pulp/sdk/1.305.2`. It is an old held pilot and is excluded from corrected-SDK, live-host, signing, or publication evidence. No current live-host receipts were found.
- The first new A2 P2 repair is committed locally at `a975dc3556abe448086a74fc0a4326af715ba036` with tree `6742737e3222fc4ba6bec8b4890dc6a400beb0ce`. Its pre-fix poison-before test caught sequence 1 being admitted on a free slot. The governed Metal test passed 3,145 assertions in 3 cases. `poison-before.log` SHA-256 `7e65606ca29d8d7fbd6de79a66531aa021096df044c541514abc744a52add985`; `poison.log` SHA-256 `c6c810652f3368335d0044dd59e3b70f89eca5c0a730c0b1d05527f6d6472c37`. Diagnostic-timeout ownership remains open and no integration or realtime claim is made.

## Execution loop recovery — 2026-12-26T02:18Z

- Re-ran the exact PR20 validator suite under system Python 3.9.6. All 25 tests passed. Captured output `/Users/danielraffel/Code/tone3000-release-validation/artifacts/recovery-20261226/pr20-validator-py39.log`, 124 bytes, SHA-256 `71909f49b6c320a3d3a4368c8b3e2299694598a52d02042d75715ad2fdb8ddcb`. This remains synthetic validator evidence only.
- Astra’s current A2 review has two open P2s on the reviewed test lane: the second slot must be proven unable to admit work after poison before drain, and timed-out diagnostic map/readback callbacks must be shown to remain inside the drain barrier. The A2 integration gate remains open until both repairs have exact tests and a fresh clean review.

## Execution loop recovery — 2026-12-26T02:19Z

- Pulp PR14271 remains open at exact head `7bf275f8e9ede8fbf97c9e843f0863b7c3e2daa8`. All completed checks, `review-verdict`, release-configure, Linux, Vellum, and editor-host checks are successful. The required macOS check remains queued. No corrected Pulp SDK is admitted until that check runs and the PR is merged with the exact head verified.

## Execution loop recovery — 2026-12-26T02:19Z

- Pulp PR14279 remains draft at exact head `d835059f02655420ef3b1ee42c18b2162d8ea649`. Source selftests, Linux, release-configure, and trusted-base checks are successful. Version/skill sync and Windows CLI compile are in progress, with macOS queued. The producer remains unmerged and no SDK or release artifact is admitted.

## Execution loop recovery — 2026-12-26T02:20Z

- M5s exact checks on the old `TONE3000 Remote Signed B.aaxplugin` pilot found a 55 MB bundle with inner executable SHA-256 `14ce0b91e25e10466ad3081b65c1df95226d761c59ad5f1b5c4bc4898e6b26e1` and provider SHA-256 `fce50bcd21033d9968b1c5102b0e35b2fc01a23b8cddd30eae75751145c35d3d`. `codesign --verify --deep --strict` passed, but `stapler validate` reported no ticket and `spctl -a -t install -vv` rejected it as `Unnotarized Developer ID`. This old pilot remains excluded from v0.0.4 release evidence.

## Execution loop recovery — 2026-12-26T02:21Z

- A `strings` scan of the old M5s AAX pilot provider `libvellum-skia-dawn-provider-2756d2a8b0e4.dylib` found all six forbidden markers: `register_platform_services_exec_api`, `execAsync`, `PULP_SKP_CAPTURE_DIR`, `PULP_TEST_POINTER_DRAG`, `PULP_PARTIAL_RENDERING_DEBUG`, and `PULP_PARTIAL_REPAINT`. The artifact is provenance-invalid and remains excluded from publication.
- Both A2 review P2s now have failing-before proofs and local repairs. The retained diagnostic timeout/readback ownership repair is `4d3c880dbeb148e8a0551716ee76ef50299f4fd2` with tree `f2260541575da49150cc89d5fb1f07c086e18175`, atop poison repair `a975dc3556abe448086a74fc0a4326af715ba036`. The governed Metal suite passed 3,301 assertions across 4 cases. Runtime log SHA-256 `d4fb780c6bd907b3ecfdcb4b47ce982b3b9aff7ebf3a0fd0c0f6bf8640f57d0b`. A high-effort Astra review of the complete six-commit diff is in progress. No push, integration, or realtime claim is made.

## Execution loop recovery — 2026-12-26T02:21Z detail

- The A2 repair range is `52e18ff83b97b5ee5e7d14dbb81a176f589fb0de..4d3c880dbeb148e8a0551716ee76ef50299f4fd2`, with `git diff --check` clean against current main. Failing-before and proving receipts are preserved under `/Users/danielraffel/Library/Logs/tone3000-release/a2-session/`: `poison-before.log` 913 bytes, SHA-256 `7e65606ca29d8d7fbd6de79a66531aa021096df044c541514abc744a52add985`, failed `REQUIRE_FALSE(submit(session, 1, kFrames, 1.0f))`; `poison.log` 389 bytes, SHA-256 `c6c810652f3368335d0044dd59e3b70f89eca5c0a730c0b1d05527f6d6472c37`, passed 3,145 assertions across 3 cases; `map-before.log` 869 bytes, SHA-256 `77502f7802facfa29f075aad2b582b97d2e38e85036ef40906d02c0724333fc6`, failed `REQUIRE_FALSE(provider->can_resume_after_drain())`; `map.log` 470 bytes, SHA-256 `d4fb780c6bd907b3ecfdcb4b47ce982b3b9aff7ebf3a0fd0c0f6bf8640f57d0b`, passed 3,301 assertions across 4 cases. Three CTest repetitions passed. Astra and independent long comparison remain in progress.

## Execution loop recovery — 2026-12-26T02:23Z

- Astra exact-head review is clean for the full A2 repair range through `4d3c880dbeb148e8a0551716ee76ef50299f4fd2`, tree `f2260541575da49150cc89d5fb1f07c086e18175`. P2 #1 is fixed by poisoned-stream gating and explicit free-second-slot refusal before drain. P2 #2 is fixed by retaining `PositionMap` and callback state through drain, rejecting submit/reset/release while retained, and unmapping only after callback status is observed. The exact-head Dawn test passed 3,301 assertions in 4 cases twice, and `git diff --check origin/main...HEAD` is clean. This is provider-contract evidence only and makes no A2 realtime claim.
- The PR14187 integration lane has a clean fresh worktree based on exact head `3ec155fa0b033bcda0e62180816981c73fb81ac5`. It will cherry-pick the six reviewed commits and run the focused governed gate before one fast-forward push to `feat/gpu-a2-provider-prototype`. No push, approval, merge, or publication claim has been made yet.
- Additional private checks on the exact A2 head passed randomized-order 3,301/4 and 50/50 real zero-budget map-timeout repetitions. Private Lite and Full 48 kHz/128 renders each completed 612/612 terminals and matched their shipping NEON oracles bit-for-bit with no maps, copies, writes, or CPU fallback. `map/metrics.json` is 30,149 bytes, SHA-256 `ddb2a561b0e0721b475a3b0234b416bfd7e3e0a912527eb4b92a699237579c74`; `map/environment.json` is 5,298 bytes, SHA-256 `a3817ca0bc8dc3b518dc04766e15c401a172747d223441c1351a19a0aecfde3e`. These remain private diagnostic evidence and do not claim realtime support.

## Execution loop recovery — 2026-12-26T02:23Z binary preservation

- The exact current A2 proving binary is now preserved at `/Users/danielraffel/Code/pulp-a2-dawn-session-proof/build/test/pulp-test-gpu-dawn-shared-io-a2`, 1,477,360 bytes, SHA-256 `cfb6c620d83ae80b01a096ad84f6c2f0719075db9c5d9bbb08f7c19bdcc29cdd`, built from commit `4d3c880dbeb148e8a0551716ee76ef50299f4fd2` and tree `f2260541575da49150cc89d5fb1f07c086e18175`. It passed 3,301 assertions across 4 cases. The earlier 1,476,736-byte `b86f733...` binary remains historical for the prior reviewed head.

## Execution loop recovery — 2026-12-26T02:24Z

- The clean PR14187 integration worktree `/Users/danielraffel/Code/pulp-a2-pr14187-push` now contains six cherry-picked A2 commits on top of remote PR14187 head `3ec155fa0b033bcda0e62180816981c73fb81ac5`. Local head is `2bf3dd6606`, `git diff --check origin/main...HEAD` is clean, and the branch remains unpushed. The focused governed test and normal pre-push review/preclaim are the next actions before a single fast-forward push to `feat/gpu-a2-provider-prototype`.

## Execution loop recovery — 2026-12-26T02:24Z

- The six-commit sr codex Astra review found one additional P2 in staged readback only. A cancelled staged map observed before queue/scope completion can still admit sequence 1. Imported-memory and timeout-lifetime paths passed. Review receipt `/Users/danielraffel/Library/Logs/tone3000-release/a2-session/astra-map.md` is 3,304 bytes, SHA-256 `40eeec96b150038b7c8ec1f4ea6576291d03ff3837544678d83d7983e8176eb0`.
- PR14187 integration is held again. The prepared six-commit branch must not be pushed until the deterministic staged-cancellation repair has a proving test and fresh exact-head Astra review.

## Execution loop recovery — 2026-12-26T02:24Z gate note

- The six-commit PR14187 integration branch remains local at `2bf3dd6606` and was not pushed. Its focused `pulp build pulp-test-gpu-dawn-shared-io-a2` could not configure on this overloaded host because the cached Dawn archive was `9012e32207a540c5eaa8f60afb3377381a3d5de66d3fa57e5ae029ec57b494bc` instead of the locked `dd3b0b925d35c05198e8a0b322cc8cd665c003b50a4072058d69796b67fdf060`; the checkout CLI also mismatched v1.312.0 versus v1.311.0. This is an environment/cache hold, not a test-pass claim. CI or a valid cache host remains the proving route after the staged-cancellation repair.

## Execution loop recovery — 2026-12-26T02:25Z

- Pulp PR14271 has an exact-head standing reviewer `APPROVE` for `7bf275f8e9ede8fbf97c9e843f0863b7c3e2daa8` from 01:15Z. Its earlier HOLD was repaired. The required macOS check remains queued, so the corrected Vellum v0.2.13 pin is still unmerged and no corrected Pulp SDK is admitted.
- The isolated A2 worktree has staged-cancellation edits in progress on top of reviewed head `4d3c880dbeb148e8a0551716ee76ef50299f4fd2`. The PR14187 integration branch remains untouched until this repair is committed and passes fresh Astra review.

## Execution loop recovery — 2026-12-26T02:28Z

- The staged readback cancellation P2 is repaired in commit `f2ebbfeb3d96db773991ff542f442d8cd0c8fd1f`, tree `4d795f2318a19813a99832748f070379cdbb2545`, parent `4d3c880dbeb148e8a0551716ee76ef50299f4fd2`. The failing-before proof exited 42 at the second-admission assertion with transcript `/Users/danielraffel/Library/Logs/tone3000-release/a2-session/stage-before.log`, 973 bytes, SHA-256 `00976cf32d427d0971854fb322662b3596f5f923a46d70bea9cd25807bf94afb`; its exact test binary was 1,494,160 bytes, SHA-256 `6a5c67c96a9d0d00971e371a40cf0f79592163b1cb8b5c61b015ac6a8a7b9693`.
- The governed fixed suite passed 3,330 assertions across 5 cases. `stage.log` SHA-256 `83764f5b5a906dace11edbe3b1d66adb62e59a53a33df9ede2ef34d454cba826`; exact `stage-test` binary is 1,494,160 bytes, SHA-256 `43545f980871a6d7ae07ed63a11b39032a9ef31cb25545a0cc305c0bfc05585`. A fresh high-effort Astra review of the seven-commit range and full private retests are running. PR14187 integration remains held.
- PR14271 macOS remains queued. PR14279 Version & skill sync is now successful, Windows CLI compile remains in progress, and macOS remains queued. No corrected SDK is admitted.

## Execution loop recovery — 2026-12-26T02:40Z

- Re-read TONE PR23 from GitHub. Its exact current head is `3ee9f6c86812194851148b1e9c5de78f81b06f46`, matching this ledger worktree. It remains draft and unmerged. The previous remote head was recorded before this cycle; no merge or publication is inferred from the ledger.
- Astra exact-head review found one actionable PR19 receipt-contract gap. The live-host manifest now requires explicit `gpu_status_message`, `cpu_fallback_result`, `impulse_latency_frames`, `full_tail_completed`, and `state_restore_after_restart` fields in addition to the existing host, bundle, rate, block, instance, path, output, dialog, editor, and restart fields. The documentation was updated, syntax and generated-manifest checks passed, and the repair was pushed as TONE PR19 head `23ccc81ceeee925b5fbfc06a1b2db756fb856644`. CI is queued at that exact head and Astra exact-head re-review is requested.
- Exact-head Astra review passed TONE PR20 `ed22e7bb1e1547e4de1d611c609a80809483e790`, PR21 `5207e10d56a680d94c80a2c216786fc0da61e60`, and PR24 `9e5b33a7983ecc1dc6b5d57bc508b9898d22e6cd`; PR24 remains synthetic-only evidence. PR20 validator remains 25/25 and PR24 synthetic matrix remains 7/7. None is merged or release evidence by itself.
- M5s is reachable after restart, but no current TONE3000 v0.0.4 bundles or Logic, REAPER, or Pro Tools processes are installed/running there. The previously observed v0.0.1 installs and held v0.0.4 pilot remain excluded from release evidence. Live-host verification therefore remains an external host dependency while all local preparation continues.

## Execution loop recovery — 2026-12-26T02:43Z

- Astra follow-up found malformed or truncated WAV fixtures could raise an uncaught `EOFError` in the PR19 preparation tool. The tool now catches `EOFError`, `OSError`, and `wave.Error`, emits `readable: false` with the error text, and preserves `prepared_only` plus false live-host/realtime claims. Valid stereo 48 kHz and malformed-fixture smoke tests both passed. The repair is pushed as PR19 head `0f1f1bd7a0fcef722a14fbb5598f4574e90aa5d3`; CI and final exact-head review are pending.

## Execution loop recovery — 2026-12-26T02:47Z

- Marked TONE PR21 ready for review only after its exact head `5207e10d56a680d94c80a2c216786fc0da61e60` was fully green and Astra found no actionable findings. It remains blocked on the external standing `review-verdict`; this session did not approve or merge it.
- PR19 documentation now states that the preparation tool must be invoked once per exact AUv2, VST3, and AAX bundle with separate manifests. The latest PR19 head is `61722ef8ae859efc837d26217902e8ee8f4a4ce1` and remains unarmed while CI reruns.
- A2 provider review is complete through `f2ebbfeb3d96db773991ff542f442d8cd0c8fd1f`, tree `4d795f2318a19813a99832748f070379cdbb2545`. Astra found no actionable findings. Post-commit governed Metal evidence is 3,330 assertions across 5 cases and 15/15 repeated CTest runs. The aggregate receipt is 20,146 bytes, SHA-256 `e3c03a3ebad6781d7479a8c80cc76dcaec39cc7f2f3381490141a52d6b19e7fe`, with 78 verified references. These remain provider-contract evidence only and make no realtime, live-host, signing, or release claim.
- The existing diagnostic v0.0.4 build under the held source-install SDK has zero forbidden provider markers in its Vellum provider (`8ec77457224ea5eaab4c15b063ab595116709523f3c260a67603831483b2576c`), but its CMake cache records `PULP_SDK_DEVELOPMENT=TRUE`, `PULP_SDK_DISTRIBUTION_ELIGIBLE=FALSE`, and provenance `source-install`. It contains Standalone, AU, VST3, and CLAP only, no AAX, and its retained matrix receipts cover only one 32-frame instance cell. GPU eligibility smoke passed 8 cases. This build remains excluded from release evidence and publication.

## Execution loop recovery — 2026-12-26T02:48Z

- Independent package audit corrected the historical evidence boundary. The 97,271,515-byte old package SHA-256 `eeb9feb7402ff0c58599d315669caa4e4e481f38fe28f2f818e8b7e5de78331c` passes installer signature, stapler, and Gatekeeper install assessment, but fails PACE `wraptool verify` with `EdenDsigDataMissing`. Its five dirty-source bundles use Pulp SDK 1.305.2, each provider contains all six forbidden markers, and BOMs contain 181 AppleDouble entries. The separate source-install 1.312.0 diagnostic build has four formats, no AAX, and fails strict codesign. Audit inventory `/Users/danielraffel/Library/Logs/tone3000-release/package-audit/inventory.json` is 18,047 bytes, SHA-256 `59a6391a323c14551b23820b3321639d75c5e134af3e4adcd5080423b7190c04`. None of these artifacts is release evidence.

## Execution loop recovery — 2026-12-26T02:54Z

- TONE PR21 received a standing-review HOLD at old head `5207e10d56a680d94c80a2c216786fc0da61e60f` because the checklist asserted validator enforcement without source/test evidence. The repair merged `origin/main`, reworded the checklist to require exact validator source and focused-test receipts, and bounded the validator as read-only with nonzero exit a blocker. New exact head `abd7c3956925650b84471475473cc08da024ab98` was pushed and the repair comment posted. CI and exact-head review are rerunning. No self-approval or merge was performed.
- PR19 exact-head Astra review is clean at `61722ef8ae859efc837d26217902e8ee8f4a4ce1`. Linux, Windows, analysis, and CodeQL checks are green or neutral, macOS acceptance remains queued, and `review-verdict` is pending. The manifest remains preparation-only and gives no host or realtime result.
- Astra found two actionable PR14279 provenance gaps at `d835059f02655420ef3b1ee42c18b2162d8ea649`: the real `sdk_provenance.py` stamp path never emits a root Pulp SDK `archive_sha256`, so the new build-info field is null for official SDKs, and the CMake Vellum glob does not fail closed on stale extra version directories or validate record type/schema/source/verified fields. PR14279 remains draft and unmerged. A source-owned repair is being prepared before any SDK admission.

## Execution loop recovery — 2026-12-26T02:55Z

- PR19 exact-head Astra review is clean at `61722ef8ae859efc837d26217902e8ee8f4a4ce1`. With Linux, Windows, analysis, and CodeQL complete and macOS acceptance identified as queued advisory, the draft was marked ready for review. `review-verdict` is now the remaining admission check. No host pass is inferred.
- PR20 provider-inventory repair is complete locally at `2a9a9e73b41662fe7be5444760ab5c00076de619`, tree `bdf43c572fb094cb7f9c52e9575567832c874cc1`. It adds exact one-provider declaration checks, archive-to-bundle provider invariants that tolerate signing-only bytes, and missing/duplicate/renamed/layout/mismatch regressions. The focused suite passed 31/31 under Python 3.14.6 and 3.9.6, with clean diff-check. It remains unpushed pending Astra exact-head review.
- The compatible pre-sign staging integration of that validator repair is local at `e0a0cf356ec07c7f4764030b0adfbbd86a1edfc` in an isolated worktree. Its stager and tests pass 43/43 under Python 3.14.6 and 3.9.6. It remains local-only and does not authorize signing or publication.

## Execution loop recovery — 2026-12-26T02:57Z

- TONE PR21 received a second standing-review HOLD at `abd7c3956925650b84471475473cc08da024ab98` because the checklist still asserted validator behavior and left SDK extraction and cleanliness checks weakly bound. The repair at `86a3d06d16a6daae6dabf9d7dadc50b28a6da5c5` now makes validator source/test evidence an explicit prerequisite, extracts the approved SDK archive into a fresh prefix before deriving `PULP_SDK`, and requires `git status` commands to succeed before testing emptiness. `git diff --check` passed and the repair comment was posted. CI and exact-head review are rerunning.
- Pulp PR14279 macOS CI is now successful, but Astra HOLD remains for the unresolved production archive identity contract and fail-open Vellum record discovery. No corrected SDK is admitted.

## Execution loop recovery — 2026-12-26T02:58Z

- Packaging audit found AppleDouble metadata is environment-sensitive on this Mac. Native packaging from the GUI-backed process tree or Homebrew Python produced 58 unwanted BOM members per synthetic component even after xattr cleanup. The same six native variations executed through `ssh m5` with `/usr/bin/python3 -B` and system packaging tools produced zero AppleDouble entries across all five BOMs and passed the unsigned inventory checks. Receipt `/Users/danielraffel/Library/Logs/tone3000-release/package-audit/native-controls-ssh-system-m5.log` is 730 bytes, SHA-256 `fe82f6ab8986ef171cd6975fc47beab264cbb04d58896fa2e4991a0e1abdcb2b`. This is a packaging-environment prerequisite, not a signed release artifact.

## Execution loop recovery — 2026-12-26T03:00Z

- Astra found further PR21 provenance gaps. The checklist repair at `50e63d2ac5b1df292883ef9e5345a9c0b898aa3d` now requires SDK version, official-release profile/build profile, arm64 platform, disabled development features, and a single regular Vellum version directory/record with schema, pinned-release source, verified flag, tag, version, archive digest, and manifest digest checks before configure. The extracted shell blocks pass `bash -n` and `git diff --check`; CI and exact-head review are rerunning.
- PR14279 strict Vellum repair is still local-only. Astra requires one more round for symlinked version-directory rejection and explicit JSON type checks, in addition to the unresolved external root archive identity contract. No Pulp SDK is admitted.
