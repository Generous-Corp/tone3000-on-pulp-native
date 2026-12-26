# TONE3000 v0.0.4 release checklist

This is an execution checklist. A checked item requires the recorded command output and
artifact identity. Do not publish, or describe a host as verified, while any required
item is pending. The SDK must be the independently scanned, corrected Pulp/Vellum
release and its archive SHA must be recorded before configuration.

## Inputs and provenance

- [ ] Record `git rev-parse HEAD`, `git status --porcelain`, Pulp source SHA, SDK
  release/version and archive SHA, Vellum version, AAX SDK identity, model and fixture
  paths and SHA-256 values.
- [ ] Confirm the source worktree is clean. Stop if `source_git_dirty=true`.
- [ ] Independently scan the SDK and provider binaries for forbidden held-SDK/Vellum
  markers. Record the scan output and reject a matching archive.

## Clean governed build

Use a fresh worktree at the approved main commit and an exported catalog client
ID. Use absolute paths and a clean Bash process. Stop if any step fails. Run
`python3 -B tools/release/test_extract_v004_sdk.py` before the build.
Use the published arm64 digests from the approved release, independently of
the downloaded files. The extraction helper expects a directory and regular
file archive. Investigate any layout change before using it.

```bash
set -euo pipefail
: "${T3K_CATALOG_CLIENT_ID:?Set the registered catalog client ID}"
: "${PULP_SOURCE:?Set the clean Pulp checkout}" "${AAX_SDK_DIR:?Set the Avid SDK root}"
: "${SOURCE_SHA:?Set the approved main commit}" "${PULP_SOURCE_SHA:?Set the Pulp tag commit}"
: "${PULP_SDK_VERSION:?Set the approved SDK version}" "${VELLUM_VERSION:?Set the Vellum version}"
: "${PULP_SDK_ARCHIVE:?Set the Pulp SDK archive}" "${VELLUM_SDK_ARCHIVE:?Set the Vellum SDK archive}"
: "${APPROVED_PULP_SDK_ARCHIVE_SHA256:?Set the Pulp digest}"
: "${APPROVED_VELLUM_ARCHIVE_SHA256:?Set the Vellum digest}"
export T3K_CATALOG_CLIENT_ID
test -x "$PULP_SOURCE/tools/ci/governed-build.sh"
test -d "$AAX_SDK_DIR"
tone_head=$(git rev-parse --verify HEAD)
pulp_head=$(git -C "$PULP_SOURCE" rev-parse --verify HEAD)
tag_head=$(git -C "$PULP_SOURCE" rev-parse --verify "refs/tags/v$PULP_SDK_VERSION^{commit}")
test "$tone_head" = "$SOURCE_SHA"
test "$pulp_head" = "$PULP_SOURCE_SHA"
test "$tag_head" = "$pulp_head"
tone_status=$(git status --porcelain --untracked-files=all)
pulp_status=$(git -C "$PULP_SOURCE" status --porcelain --untracked-files=all)
test -z "$tone_status"
test -z "$pulp_status"
test ! -e build-v0.0.4
test ! -L build-v0.0.4
SDK_EXTRACT_ROOT=$(mktemp -d "$(dirname "$PWD")/tone-sdk.XXXXXXXX")
PULP_SDK="$SDK_EXTRACT_ROOT/pulp-sdk"
python3 -B tools/release/extract_v004_sdk.py "$SDK_EXTRACT_ROOT" "$PULP_SDK_ARCHIVE" "$APPROVED_PULP_SDK_ARCHIVE_SHA256" \
    "$VELLUM_SDK_ARCHIVE" "$APPROVED_VELLUM_ARCHIVE_SHA256" "$PULP_SOURCE" \
    "$pulp_head" "$PULP_SDK_VERSION" "$VELLUM_VERSION"
python3 -B "$PULP_SOURCE/tools/scripts/sdk_provenance.py" verify \
  --prefix "$PULP_SDK" --platform darwin-arm64 --source-sha "$PULP_SOURCE_SHA"
cmake -S native -B build-v0.0.4 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_PREFIX_PATH="$PULP_SDK" \
  -DPulp_DIR:PATH="$PULP_SDK/lib/cmake/Pulp" -DT3K_BUILD_VERSION=0.0.4 \
  -DPULP_ENABLE_AAX:BOOL=ON -DPULP_AAX_SDK_DIR="$AAX_SDK_DIR" \
  -DT3K_AAX_PREVIEW:BOOL=ON -DT3K_REQUIRE_CATALOG_SIGN_IN=ON
grep -Fx "Pulp_DIR:PATH=$PULP_SDK/lib/cmake/Pulp" build-v0.0.4/CMakeCache.txt
"$PULP_SOURCE/tools/ci/governed-build.sh" cmake --build build-v0.0.4 \
  --target Tone3000Native_Standalone Tone3000Native_AU Tone3000Native_VST3 \
  Tone3000Native_CLAP Tone3000Native_AAX tone3000-check-rig-state \
  tone3000-test-gpu-eligibility tone3000-render-model
```

- [ ] Save the log, the compiler and toolchain versions, and every output bundle
  path, size, and SHA-256. Hash the five unsigned executables in the governed
  build log before staging. Retain the checksum file and its own SHA-256.
