# TONE3000 v0.0.4 live-host preflight and 15-minute checklist

This procedure prepares one manual live-host verification cell. It inventories
installed host identities, the exact shipped plug-in bundle, and the pinned WAV
fixture. It never launches a host, installs a bundle, signs in, captures audio,
or marks a receipt as verified.

## One-command preflight

Run from the product checkout with absolute paths and the approved release pins.
Use a new report path for every run.

```bash
set -euo pipefail
/usr/bin/python3 -B tools/release/live_host_preflight.py \
  --plugin "$PLUGIN_BUNDLE" \
  --fixture "$PINNED_FIXTURE" \
  --source-commit "$SOURCE_SHA" \
  --pulp-version "$PULP_SDK_VERSION" \
  --pulp-source-commit "$PULP_SOURCE_SHA" \
  --pulp-sdk-archive-sha256 "$APPROVED_PULP_SDK_ARCHIVE_SHA256" \
  --vellum-version "$VELLUM_VERSION" \
  --vellum-archive-sha256 "$APPROVED_VELLUM_ARCHIVE_SHA256" \
  --logic-path "/Applications/Logic Pro.app" \
  --reaper-path "/Applications/REAPER.app" \
  --pro-tools-path "/Applications/Pro Tools.app" \
  --output "$PREFLIGHT_REPORT"
```

The command exits successfully only when all three host bundles are readable,
the plug-in has a readable Developer ID authority, and the fixture matches the
pinned stereo 48 kHz bytes. `ready_for_manual_observation` means the operator
may begin the checklist. It does not mean any host behavior passed. A `blocked`
report identifies the missing prerequisite and retains both claims as false.

Run this preflight separately for the Standalone, AUv2, VST3, CLAP and AAX
bundles. Keep the report, bundle hash, fixture hash, and the exact host identity
with the matching live receipt.

## Fifteen-minute observation sequence

Use one host and one format per receipt. Keep account data, tokens and private
model URLs out of the receipt.

1. **Identity, one minute**  Confirm the preflight bundle path and SHA-256,
   loaded module path and module SHA-256, process ID, host bundle ID, version
   and build.
2. **Signed-out start, one minute**  Start with the catalog session signed out.
   Record the signed-out state without including account data.
3. **Sign-in, one minute**  Complete sign-in and record only the successful
   observation and timestamp.
4. **Catalog load, one minute**  Load one catalog tone and record the model
   change and load result.
5. **One-instance audio, three minutes**  Render one instance at 44.1, 48 and
   96 kHz at 32, 64 and 128 frames. Record output hashes, selected CPU/GPU
   path, eligibility and fallback reason.
6. **Four-instance audio, three minutes**  Render four independent instances
   with the same rate and buffer matrix. Record membership, output sequencing,
   deadline and fallback results for every cell.
7. **Editor and restart, two minutes**  Open, close and reopen the editor, then
   quit and reopen the host. Keep editor evidence separate from audio evidence.
   Record session persistence and state restore.
8. **Explicit logout, one minute**  Sign out, restart the host once, and record
   the signed-out result.
9. **Receipt completion, two minutes**  Fill every required field, bind the
   fixture and loaded-module hashes, and record the exact UTC timestamp.

The resulting observation must be a completed
`tone3000.live-host-receipt.v1` record. Run the existing
`tools/release/verify_live_host_receipt.py` against the pinned installer,
manifest and receipt. A prepared preflight report, a local render, or a private
blocking-readback probe cannot satisfy a live-host or A2 realtime claim.
