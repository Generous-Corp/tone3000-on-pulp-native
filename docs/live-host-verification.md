# TONE3000 live host verification

`native/tools/prepare-live-host-verification.py` creates one receipt manifest
for manual verification against one exact shipped plug-in bundle and the pinned
stereo fixture. Invoke it separately for the AUv2, VST3, and AAX bundles, with
one output manifest per format. It only inventories installed applications and
records the required matrix. A `prepared_only` manifest is not evidence of a
host pass or A2 realtime support.

```sh
python3 native/tools/prepare-live-host-verification.py \
  --plugin /absolute/path/to/TONE3000.vst3 \
  --fixture /absolute/path/to/pinned-48k-stereo.wav \
  --output /absolute/path/to/receipts/host-manifest.json
```

Use the corresponding AUv2 and AAX bundle paths for their own invocations. Do
not combine multiple bundle hashes into one manifest.

For each of Logic Pro (AU), REAPER (VST3), and Pro Tools (AAX), record the exact
host build, plug-in SHA-256, sample rate (44.1, 48, and 96 kHz), block size,
one and four instances, catalog sign-in persistence across a host restart, the
selected GPU or CPU path, the GPU status message, the explicit CPU fallback
result, impulse latency in frames, full-tail completion, state restoration after
restart, rendered-output SHA-256, and absence of dialogs or errors. Capture
editor open/close and a fresh-host restart for every format.

Do not convert a manifest into a pass until the host was observed loading the
same bundle. Do not infer A2 realtime support from a blocking-readback or
private diagnostic probe.
