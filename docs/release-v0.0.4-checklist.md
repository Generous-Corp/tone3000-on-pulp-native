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

Use a fresh worktree at the approved main commit. Export `T3K_CATALOG_CLIENT_ID`
and point `PULP_SDK` to the extracted prefix of the verified SDK.

```sh
set -euo pipefail
: "${T3K_CATALOG_CLIENT_ID:?Set the registered catalog client ID}"
: "${PULP_SOURCE:?Set the clean Pulp source checkout}"
: "${SOURCE_SHA:?Set the exact TONE3000 release source SHA}"
: "${PULP_SOURCE_SHA:?Set the exact Pulp source SHA}"
: "${PULP_SDK_VERSION:?Set the approved Pulp SDK version}"
: "${VELLUM_VERSION:?Set the approved Vellum version}"
test -d "$PULP_SOURCE" && test -x "$PULP_SOURCE/tools/ci/governed-build.sh"
test "$(git rev-parse HEAD)" = "$SOURCE_SHA"
SOURCE_STATUS="$(git status --porcelain)" || { echo "TONE source status failed" >&2; exit 1; }
test -z "$SOURCE_STATUS"
test "$(git -C "$PULP_SOURCE" rev-parse HEAD)" = "$PULP_SOURCE_SHA"
PULP_STATUS="$(git -C "$PULP_SOURCE" status --porcelain)" || { echo "Pulp source status failed" >&2; exit 1; }
test -z "$PULP_STATUS"
: "${PULP_SDK_ARCHIVE:?Set the approved Pulp SDK archive}"
: "${VELLUM_SDK_ARCHIVE:?Set the approved Vellum SDK archive}"
: "${APPROVED_PULP_SDK_ARCHIVE_SHA256:?Set the approved Pulp SDK digest}"
: "${APPROVED_VELLUM_ARCHIVE_SHA256:?Set the approved Vellum digest}"
PULP_SDK_ARCHIVE_SHA256="$(shasum -a 256 "$PULP_SDK_ARCHIVE" | awk '{print $1}')"
VELLUM_ARCHIVE_SHA256="$(shasum -a 256 "$VELLUM_SDK_ARCHIVE" | awk '{print $1}')"
printf 'pulp_sdk_archive_sha256=%s\nvellum_archive_sha256=%s\n' \
  "$PULP_SDK_ARCHIVE_SHA256" "$VELLUM_ARCHIVE_SHA256"
test "$PULP_SDK_ARCHIVE_SHA256" = "$APPROVED_PULP_SDK_ARCHIVE_SHA256"
test "$VELLUM_ARCHIVE_SHA256" = "$APPROVED_VELLUM_ARCHIVE_SHA256"
SDK_EXTRACT_ROOT="${PULP_WORKTREES_ROOT:-$PWD}/tone3000-sdk-extract"
test ! -e "$SDK_EXTRACT_ROOT"
mkdir "$SDK_EXTRACT_ROOT"
tar -xzf "$PULP_SDK_ARCHIVE" -C "$SDK_EXTRACT_ROOT"
PULP_SDK="$SDK_EXTRACT_ROOT/pulp-sdk"
test -d "$PULP_SDK"
test ! -e build-v0.0.4
test -f "$PULP_SDK/lib/cmake/Pulp/PulpConfig.cmake"
test -f "$PULP_SDK/sdk-provenance.json"
test "$(jq -r .kind "$PULP_SDK/sdk-provenance.json")" = release
test "$(jq -r .distribution_eligible "$PULP_SDK/sdk-provenance.json")" = true
test "$(jq -r .sdk_version "$PULP_SDK/sdk-provenance.json")" = "$PULP_SDK_VERSION"
test "$(jq -r .source_git_sha "$PULP_SDK/sdk-provenance.json")" = "$PULP_SOURCE_SHA"
test "$(jq -r .source_git_dirty "$PULP_SDK/sdk-provenance.json")" = false
test "$(jq -r .profile "$PULP_SDK/sdk-provenance.json")" = official-release
test "$(jq -r .build_profile "$PULP_SDK/sdk-provenance.json")" = release
test "$(jq -r .platform "$PULP_SDK/sdk-provenance.json")" = darwin-arm64
test "$(jq -r .features.audio_probes "$PULP_SDK/sdk-provenance.json")" = false
test "$(jq -r .features.bridge_exec "$PULP_SDK/sdk-provenance.json")" = false
test "$(jq -r .features.tracing "$PULP_SDK/sdk-provenance.json")" = false
VELLUM_DIRS=( "$PULP_SDK"/share/pulp/vellum-sdk/* )
test "${#VELLUM_DIRS[@]}" -eq 1 && test -d "${VELLUM_DIRS[0]}" && test ! -L "${VELLUM_DIRS[0]}"
VELLUM_RECORDS=( "$PULP_SDK"/share/pulp/vellum-sdk/*/pulp-vellum-provenance.json )
test "${#VELLUM_RECORDS[@]}" -eq 1 && test -f "${VELLUM_RECORDS[0]}" && test ! -L "${VELLUM_RECORDS[0]}"
VELLUM_RECORD="${VELLUM_RECORDS[0]}"
test "$(jq -r .schema "$VELLUM_RECORD")" = pulp.vellum-sdk-provenance.v1
test "$(jq -r .source "$VELLUM_RECORD")" = pinned-release
test "$(jq -r .verified "$VELLUM_RECORD")" = true
test "$(jq -r .tag "$VELLUM_RECORD")" = "v$VELLUM_VERSION"
test "$(jq -r .version "$VELLUM_RECORD")" = "$VELLUM_VERSION"
test "$(jq -r .archive_sha256 "$VELLUM_RECORD")" = "$VELLUM_ARCHIVE_SHA256"
printf '%s\n' "$(jq -r .manifest_sha256 "$VELLUM_RECORD")" | grep -Eq '^[0-9a-f]{64}$'
cmake -S native -B build-v0.0.4 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_PREFIX_PATH="$PULP_SDK" \
  -DPulp_DIR:PATH="$PULP_SDK/lib/cmake/Pulp" -DT3K_BUILD_VERSION=0.0.4 \
  -DPULP_ENABLE_AAX=ON -DPULP_AAX_SDK_DIR="$AAX_SDK_DIR" \
  -DT3K_AAX_PREVIEW=ON -DT3K_REQUIRE_CATALOG_SIGN_IN=ON
grep -Fx "Pulp_DIR:PATH=$PULP_SDK/lib/cmake/Pulp" build-v0.0.4/CMakeCache.txt
"$PULP_SOURCE/tools/ci/governed-build.sh" cmake --build build-v0.0.4 \
  --target Tone3000Native_Standalone Tone3000Native_AU Tone3000Native_VST3 \
  Tone3000Native_CLAP Tone3000Native_AAX tone3000-check-rig-state \
  tone3000-test-gpu-eligibility tone3000-render-model
```

