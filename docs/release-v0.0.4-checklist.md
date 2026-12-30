# TONE3000 v0.0.4 release checklist

This is an execution checklist. A checked item requires the recorded command output and
artifact identity. Do not publish, or describe a host as verified, while any required
item is pending. The SDK must be the independently scanned, corrected Pulp/Vellum
release and its archive SHA must be recorded before configuration.

## Before configuring the release build

- [ ] Use independently approved pins and absolute paths. The two full, clean
  source checkouts must include the approved product commit and the official
  Pulp tag. Keep both archives, the unmodified SDK prefix and a new log path
  outside the checkouts. Run this read-only preflight from the product checkout
  in Bash and retain its output. Stop on failure. A successful preflight checks
  the inputs. The governed build still needs a separate dependency trace.

```bash
set -euo pipefail
set -C
/usr/bin/python3 -B tools/release/verify_sdk_v004.py \
  --source "$SOURCE_SHA" --pulp "$PULP_SOURCE_SHA" --pulp-source "$PULP_SOURCE" \
  --sdk "$PULP_SDK_VERSION" --sdk-prefix "$PULP_SDK" \
  --sdk-archive "$PULP_SDK_ARCHIVE" --sdk-archive-sha256 "$APPROVED_PULP_SDK_ARCHIVE_SHA256" \
  --vellum-version "$VELLUM_VERSION" --vellum-archive "$VELLUM_SDK_ARCHIVE" \
  --vellum-archive-sha256 "$APPROVED_VELLUM_ARCHIVE_SHA256" > "$SDK_PREFLIGHT_LOG" 2>&1
test -s "$SDK_PREFLIGHT_LOG"
```

## Required build evidence

Continue with an independently reviewed build receipt. This checklist provides
no SDK extraction or configuration procedure. **Stop here if the build receipt
is missing, incomplete or tied to a different candidate.**

- [ ] Verify that the recorded source is a clean, approved main commit and
  that all five outputs come from one governed Release build.
