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

## A2 provider milestone

Pulp PR 14187 now contains the provider-owned A2 lifecycle at remote head `3de6ea56ca445e01b2314e38cd2d12f64a28d26d`. The focused GPU-audio private test built and passed 6 A2 cases with 81 assertions. The provider owns A2 weights, parameters, persistent history, per-slot bind groups, submit kind, reset/release lifecycle, sequence checks, and CPU fallback path. Allocation failures are fail-closed. Dawn TU compilation and real GPU execution remain unverified on this host because Skia/authenticated Dawn are unavailable.

## Parallel release work

- Host verification preparation is in draft PR 19 at `565fc92d2138f1ed278f4917efd788e8ed18ba69`. It inventories Logic Pro 13.0.1, REAPER 7.86, and Pro Tools 26.4.1 and writes `live_host_verification=false`, `realtime_a2=false`. It does not claim live plugin verification.
- Pulp PR 14200 and Vellum PR 1633 have merged, closing the Linux SDK marker issue and landing the Vellum development-hook fix. Pulp issue 14167 remains open.
- Pulp SDK v1.310.0 is published and downloaded with SHA-256 `2b2a6a2736352b437e6ba497c8cb02293e112028486798ec37b5af17d890d627`, but its bundled Vellum provider still contains forbidden marker strings. It is not release-cleared until issue 14167 is resolved and a fresh scan is clean.

## Release validation parallel work

- Draft PR 20 adds `tools/release/validate-v004.sh` at `571159f2d566103088e0d166fbc8566bedfd9487`. It fails closed on five-format inventory, AppleDouble, build-info provenance, forbidden SDK markers, codesign, stapler, and Gatekeeper checks. It was exercised against the rejected candidate and correctly failed.
- Pulp v1.311.0 is published and its darwin-arm64 SDK archive SHA-256 is `d8b9218af2ea7eaf3527c0627b6f3d3a2388f91383941a4dfcdd43dca3b68db4`; its provider dylib still contains forbidden macOS markers, so it remains release-blocked by issue 14167.

## Receipt and validator repairs

- PR 19 receipt tooling was repaired at `7c03379`. It now hashes bundle trees, maps Logic→AU, REAPER→VST3, Pro Tools→AAX, validates stereo 48 kHz WAV fixtures, records block sizes, supports host path overrides, and includes source/SDK/Vellum provenance fields. It remains prepared-only.
- PR 20 validator is at `322b454605c64f401085ca4c28f1c73c1b812689`. It now extracts component payloads correctly, checks Standalone/AUv2/VST3/CLAP/AAX, and fails closed on forbidden markers and stapler failures. The rejected candidate still fails as expected.