- [ ] Record the exact build log, compiler/toolchain versions, and every output bundle
  path, size, and SHA-256. Confirm all five formats are present.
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
  `tools/release/validate-v004.sh` and its focused tests. Record the merged
  validator source commit before using the command below. This checklist change
  does not carry that validator implementation.
- [ ] Hash the exact Pulp SDK and Vellum archives from their files and compare the
  results with the approved values. Preserve those computed hashes with the staging
  record before signing. The expanded package build-info records must carry the same
  Pulp SDK archive SHA-256, Vellum version, and Vellum archive SHA-256.

Retain the governed build output containing the computed archive hashes. The same
values are reused below for final validation. Record the exact validator source
commit and its focused test transcript with the release receipts before treating
the validation step as satisfied.

After signing, notarization, and stapling, run the read-only validator against the
exact expanded package inputs. Before relying on its result, attach the exact
validator source and focused tests that prove each required check for the
package signature, ticket, Gatekeeper assessment, PACE verification, and strict
codesign state. This checklist does not make those implementation claims on its
own.

```sh
test -x tools/release/validate-v004.sh
python3 -B -m unittest discover -s tools/release -p 'test_*v004.py'
tools/release/validate-v004.sh "$PKG" --source "$SOURCE_SHA" \
  --sdk "$PULP_SDK_VERSION" --sdk-archive-sha256 "$PULP_SDK_ARCHIVE_SHA256" \
  --sdk-archive "$PULP_SDK_ARCHIVE" \
  --vellum-version "$VELLUM_VERSION" \
  --vellum-archive-sha256 "$VELLUM_ARCHIVE_SHA256" \
  --vellum-archive "$VELLUM_SDK_ARCHIVE" \
  --pulp "$PULP_SOURCE_SHA" --team "$APPLE_TEAM_ID"
```

Retain the validator output with the package hash. A nonzero validator result is
a release blocker. Keep this read-only step separate from installation and
publication, which must not be performed by the validator command.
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

## Live host receipts

For each host, record exact host version, plugin format/path, installed bundle hash,
plugin process identity, sample rate, buffer size, fixture hash, load result, audio
render/result, and the receipt timestamp. Match the loaded module to the installed
payload. Check one and four instances, editor reopen, sign-in after host restart,
explicit logout, CPU fallback, model changes, impulse latency, full tail and state
restore. Record host-rate results separately from the 48 kHz A1 matrix.

- [ ] Logic Pro: load the AU, exercise the eligibility UX, and render at 44.1, 48,
  and 96 kHz.
- [ ] REAPER: load the VST3 or CLAP and render the same three rates.
- [ ] Pro Tools: load the PACE-signed AAX and render the same three rates.

## Publication gate

- [ ] Astra adversarial review covers the exact release commit and final package hash.
  Repair every actionable finding and rerun affected checks.
- [ ] Confirm CI, exact-head review, SDK scan, matrix, host receipts, signatures,
  notarization, stapling, and Gatekeeper are all recorded in the status ledger.
- [ ] Only then have the standing steward publish v0.0.4. Record the public release URL,
  source commit, package SHA-256, SDK/Pulp/Vellum versions, and all receipt references.
