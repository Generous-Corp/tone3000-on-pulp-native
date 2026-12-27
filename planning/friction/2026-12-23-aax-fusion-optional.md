# AAX Fusion setup and sign-only verification were conflated

**Status:** IN PROGRESS
**Filed:** 2026-12-23 by Codex on M5
**Owner:** agent
**Class:** SYSTEMIC
**Recurrence:** seen 2 times in the v0.0.4 release workflow

## What happened

The release workflow treated missing Fusion copy-protection configuration as a
reason to block an AAX release, then documented a sign-only AAX as if it needed
the wrapped Fusion path. TONE3000's product configuration does not use Fusion.
The retail requirement is a PACE-signed AAX plus the normal Apple package and
host gates. An Apple-only AAX remains an internal inspection candidate and is
not retail evidence.

A later diagnostic proved that an authorized PACE sign-only result can be
accepted by Pro Tools without a Fusion envelope. The diagnostic used a held SDK,
so it cannot qualify the v0.0.4 release. Its evidence fixes the policy wording,
not the SDK or release gates.

## Constraint discovery

### Toolchain

This repository uses Shipyard and GitHub Actions on macOS. `.shipyard/config.toml`
sets `base_branch = "main"`, `platforms = ["macos"]`, and
`fleet_review_required = true`. The workflows are
`.github/workflows/macos-native-acceptance.yml`,
`.github/workflows/native-portability.yml`,
`.github/workflows/review-verdict-trigger.yml`, and
`.github/workflows/review-verdict.yml`. The `ghapp` branch-protection read
returned HTTP 404 (`Branch not protected`) for `main`; repository merge settings
allow squash, merge-commit and rebase merges. The fleet review and steward
workflow remain the repository's admission controls.

### Existing rationale

`docs/aax-copy-protection.md`, `docs/release-v0.0.4-checklist.md`,
`tools/release/README.md`, and `tools/release/validate_v004.py` document the
separation between Apple signing, PACE signing and optional Fusion. The earlier
report was too broad and its resolution claimed a package was ready even though
it used a held SDK. This report preserves the existing retail gate and narrows
the default product path.

### Motivating incident

The held-SDK sign-only receipt at
`/Users/danielraffel/Library/Logs/tone3000-release/recovered-1227/lead-1705/diagnostic-five/pulp-sign-only/receipt.json`
has SHA-256
`409e4d5ac5b96291f7e67ba5965c7c58aec1609c36452676f1c96b49355ca0bb` and records
`sign_exit: 0`, `verify_exit: 0`, `pace_verified: true`,
`copy_protected: false`, and `verify_status: "signed, but not wrapped"`.
The same receipt records `publishable: false` and held SDK 1.318.0.

The paired Avid receipt
`/Users/danielraffel/Library/Logs/tone3000-release/recovered-1227/lead-1705/diagnostic-five/pulp-sign-only/avid-signed/result.json`
has SHA-256
`6469ded300e2ef13254b8b257ac467cc9088038fbe6e27afbf0e58b391c97ef5` and records
five passing Avid tests. The Pro Tools insert receipt
`/Users/danielraffel/Library/Logs/tone3000-release/recovered-1227/lead-1705/diagnostic-five/host-aax/insert.json`
has SHA-256
`9035ae1c1998f07e6b3c7c4d91b848035ad215ec4704f8c6a8cba3219e5f9fe3` and records
Pro Tools 26.4.1.179 loading the exact sign-only bundle. The bundle digest is
`9750a0e0e78125af5e2fcd31b3f28beaf57ee64d86500812b5faa12e07efbbc2`, the
executable digest is
`6b14c35895bbbcd9ba23818ce644f8d9eecdae6a63b30c60feb4b4e4e25081b3`, and the
provider digest is
`722cdc69757bd9a53c95ab2fd10fa884bb39b89d1680355a79d64d320aa8da1d`.
The receipt explicitly says `publishable: false` and held SDK 1.318.0.

### Guarantee preserved

Current design prevents an Apple-only AAX from being mistaken for retail
Pro Tools evidence and prevents a PACE signature from being lost while staging.
This proposal preserves that guarantee by requiring an authorized PACE
sign-only receipt and an exact installed-bundle digest for the default product.
It leaves the stricter wrapped-bundle checks available when Fusion is explicitly
chosen. It does not make held-SDK diagnostics publishable.

