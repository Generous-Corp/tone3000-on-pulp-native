# TONE3000 live host verification

`native/tools/prepare-live-host-verification.py` creates one receipt manifest
for manual verification against one exact shipped app or plug-in bundle and
the pinned stereo fixture. Run it separately for all five formats, with one
new output manifest per format. It only inventories installed applications and
records the required matrix. A `prepared_only` manifest is not evidence of a
host pass or A2 realtime support.

```sh
python3 native/tools/prepare-live-host-verification.py \
  --plugin /absolute/path/to/TONE3000.vst3 \
  --fixture /absolute/path/to/pinned-48k-stereo.wav \
  --output /absolute/path/to/receipts/host-manifest.json \
  --source-commit <tone-source-commit> \
  --pulp-version <pulp-version> \
  --pulp-source-commit <pulp-source-commit> \
  --pulp-sdk-archive-sha256 <pulp-sdk-archive-sha256> \
  --vellum-version <vellum-version> \
  --vellum-archive-sha256 <vellum-archive-sha256>
```

Use a new output file outside the inputs for every invocation. Supply the
standalone app itself to `--plugin` so its version and bundle fingerprint
come from the same app. Only the standalone manifest inventories that app
as a host. Use separate REAPER sessions for VST3 and CLAP.

| Shipped bundle | Host |
| --- | --- |
| Standalone (`.app`) | The supplied app |
| AUv2 (`.component`) | Logic Pro |
| VST3 (`.vst3`) | REAPER |
| CLAP (`.clap`) | REAPER |
| AAX (`.aaxplugin`) | Pro Tools |

Pass `--source-commit`, `--pulp-version`, `--pulp-source-commit`,
`--pulp-sdk-archive-sha256`, `--vellum-version` and
`--vellum-archive-sha256` from the independently approved release record. The
commit and archive digest arguments are validated as lowercase hexadecimal
identities, then recorded in the manifest. These fields are operator inputs,
not archive verification. The displayed signing authority is an inventory
field. Verify signatures and archive bytes independently.

The pinned 48 kHz stereo WAV has SHA-256
`dc83b0f90c0ee5032cd4147c20532296ec4e2d7a742dcf1ff57ce32134a52f80`.
A missing host, malformed plist, unreadable fixture, digest mismatch or
missing identity requires attention before testing. Inspect the manifest
even when preparation exits successfully. The bundle fingerprint covers
relative entry names, types, permission bits and file contents or symlink
targets. Use the same algorithm on the expanded and installed bundles.
Run `python3 -B native/tools/test_prepare_live_host_verification.py` for
the inventory tests.

For each of the five formats, record the exact host build, app or plug-in
SHA-256, loaded module identity and SHA-256, sample rate (44.1, 48, and
96 kHz), block size, one and four instances, grouped membership
and output sequence, catalog sign-in persistence across a host restart, the
selected GPU or CPU path, the GPU status message, the explicit CPU fallback
result, grouped deadline and fallback behavior, impulse latency in frames,
full-tail completion, state restoration after restart, rendered-output SHA-256,
and absence of dialogs or errors. Capture editor open/close, prove editor
rendering is separate from audio acceleration, and capture a fresh-host restart
for every format. The manifest lists each of these as a required receipt
field. The preparation command does not validate a completed host observation. The release reviewer
must reject any receipt that omits a required field or still has `prepared_only` status.

Do not convert a manifest into a pass until the host was observed loading the
same bundle. Do not infer A2 realtime support from a blocking-readback or
private diagnostic probe.
