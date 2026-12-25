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

```sh
set -euo pipefail
cmake -S native -B build-v0.0.4 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_PREFIX_PATH="$PULP_SDK" \
  -DPULP_ENABLE_AAX=ON -DPULP_AAX_SDK_DIR="$AAX_SDK_DIR" \
  -DT3K_REQUIRE_CATALOG_SIGN_IN=ON -DT3K_CATALOG_CLIENT_ID="$T3K_CATALOG_CLIENT_ID"
"$PULP_SOURCE/tools/ci/governed-build.sh" cmake --build build-v0.0.4 \
  --target Tone3000Native_Standalone Tone3000Native_AU Tone3000Native_VST3 \
  Tone3000Native_CLAP Tone3000Native_AAX tone3000-check-rig-state
```

- [ ] Record the exact build log, compiler/toolchain versions, and every output bundle
  path, size, and SHA-256. Confirm all five formats are present.
- [ ] Run the focused rig/state and governed matrix tests. Record all six matrix cells
  for 1/4 instances at 44.1, 48, and 96 kHz, including lane outputs, residuals,
  deadline misses, fallbacks, and fixture hashes. A blocking-readback probe cannot
  establish A2 realtime support.

## Payload, signing, and notarization

- [ ] Build a clean staging tree and validate the five-format payload. Reject
  AppleDouble files, forbidden markers, missing `pulp-build-info`, stale artifacts,
  or a dirty-source provenance record.
- [ ] Apply the authorized PACE wrapping to the AAX bundle, preserving its signature.
  Record the PACE tool/version and resulting AAX hash.
- [ ] Sign nested code, each plugin bundle, the standalone app, and the installer with
  the approved Developer ID identities. Verify each with
  `codesign --verify --deep --strict --verbose=2` and record designated requirements.
- [ ] Submit the installer with `xcrun notarytool submit --wait`. Record the submission
  ID and Apple result. Continue only after the result is `Accepted`.
- [ ] Staple and validate the ticket, then run `spctl -a -vv --type install` and
  Gatekeeper assessment on the installed app. Generate the final package SHA-256 only
  after stapling.

## Live host receipts

For each host, record exact host version, plugin format/path, installed bundle hash,
plugin process identity, sample rate, buffer size, fixture hash, load result, audio
render/result, and the receipt timestamp.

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