### Mechanism verification

| Failure | Mechanism that works | Why the alternatives do not |
| --- | --- | --- |
| Fusion is treated as a default release prerequisite | Product and checklist docs state `copy_protected: false` is the default and forbid creating a Fusion envelope | A generic “AAX signing” label does not distinguish PACE signing from Fusion wrapping |
| Apple-only AAX is promoted to retail evidence | The release validator's `--inspect-only` path emits no retail receipt, and publication requires a nonzero `pace_verified_aax_sha256` | Installer notarization and `codesign` prove Apple identity, not the PACE requirement used by Pro Tools |
| A PACE signature is stripped or changed after signing | Preserve the PACE-verified AAX digest through packaging and compare it with the installed Pro Tools bundle | A package checksum alone cannot identify a changed nested AAX |
| A Fusion envelope is created when the product does not use it | Explicit Fusion opt-in documentation, while the default path retains only the read-only PACE verifier result | A wrapping operation changes product configuration; verification of the existing signature does not |

## Evidence

- Repository toolchain and controls are recorded above.
- The sign-only receipt proves the distinction between PACE verification and
  Fusion wrapping, while its `publishable: false` field keeps it diagnostic.
- `docs/aax-copy-protection.md` now documents the no-Fusion sign-only path,
  Apple-only inspection boundary, explicit Fusion opt-in and exact host digest
  check.
- `docs/release-v0.0.4-checklist.md` now records the no-Fusion receipt fields
  and says not to create a Fusion envelope for the default product.

## Root cause

The workflow used “wrapped” as an ambiguous synonym for “PACE verified.” The
product policy, the diagnostic receipt and the release validator use separate
states, but the documentation did not expose those states in the default
recipe. A second root cause was allowing held-SDK diagnostic success to appear
in a resolution that sounded release-ready.

## Why it will recur

The same confusion can affect every AAX release that does not use Fusion. It is
especially likely when a signer or host verifier reports “signed, but not
wrapped,” or when a local Apple-only rehearsal succeeds before PACE credentials
are available.

## The fix now

The product guide and v0.0.4 checklist now separate the default PACE sign-only
path from the optional Fusion path. They identify Apple-only inspection as
non-retail and require exact PACE and installed-bundle evidence.

## The fix forever

1. Keep the product configuration explicit in the release checklist, including
   `pace_verified` and `copy_protected` fields.
2. Make the release receipt carry the PACE-verified AAX digest and reject
   publication when it is absent.
3. Keep Fusion wrapping as an opt-in stage with its own tool/configuration
   identity and verification receipt.
4. Keep held-SDK and diagnostic receipts marked `publishable: false` and out of
   the publication path.

## Routing

- [x] Fix now, by me
- [ ] Hand off — needs <what>: <why I am not doing it>

## Resolution

**Outcome:** Rewrote the product guide and release checklist to make PACE
sign-only without Fusion the default TONE3000 path, to reserve wrapping for an
explicit Fusion decision, and to distinguish Apple-only inspection and held-SDK
diagnostics from retail evidence.
**Landed in:** Isolated worktree branch `docs/t3k-aax-fusion-friction-1911`; PR
and steward admission remain pending.
**Did it work?:** Documentation diff is present. Astra's exact-head review
identified the need to retain read-only vendor verification for the default PACE
envelope, caught a truncated Avid receipt digest, and then required the
checklist to keep default sign-only and explicit Fusion-wrapped paths separate,
with read-only PACE verification required for both staged and expanded payloads.
The focused checklist test now asserts the exact read-only verification wording
and its association with both stages. All findings were fixed, and
`python3 -B tools/release/test_v004_checklist.py` passes all 4 tests on the
repair head.
**Still open:** A corrected, independently scanned SDK, a real release package,
PACE credentials, notarization, Gatekeeper, live Logic/REAPER/Pro Tools proof,
Astra review and publication remain release gates. This documentation change
does not claim any of them complete.

**Confidence:** HIGH
**Why:** Toolchain, policy documents, sign-only receipt fields, exact hashes and
Pro Tools insert evidence were inspected directly.
**What would raise it:** An eligible corrected-SDK sign-only build and exact
installed-byte receipts for the final package.
