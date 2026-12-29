# TONE3000 v0.0.4 live-host preflight and 15-minute checklist

Use the first 15 minutes to check the setup and observe one rate, buffer size
and instance count. Allow as much time as needed to finish. Each format needs
18 distinct live observations. The five-format collection needs 90. Preparation
time and an operator's later observation time are separate.

## Before opening the host

Prepare one inventory per format using the
[live-host instructions](live-host-verification.md#establish-the-approved-input-identities).
Pin the installer validation receipt and each approved manifest. Obtain the
independent bundle fingerprint from the corresponding **expanded signed installer
payload** with the [bundle hash function](../native/tools/tone3000_bundle_hash.py).
Never derive the approved payload pin from the installed copy.

Run the following from the checkout for each format. Keep the JSON output private.

```sh
/usr/bin/python3 -B tools/release/live_host_preflight.py \
  --installer-receipt "$APPROVED_RECEIPT" \
  --installer-receipt-sha256 "$APPROVED_RECEIPT_SHA256" \
  --manifest "$MANIFEST" --manifest-sha256 "$MANIFEST_SHA256" \
  --payload-bundle-sha256 "$APPROVED_PAYLOAD_BUNDLE_SHA256"
```

A blocked report exits with code 2. Correct the named input before proceeding.
A successful report identifies the selected host and installed module and lists
18 pending cells. It checks the pinned installer and SDK identities, installed
bundle, Developer ID signature, host metadata and fixture. It cannot establish
the identity of a running process, verify login or audio, or prove A2 realtime
support. Recheck after changes to a host, installation or fixture. If an approved
input changed, stop and reconcile the change before recording more observations.

## First observation

1. **Minutes 0–3.** Open the expected app or host. Use Logic Pro for AUv2,
   separate REAPER sessions for VST3 and CLAP, and Pro Tools for AAX.
   Standalone hosts itself. Check the running process or helper PID, start time,
   mapped executable, device and inode against the actual installed module.
   Record the module and bundle hashes. Stop if the loaded image differs.
2. **Minutes 3–6.** For the first cell of a format only, make its
   [sign-in record](live-host-verification.md#observe-sign-in-once-per-format):
   start signed out, confirm sign-in and load a catalog tone.
   Record the outcome and model changes. Omit all account data, codes and URLs.
3. **Minutes 6–10.** Choose one pending rate, block size and instance count.
   Render the fixture and retain output bytes, SHA-256, impulse latency, full
   tail, group membership, output order, deadlines, engine, exact status and
   fallback evidence. Use independent histories for four instances.
4. **Minutes 10–13.** Open, close and reopen the editor. Verify audio separately.
   Restart the host and check restored state. For the first cell of a format,
   also check sign-in persistence, then sign out explicitly and check that
   logout persists after another fresh restart.
   Every cell also records the
   [Lite and Full observations](live-host-verification.md#show-both-a2-tiers-in-every-release-cell).
   With both tiers a cell can take longer than this guide's 15 minutes.
5. **Minutes 13–15.** Record the actual observation time and every
   [required receipt field](live-host-verification.md#record-each-host-observation).
   Leave missing observations open. Preserve failures for diagnosis.

## Finish the collection

Check [loop playback in Logic Pro and REAPER](live-host-verification.md#loop-playback-in-logic-pro-and-reaper)
for AUv2, VST3 and CLAP. Record the full status line during playback,
after a split buffer, after transport stop and start, and after a confirmed
fresh preparation. Keep the fallback check separate from the GPU run.

Record each remaining combination of 44.1, 48 and 96 kHz, 32, 64 and 128 frames
and one or four instances. Retain one immutable manifest per format and a
separate receipt per cell. Never copy observations between cells. Use the same
REAPER build in both sessions. Run the
[single-cell and collection checks](live-host-verification.md#check-the-receipts-on-the-installed-machine).
The preflight output cannot substitute for either input to those checks.