- [ ] Run the eligibility and rig/state tests. Run the 48 kHz A1 matrix with
  `native/tools/compare-hosted-gpu.py` for one and four independent instances at
  32, 64, and 128 frames. Record fixture hashes, A/A controls, per-lane peak
  residuals at or below −95 dBFS, zero deadline misses and zero unexpected
  fallbacks. A blocking-readback probe cannot establish A2 realtime support.

## Payload, signing, and notarization

- [ ] Build a clean staging tree and validate the five-format payload. Reject
  AppleDouble files, forbidden markers, missing `pulp-build-info`, stale artifacts,
  or a dirty-source provenance record.
- [ ] Admit the separate release-validation change that provides
  `tools/release/validate-v004.sh`, `tools/release/stage_v004.py`, and their
  focused tests. Record the merged source commit before using either tool. The
  staging tool must hash the approved SDK/Vellum archives and write missing
  archive identities only to the staged bundle build-info records. A root SDK
  marker without a trusted archive identity is not release evidence. This
  checklist change does not carry those implementations.
- [ ] Hash the exact Pulp SDK and Vellum archives from their files and compare the
  results with the approved values. Preserve those computed hashes with the staging
  record before signing. The expanded package build-info records must carry the same
  Pulp SDK archive SHA-256, Vellum version, and Vellum archive SHA-256.

- [ ] Sign nested code first. Use the authorized PACE signing workflow without
  Fusion protection for AAX. Preserve the result without stripping or re-signing.
  Record the PACE tool version and resulting AAX hash. Run AAX Validator.
- [ ] Sign AUv2, VST3, CLAP and the standalone app with Developer ID Application.
  Sign the installer with Developer ID Installer. Verify all five bundles using
  `codesign --verify --deep --strict --verbose=2` and the AAX using
  `wraptool verify --in "$AAX_BUNDLE"` both before packaging and on the expanded
  payload. Check each component with `lsbom -s` for AppleDouble entries that
  expansion can hide. Verify the installer with `pkgutil --check-signature`.
- [ ] Submit the installer with `xcrun notarytool submit --wait`. Record the submission
  ID and Apple result. Continue only after the result is `Accepted`.
- [ ] Staple and validate the ticket, then run `spctl -a -vv --type install` and
  Gatekeeper assessment on the installed app. Generate the final package SHA-256 only
  after stapling.

Retain the governed build output containing the verified archive hashes. The same
values are reused below for final validation. Record the exact validator source
commit and its focused test transcript with the release receipts before treating
the validation step as satisfied.

After signing, notarization, and stapling, inspect the validator source
and confirm it is read-only before running it on the final stapled package. Before relying on its result, attach the exact
validator source and focused tests that prove each required check for the
package signature, ticket, Gatekeeper assessment, PACE verification, and strict
codesign state. This checklist does not make those implementation claims on its
own.

```bash
set -euo pipefail
test -x tools/release/validate-v004.sh
for suite in test_validate_v004 test_stage_v004; do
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
tools/release/validate-v004.sh "$PKG" --source "$SOURCE_SHA" \
  --sdk "$PULP_SDK_VERSION" --sdk-archive-sha256 "$APPROVED_PULP_SDK_ARCHIVE_SHA256" \
  --sdk-archive "$PULP_SDK_ARCHIVE" \
  --vellum-version "$VELLUM_VERSION" \
  --vellum-archive-sha256 "$APPROVED_VELLUM_ARCHIVE_SHA256" \
  --vellum-archive "$VELLUM_SDK_ARCHIVE" \
  --pulp "$PULP_SOURCE_SHA" --team "$APPLE_TEAM_ID"
```

Retain the validator output with the package hash. A nonzero validator result is
a release blocker. Keep this read-only step separate from installation and
publication, which must not be performed by the validator command.

## Live host receipts

For each host, record exact host version, plugin format/path, installed bundle hash,
plugin process identity, sample rate, buffer size, fixture hash, load result, audio
render/result, and the receipt timestamp. Match the loaded module to the installed
payload. Check one and four instances, editor reopen, sign-in after host restart,
explicit logout, CPU fallback, model changes, impulse latency, full tail and state
restore. Record host-rate results separately from the 48 kHz A1 matrix.

Require separate receipts for all five formats. In each one, start signed out,
complete sign-in, load a catalog tone, quit and reopen, verify the session,
then explicitly sign out. Capture the eligibility control and the reason for
any fallback. Keep secrets and account data out of the receipts. Run the
audio checks at 44.1, 48 and 96 kHz.

- [ ] Test the standalone app.
- [ ] Test AUv2 in Logic Pro.
- [ ] Test VST3 in REAPER.
- [ ] Test CLAP in REAPER in a separate session.
- [ ] Test the PACE-signed AAX in Pro Tools.

## Publication gate

- [ ] Astra adversarial review covers the exact release commit and final package hash.
  Repair every actionable finding and rerun affected checks.
- [ ] Confirm CI, exact-head review, SDK scan, matrix, host receipts, signatures,
  notarization, stapling, and Gatekeeper are all recorded in the status ledger.
- [ ] Only then have the standing steward publish v0.0.4. Record the public release URL,
  source commit, package SHA-256, SDK/Pulp/Vellum versions, and all receipt references.