- [ ] Verify the corrected official SDK release, Pulp tag and commit, Vellum
  version, both approved archive digests, AAX SDK identity and the clean
  forbidden-marker scans of the SDK, provider and products.
  Check the [held SDK list](../tools/release/README.md) before building.
  The [1.315.0 scan](release-evidence/pulp-1.315.0-arm64.md) also found
  development reload markers in the official arm64 SDK. Do not build or
  publish from it.
  The [1.314.1 scan](release-evidence/pulp-1.314.1-arm64.md) found the same
  development reload markers as 1.314.0. The
  [official 1.314.0 macOS arm64 SDK](https://github.com/Generous-Corp/pulp/releases/download/v1.314.0/pulp-sdk-darwin-arm64.tar.gz)
  is byte-identical to the tarball inside
  [CI artifact 17909894270](https://github.com/Generous-Corp/pulp/actions/runs/51940361530/artifacts/17909894270)
  and has SHA-256 `e299ed1b8829f69ea34f3f18d14bd980b9c23766cda57e0ee2626822092c5ad9`.
  Compare the [official download receipt](release-evidence/pulp-1.314.0-arm64.md#official-sdk)
  and [CI download receipt](release-evidence/pulp-1.314.0-arm64.md#ci-artifact).
  Its format-core archive carries three development reload markers. Require a
  corrected official release and verify the exact downloaded archive independently.
  Local rebuilds and CI artifacts provide diagnostic evidence only.
- [ ] Require separate proof of which SDK configuration, imported libraries,
  headers and provider the build actually used. A matching SDK archive hash
  alone cannot establish this. Reject any unverified dependency or path.
- [ ] Save the log, the compiler and toolchain versions, and every output bundle
  path, size, and SHA-256. Hash the five unsigned executables in the governed
  build log before staging. Retain the checksum file and its own SHA-256.
- [ ] Run the eligibility and rig/state tests. Confirm CPU is the default and GPU
  support is compiled in. This version runs A2 Lite and Full on the CPU and
  A1 on the GPU. Select GPU explicitly and confirm that A2 stays on the CPU
  and says why. Exercise A1, A2 Lite and A2 Full separately at each rate and
  buffer size below.
  Run the headless A1 matrix at 44.1, 48 and 96 kHz
  with `native/tools/check-gpu-rates.py --instance-matrix`. Run the hosted
  A1 comparison at 48 kHz with `native/tools/compare-hosted-gpu.py`.
  Exercise one and four independent instances at 32, 64 and 128 frames. Record fixture hashes, A/A controls, per-lane peak
  residuals at or below −95 dBFS, zero deadline misses and zero unexpected
  fallbacks. A blocking-readback probe cannot establish A2 realtime support.
  **Result:** Not met. A1 on the GPU sometimes falls back to the CPU. Shipped
  as an option that is off by default, accepted by the owner on 2026-12-30.

## Payload, signing, and notarization

- [ ] Build a clean staging tree and validate the five-format payload. Reject
  AppleDouble files, forbidden markers, missing `pulp-build-info`, stale artifacts,
  or a dirty-source provenance record.
- [ ] Record the merged sources of the [installer validator](../tools/release/validate_v004.py),
  its [wrapper](../tools/release/validate-v004.sh), and their focused tests.
  Require the separate `tools/release/stage_v004.py` change and its tests
  to be merged before staging. The staging tool must hash the approved SDK
  and Vellum archives and write missing archive identities only to staged
  bundle build-info records. A root SDK marker alone cannot establish provenance.
- [ ] Hash the exact Pulp SDK and Vellum archives from their files and compare the
  results with the approved values. Preserve those computed hashes with the staging
  record before signing. The expanded package build-info records must carry the same
  Pulp SDK archive SHA-256, Vellum version, and Vellum archive SHA-256.

- [ ] Sign nested code first. Sign the standalone app, AUv2, VST3, CLAP and AAX
  with Developer ID Application. Record the AAX hash and run AAX Validator.
- [ ] Validate an Apple-only AAX without Fusion for internal package checks.
  Use `--inspect-only` for that rehearsal. It issues no release receipt.
  Before installation, require a version 2 receipt with the verified AAX bundle
  SHA-256. A passing installer does not establish retail Pro Tools acceptance.
  [Retail AAX signing](aax-copy-protection.md) requires an authorized PACE
  signing environment. Fusion copy protection is optional.
- [ ] For the default no-Fusion TONE3000 product, record the authorized PACE
  sign-only receipt with `pace_verified: true` and `copy_protected: false`.
  Run and retain the vendor's read-only PACE verification result on both the
  staged bundle and the expanded installer payload. Do not invoke Fusion setup
  or create a copy-protection envelope.
- [ ] For a PACE-wrapped AAX (explicit Fusion opt-in only), record the PACE tool
  version and final hash. Preserve the signature without stripping or re-signing.
  Require the read-only `wraptool verify --in "$AAX_BUNDLE"` check before
  packaging and on the expanded payload. Reject incomplete or undeclared PACE
  envelopes.
- [ ] Verify all five bundles with `codesign --verify --deep --strict --verbose=2`
  before packaging and on the expanded payload. Keep the full `pkgbuild` BOM.
  Check each component with `lsbom -s` for hidden AppleDouble entries and
  `lsbom -p fmugl` for modes, ownership and link targets. Sign the installer
  with Developer ID Installer and verify it with `pkgutil --check-signature`.
- [ ] Submit the installer with `xcrun notarytool submit --wait`. Record the submission
  ID and Apple result. Continue only after the result is `Accepted`.
- [ ] Staple and validate the ticket, then run `spctl -a -vv --type install` and
  Gatekeeper assessment on the installed app. Generate the final package SHA-256 only
  after stapling. Pin that lowercase digest as `STAPLED_PACKAGE_SHA256` in the
  release record before running the validator. Never replace it with a hash
  calculated from the upload candidate or a downloaded asset.

Use the verified values and absolute paths from the approved build receipt
in a clean Bash environment for final validation. Run
`python3 -B tools/release/test_v004_checklist.py` to test the checklist gate. Record the exact validator source
commit and its focused test transcript with the release receipts before treating
the validation step as satisfied.

After signing, notarization, and stapling, inspect the validator source
and confirm it is read-only before running it on the final stapled package.
Keep the approved Pulp checkout and version pins available for the tagged
verifier integration test. Before relying on the result, attach the exact
validator source and focused tests that prove each required check for the
package signature, ticket, Gatekeeper assessment, strict codesign state and
PACE verification for wrapped AAX. This checklist does not make those implementation claims on its
own.

```bash
set -euo pipefail
test -x tools/release/validate-v004.sh
export PULP_SOURCE PULP_SOURCE_SHA PULP_SDK_VERSION
for suite in test_validate_v004 test_verify_sdk_v004 test_stage_v004 test_stage_a2_calibration test_stage_a2_timing test_a2_measured_timing test_verify_v004_publication; do
  test -f "tools/release/$suite.py"
  /usr/bin/python3 -B - "$suite" <<'PY'
import sys, unittest
sys.path.insert(0, "tools/release")
try:
    tests = unittest.defaultTestLoader.loadTestsFromName(sys.argv[1])
    count = tests.countTestCases()
    result = unittest.TextTestRunner(verbosity=2).run(tests)
except SystemExit as error:
    raise SystemExit("required suite exited prematurely") from error
if (not count or result.testsRun != count or not result.wasSuccessful()
        or result.skipped or result.expectedFailures):
    sys.exit("required tests must run and pass")
PY
done
tools/release/validate-v004.sh "$PKG" --package-sha256 "$STAPLED_PACKAGE_SHA256" --source "$SOURCE_SHA" \
  --sdk "$PULP_SDK_VERSION" --sdk-archive-sha256 "$APPROVED_PULP_SDK_ARCHIVE_SHA256" \
  --sdk-archive "$PULP_SDK_ARCHIVE" \
  --vellum-version "$VELLUM_VERSION" \
  --vellum-archive-sha256 "$APPROVED_VELLUM_ARCHIVE_SHA256" \
  --vellum-archive "$VELLUM_SDK_ARCHIVE" \
  --pulp "$PULP_SOURCE_SHA" --team "$APPLE_TEAM_ID"
```

Build, stage and validate this version without A2 calibration records and
without a timing manifest. The validator refuses the A2 calibration options
and any bundle that contains such records or a timing table. It writes
`a2_execution` as `cpu` to the receipt, which the live and publication checks read.

Run the A2 CPU sound check on the VST3, CLAP and AU from the final signed
package. Its report must cover A2 Lite and Full at 44.1, 48 and 96 kHz, 32, 64
and 128 frames, and one and four instances. Approve the check before it runs
and pin its SHA-256 as `APPROVED_A2_CPU_CHECK_SHA256`. Pin the report as
`APPROVED_A2_CPU_REPORT_SHA256`. A report from other bundles does not qualify.

Retain the JSON receipt and verify `package_sha256`, `package_size` and `source`
against the release record. Signature, ticket, Gatekeeper and payload checks
use one private, read-only snapshot on a trusted release machine. A changed input, a missing receipt or
a nonzero validator result blocks release. Keep this read-only step separate from installation and
publication, which must not be performed by the validator command.

## Live host receipts

For each host, record exact host version, plugin format/path, installed bundle hash,
plugin process identity, loaded module identity and SHA-256, sample rate, buffer
size, fixture hash, load result, audio render/result, fallback eligibility and
reason, model changes, and the receipt timestamp.
Match the loaded module to the installed payload. A prepared-only manifest is
not a host receipt, and the release reviewer must reject any receipt missing a
required field. Check one and four instances,
grouped instance membership and output sequencing, grouped deadline and fallback
behavior, editor reopen, CPU fallback,
model changes, full tail and state restore. The guide names the
[fields these tests leave out](live-host-verification.md#ten-tests-for-v004). Record host-rate
results separately from the 48 kHz A1 matrix. Keep editor rendering evidence
separate from audio acceleration evidence. Sign-in, the session after a host
restart and explicit logout are observed once per format, in its sign-in
record, not in the cell receipts.

Run the [ten live tests](live-host-verification.md#ten-tests-for-v004), two per
format. Each one shows A2 Lite and then A2 Full on the CPU. The first also
plays an A1 model on the GPU. Run the collection check without `--a2-tier`.
These tests are no timing evidence.

Require separate receipts for all five formats. In each one, start signed out,
complete sign-in, load a catalog tone, quit and reopen, verify the session,
then explicitly sign out. Record this once per format in its
[sign-in record](live-host-verification.md#observe-sign-in-once-per-format),
which both tests of that format name by hash. Capture the eligibility control and the reason for
any fallback. Keep secrets and account data out of the receipts.

- [ ] Test the standalone app.
  **Result:** Not tested live with this package.
- [ ] Test AUv2 in Logic Pro.
  **Result:** Tried by the owner on 2026-12-30 with the installed v0.0.4
  package. The plug-in opened, sign-in worked with one click and without a new
  code, and the plug-in made sound. Model names, settings and durations were
  not recorded. Saving and reopening a project was not tried. The two recorded
  tests for this format were not run.
- [ ] Test VST3 in REAPER.
  **Result:** Not tested live with this package.
- [ ] Test CLAP in REAPER in a separate session.
  **Result:** Not tested live with this package.
- [ ] Test the PACE-signed AAX in Pro Tools. Keep this gate open until the
  exact packaged AAX loads and passes the live checks. If signing changes the
  payload, repeat packaging, notarization, stapling and host verification
  against the new installer hash.
  **Result:** Not tested live with this package.
- [ ] In one test per format, [move the NAM block and undo it](live-host-verification.md#move-and-undo-once-per-format)
  while A2 Full plays.
  **Result:** Not tested in any format.

## Publication gate

- [ ] Assemble the live-host collection of the
  [ten live tests](live-host-verification.md#ten-tests-for-v004) and pin its SHA-256 as
  `LIVE_COLLECTION_SHA256`. The publication check below runs the collection
  check itself and refuses to pass without it. Run it on the Mac where the
  package and hosts are installed.
  **Result:** Not met. The ten recorded live tests were not run, so the
  publication check was not run either. The owner approved publishing without
  it.
- [ ] Astra adversarial review covers the exact release commit and final package hash.
  Repair every actionable finding and rerun affected checks.
- [ ] Confirm CI, exact-head review, SDK scan, matrix, host receipts, signatures,
  notarization, stapling, and Gatekeeper are all recorded in the status ledger.
- [ ] Repeat the validation command with `PKG` set to the actual upload input
  and `STAPLED_PACKAGE_SHA256` pinned to the approved receipt’s `package_sha256`.
  Upload only to a private draft targeting the full approved source commit.
  Record the numeric release ID and both asset IDs from the upload responses.
  Download each asset by its recorded ID. Validate the package against the same
  pinned digest, compare the three installer receipts, and verify the checksum.
  Pin the SHA-256 of the approved installer receipt file. Never refresh these
  pins from the release being checked.
- [ ] Use the authorized release workflow under exclusive control of the draft,
  its assets and the tag. Immediately before promotion run the read-only check
  below with `PHASE=draft`. Before reading GitHub, both phases require a
  passed A2 CPU sound report from the approved check, for the three bundles that
  the installer receipt names. Require success and save the output. If it fails, leave the release as
  a draft. The checker
  cannot lock GitHub. Stop if another writer could edit the release, tag or
  assets while the workflow is promoting them.
- [ ] Promote only the recorded numeric release ID. Change only its draft
  flag. Never recreate the release or replace an asset. Immediately run the
  same check with `PHASE=public`, retaining all original pins. Any mismatch
  invalidates the release proof. Download both public assets by ID and compare
  their bytes with the validated downloads before reporting publication.

```sh
python3 -B tools/release/verify_v004_publication.py --phase "$PHASE" \
  --receipt "$APPROVED_RECEIPT" --receipt-sha256 "$APPROVED_RECEIPT_SHA256" \
  --a2-cpu-report "$APPROVED_A2_CPU_REPORT" \
  --a2-cpu-report-sha256 "$APPROVED_A2_CPU_REPORT_SHA256" \
  --a2-cpu-check-sha256 "$APPROVED_A2_CPU_CHECK_SHA256" \
  --live-collection "$LIVE_COLLECTION" \
  --live-collection-sha256 "$LIVE_COLLECTION_SHA256" \
  --release-id "$RELEASE_ID" --package-id "$PACKAGE_ASSET_ID" \
  --checksum-id "$CHECKSUM_ASSET_ID"
```

Record the public release URL, source commit, package SHA-256, SDK, Pulp
and Vellum versions, and all receipt references.

**Result:** [v0.0.4](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/tag/v0.0.4)
was published at 2026-12-30T08:48:00Z.

| Item | Value |
| --- | --- |
| Release ID | 503651520 |
| Asset IDs | 970511150 and 970511149 |
| Source commit, tag `v0.0.4` | `ddde6fd3e75fee6523d4854cf436ae772aa7c78a` |
| Package SHA-256 | `b3621b8f67873eb8407c5ae2ed6b4aabba7a09a2590efd3f1b9805bf59a977ae` |

The tag, the release and both public files match the installer receipt. This
comparison does not replace the publication check above.
