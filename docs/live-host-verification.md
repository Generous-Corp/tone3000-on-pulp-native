# TONE3000 live host verification

`native/tools/prepare-live-host-verification.py` creates one receipt manifest
for manual verification against one exact shipped app or plug-in bundle and
the pinned stereo fixture. Run it separately for all five formats, with one
new output manifest per format. It only inventories installed applications and
records the required matrix. A `prepared_only` manifest is not evidence of a
host pass or A2 realtime support.

```sh
python3 native/tools/prepare-live-host-verification.py \
  --plugin "/Library/Audio/Plug-Ins/VST3/TONE3000 Native Preview.vst3" \
  --fixture /absolute/path/to/pinned-48k-stereo.wav \
  --output /absolute/path/to/receipts/host-manifest.json \
  --source-commit "$SOURCE_SHA" \
  --pulp-version "$PULP_SDK_VERSION" \
  --pulp-source-commit "$PULP_SOURCE_SHA" \
  --pulp-sdk-archive-sha256 "$APPROVED_PULP_SDK_ARCHIVE_SHA256" \
  --vellum-version "$VELLUM_VERSION" \
  --vellum-archive-sha256 "$APPROVED_VELLUM_ARCHIVE_SHA256"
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

## Check playback, looping and offline rendering

Run these checks with A2 Lite and Full on the installed AUv2 in Logic, VST3
and CLAP in REAPER, and AAX in Pro Tools. Record the actual callback sizes,
GPU and fallback counters, the displayed reason, delay and audio before and
after each event. A host may split a buffer at a loop boundary. Check that
in each format and report any split and its effect before release. In Pro
Tools, verify the actual sound and delivery counters across the loop even
if the host supplies no playhead jump flag.

For v0.0.4, A2 plays on the CPU, so take the GPU steps with an A1 model and
check that A2 keeps playing on the CPU through the same events.

1. Start with CPU selected. Select GPU on an eligible setup and confirm
   sustained delivery after the host supplies four stable callbacks. A
   reset or seek during those first callbacks restarts observation.
2. Keep the rate and buffer size fixed. Seek, loop, reset the transport
   and stop and start playback. As long as callbacks keep arriving, the
   confirmed stream should continue. A silent buffer still counts as a
   callback. Compare the output with CPU processing of the same samples
   at the reported delay. A seek can leave audio already in the delay line
   audible for up to that delay.
3. Keep audio playing up to each pause. Test 0.4, 0.6, 0.8, 1.5 and 10 seconds
   without callbacks. Record the actual gap, host bypass and idle settings,
   and any host reinitialization. Parking can begin after 500 ms of observed
   inactivity. The 250 ms check interval and preparation time affect when
   the slot actually returns. The 0.4-second pause should keep the stream.
   For a longer pause, also exercise a return before the slot is released.
   Continue playback without another pause. Verify that the delayed CPU
   reserve takes over and the stopped slot returns on each processor.
   Compare every resumed sample from the first callback through handoff
   against an uninterrupted CPU reference with the same delay. Check for
   unchanged latency and no gaps, silence or clicks. The delayed CPU
   reserve plays first. Allow time for four fresh callbacks, preparation
   and model warmup before checking for new GPU deliveries. Record the
   actual return time, then count deliveries separately for each stream.
4. Exercise a split buffer, a burst that violates the timing limit and an
   offline bounce separately. Check that CPU processing preserves delay
   and the status explains the stop. Compare complete tails after a
   second bounce. Returning to the previous size while callbacks continue
   must leave delivery stopped. After a long gap, verify that a fresh,
   eligible stream can start at the observed size. An actual provider
   failure or dropout must remain on CPU until a fresh preparation.
   For deadline failures, check two retries after separate long pauses.
   After the third stop, the failed stage must keep its delayed CPU reserve
   and the processor must start no new stream until a new preparation. In a
   rig with several stages, a healthy stage that is already playing from the
   GPU can continue. If an edit has just started a new stream when the third
   stop is counted, that stream moves to the CPU as well. The delay which that
   edit added can stay until playback is prepared again.
5. Repeat with four instances and the editor closed. Record callbacks
   while the transport is stopped and with an unselected or bypassed track.
   Include Dynamic Plug-In Processing in Pro Tools and the REAPER settings
   for running FX when stopped and bypassing silent FX. If the host keeps
   processing, document that behavior and leave the gap test open. Keep
   all these transitions separate from the steady playback measurements.
   A fallback during steady playback fails the cell.

## Establish the approved input identities

For v0.0.5, pass `--release-version 0.0.5` to both
`tools/release/live_host_preflight.py` and `tools/release/verify_live_host_receipt.py`.
Use the same version for single cells and collections. Both commands default to
v0.0.4 and compare the selected version against the pinned installer receipt,
the installed bundle and the embedded build record. This option applies only to
live checks. The v0.0.4 packaging and publication commands remain version-specific.
For v0.0.5, omit `--a2-tier` for baseline or select `--a2-tier A2Lite` or
`--a2-tier A2Full` for a separate tier report. Preflight checks inventory
only. It creates no receipt or capture. Readiness applies to the requested
format and collection only. Check `required_collections` for blockers across
formats before collecting evidence.

The manifest's `provenance` must contain exactly `source_commit`,
`pulp_version`, `pulp_source_commit`, `pulp_sdk_archive_sha256`,
`vellum_version`, `vellum_archive_sha256` and `codesign_identity`. Extra
fields fail preflight even if the manifest hash matches.

Use the approved installer validation receipt from the
[release checklist](release-v0.0.4-checklist.md#live-host-receipts). Keep the
installer receipt, source and archive pins, and the signed payload fingerprints
from the governed build. The v2 receipt must include the package hash and
`bundle_sha256_by_format` for Standalone, AU, VST3, CLAP and AAX. Validation
computes these fingerprints from the expanded installer. AAX must also
match `pace_verified_aax_sha256`. Internal inspection issues no receipt.
Before approving **each** manifest, compare
`plugin.sha256` with the corresponding signed bundle in the expanded approved
package and record both fingerprints. Stop on any difference. The
[shared fingerprint function](../native/tools/tone3000_bundle_hash.py) applies
the same rules to the expanded and installed trees.

Retain independent, lowercase SHA-256 pins for the approved installer receipt
and the five approved manifests. After review, pin each completed observation
and the collection file as well. Never refresh a pin to match an unexpected
input. These hashes identify bytes. The reviewer must establish who made the
observations and verify the signing, SDK and provider evidence separately.

## Record each host observation

Leave the prepared manifest unchanged. Write a separate JSON receipt per
format, sample rate, block size and instance count. Use these fields in
addition to every entry in the manifest's `matrix.required_receipts`, except
`catalog_auth_persisted` and `explicit_logout`. The format's
[sign-in record](#observe-sign-in-once-per-format) satisfies those two, and the
cell names it in `signin_record_sha256`. A release cell with
[tier observations](#show-both-a2-tiers-in-every-release-cell) also leaves out
`impulse_latency_frames`, `model_sha256` and `reported_pdc_samples`: each tier
observation records its own impulse measurement. The
[ten tests for v0.0.4](#ten-tests-for-v004) leave out more fields, whatever the
manifest lists. The checker refuses a cell with any
other field, or with a sign-in or logout field at any depth.

- Set `schema` to `tone3000.live-host-receipt.v1`, `status` to `verified`,
  and `claims` to `{"live_host_verification": true, "realtime_a2": false}`
  for an ordinary host observation. Omit all `a2_*` fields in that
  case. Omit `model_sha256` for CPU observations. Set `prepared_only`, `diagnostic_only`,
  `blocking_readback`, `diagnostic_probe` and `private_probe` to boolean false.
- Copy `package_sha256` from the approved installer receipt. Record
  `provenance` with the same six release identities as the manifest.
  Use the exact `host` and `format` strings in `matrix.host_formats`.
  Set `receipt_timestamp_utc` to the time the cell receipt was finalized, in UTC
  ending in `Z`. Finalize it once the format's sign-in record exists. The audio
  observations can be collected earlier. Keep their original capture times.
  Use `true` or `{"passed":true}` for a successful `load_result`. Keep
  supplementary fields such as `details` in separate notes.
  The maximum age is 30 days and clock skew allowance is five minutes.
- Observe the actual host or hosting helper. Capture the executable mapping,
  process start time, device and inode while it is loaded. Preserve that
  evidence separately. Record `plugin_process_identity` as `pid=1234`
  with the observed PID and an optional single-token `name=...`. Match
  `loaded_module_identity.process_id`, `module_path`, `bundle_path` and
  `bundle_sha256` to the correct process and installed bundle. Record the
  executable digest in `loaded_module_sha256`.
- Verify editor open, close and reopen, model changes and state restoration
  after a fresh host restart. Name the format's
  [sign-in record](#observe-sign-in-once-per-format) in
  `signin_record_sha256`. A cell carries no `catalog_auth_persisted`,
  `explicit_logout` or other sign-in or logout field.
  Exclude account data. Check audio independently of editor rendering.
  Except in the ten tests for v0.0.4, save the rendered output and its SHA-256 and the measured
  impulse latency (per tier in a tier receipt). Always record the
  full tail, group membership, output order, deadlines and fallback results.
- Record `GPU_or_CPU_path` and the exact `gpu_status_message`. In
  `fallback_eligibility_and_reason`, give a reason and set `eligible` to true
  for a usable fallback. Set `gpu_eligible` to false for a CPU fallback or
  true for GPU delivery. Independently verify `cpu_fallback_result`.

Every A1 GPU observation needs one `a1_gpu_binding` object with these exact
fields. Record the full GPU status with positive GPU delivery and zero
fallback. An older receipt without the binding cannot qualify this build.

```json
{
  "model_sha256": "ceb53469a19ce278e2235da982ae676cb8d5451a8de22a7ecc7a2617d07224d1",
  "model_sample_rate": 48000,
  "profile": "A1 WaveNet",
  "stage_count": 1,
  "lead_blocks": 2,
  "stage_delay_samples": 384,
  "reported_pdc_samples": 384,
  "gpu_added_latency_samples": 384
}
```

`stage_count` is the number of serial A1 stages. It is independent of the
one/four parallel instances in the receipt. The verifier accepts one or three
serial stages and computes the expected total PDC as the host conversion delay
plus the rounded sum of the 384-sample model delays. The expected total PDC is
382/384/844 samples for one stage and 1087/1152/2380 for three stages at
44.1/48/96 kHz. At 44.1 kHz, round the combined model delay once. The
`+N samples` suffix in `gpu_status_message` reports the added GPU compensation.
The host reports total PDC separately.

Record the measured impulse peak in `impulse_latency_frames`. It can include
the model's peak lag. Record the compensation reported by the host separately
in `reported_pdc_samples`. A stale delay, a foreign hash or a different
profile fails verification. Omit A1 fields for CPU and A2 observations.

A realtime A2 claim requires a separate live GPU observation. If setting
`claims.realtime_a2` to true, record `model_sha256`, `a2_model_variant`
(`A2Lite` or `A2Full`), `a2_realtime_basis` (`live_host_observation`), and
both `a2_execution_mode` and `render_source` as `live_realtime_host`. Use
the full GPU audio status showing positive GPU blocks and zero fallback.
Use one active A2 stage per instance. Its five lead blocks and one adapter
block add 768 samples at the 48 kHz model rate. Record the host's total
compensation as a top-level integer `reported_pdc_samples` and the measured
impulse peak separately in `impulse_latency_frames`. Both tiers and both
parallel instance counts use the same values.

| Host rate | Audio Stats added samples | Total host PDC including conversion |
| --- | ---: | ---: |
| 44.1 kHz | +706 | 735 |
| 48 kHz | +768 | 768 |
| 96 kHz | +1536 | 1612 |

Never derive this claim from a private, diagnostic or blocking-readback probe.

For every A2 observation, including a single cell, load the pinned 48 kHz A2 reference NAM
and check its `model_sha256` against
`0c09c293df07f6e0871b4215f6bfc788f57509bf08b0b5a5ed2bbac04fc70967`.
Confirm the selected child in each instance. Record its `a2_model_id`
from the [NAM identity reader](../native/tools/a2_nam_identity.py) and
the corresponding `a2_calibration_record` filename from the approved
installer's `a2_release_pair`. Record the SHA-256 of the installed file
as `a2_calibration_record_sha256`. The filename identifies hardware, OS build
and tier. The NAM digest identifies the file and the model ID identifies
the selected child. Include `a2_nam` with the absolute physical `path` to
the reference file and its `sha256`. Keep the file available privately.
The verifier reads the bytes and computes the selected child identity.

Use a nonempty `a2_session_id` identifying the observed session in both
the receipt and its capture. Record a nonzero `rendered_output_sha256`.
In `grouped_instance_membership_and_sequence`, use only `membership` and
`sequence`, ordered arrays of bare integer or string IDs that are identical
after normalization. For example, the string `"01"` and integer `1` both
identify lane `"1"`. Never use both for distinct lanes. For A2, each strict
observation, including `audio_render_result`, must be `true` or exactly
`{"passed":true}`. Keep the measured counters in the capture.
Use only `{"deadline_met":true,"fallback":{"passed":true}}` for a successful
`grouped_deadline_and_fallback` summary. Place measured counters in the
capture. Use `{"passed":true}` for the separate `cpu_fallback_result` check
and only `eligible`, `gpu_eligible` and `reason` for fallback eligibility.
Use plain strings for the GPU path and status. Omit extra receipt fields,
including aliases such as `a2_tier`. Keep `plugin_format_and_path` to
`format` and `path` and `loaded_module_identity` to the four fields above.

Record the following two arrays in the order of the validated group membership.
Each row needs the zero-based `index` and the normalized `group_identity` string.
Use one row per independent instance, including for a single instance.

- `a2_instance_bindings` records `serialized_model_sha256`, `selected_child_index`,
  `model_id` and `active_a2_gpu_stages`. Each instance must have exactly one
  active GPU stage for the selected child.
  For a v0.0.5 four-instance Standalone GPU capture, include the app's
  positive integer `process_id` and a distinct positive integer `processor_id`
  for each live processor in both its binding and its capture lane. Copy the
  process ID from the observed owner of the loaded module. Preserve the
  processor IDs from the same run through capture. Four open copies with
  one GPU owner can only prove the ordinary baseline. Start the app with
  `--a2-lanes 4` to run four independent processors in its one process
  (see "Four lanes in one Standalone process" below). The cell stays blocked
  when the installed app lacks that support.
- `a2_lane_evidence` records `excitation_sha256`, `output_sha256`, `gpu_status`,
  `added_latency_samples`, `fallback_blocks`, `gpu_blocks` and `deadline_met`.
  Use distinct inputs and retain their recordings and the corresponding outputs.
  Record the exact Audio Stats line and counts for each instance. The first
  instance supplies the top-level `gpu_status_message`. A missed deadline or
  fallback rejects the cell.

The Audio Stats line also names the worker of the A2 stage, for example
`GPU audio · GPU blocks 40 · Fallback 0 · A2 workers realtime 1 · SDK fallback 0 · +768 samples`.
Copy it unchanged. `Fallback` counts audio blocks from the CPU, while
`SDK fallback` counts A2 stages on the SDK's own worker because the system
did not grant the plug-in's worker its priority. Every instance must show
`A2 workers realtime 1 · SDK fallback 0`. A receipt can record another count,
but that cell does not qualify, even with uninterrupted GPU delivery. The
measured timing evidence covers only the plug-in's own real-time worker.
A CPU cell cannot name an A2 worker.

Restoring a state during playback can let a few milliseconds of unprocessed
input through.

At 44.1 kHz, restoring a state during playback can slightly change the model's
high-frequency detail until playback is prepared again. The delay does not
change.

The operator still has to check the model selection in each open instance
and compare the recorded audio to the saved digests. The verifier cannot
observe the host's controls or rerender the session.

| Variant | Child index | Calibration record |
| --- | --- | --- |
| `A2Lite` | 0 | First entry, ending in `-lite.json` |
| `A2Full` | 1 | Second entry, ending in `-full.json` |

## Preserve a separate A2 capture for each cell

From the session observations, retain one JSON file per cell and tier.
Pin its exact bytes independently with lowercase SHA-256 before assembling
the receipt. Keep the file and pin outside the receipt. Never reconstruct a
capture from receipt fields or change its pin to accommodate an edit.
The verifier reads the pinned bytes once and checks these exact fields.

- Set `schema` to `tone3000.live-a2-capture.v1`. Record `package_sha256`,
  `plugin_bundle_sha256`, `loaded_module_sha256`, `module_path` and `process_id`
  for the loaded product. The last two match `loaded_module_identity`.
- Record `a2_session_id`, `host`, `format`, `sample_rate`, `block_size`,
  `instance_count`, `fixture_sha256`, `rendered_output_sha256` and
  `reported_pdc_samples`. Include the observed selection and calibration
  as `model_sha256`, `a2_model_variant`, `a2_model_id`, `a2_calibration_record`
  and `a2_calibration_record_sha256`.
- Record `callback_count` and `frames` for one uninterrupted fixed-buffer
  window after warmup, shared by all lanes. Record `monotonic_epoch_ns`,
  the nonnegative scheduled start of the first block on a single monotonic
  clock shared by all lanes. Use integers for all counts and times.
  Require `frames = callback_count * block_size`. Choose a window for which
  `frames * 48000 / (sample_rate * 128)` is an integer of at least two
  model quanta. For example, multiples of 147 callbacks work at 44.1 kHz
  for all three block sizes.
- Supply a `lanes` array in group order. Each object records zero-based
  `index`, string `group_identity`, `selected_child_index`, `model_id`,
  `excitation_sha256` and `output_sha256`. Record `initial_gpu_blocks` and
  `final_gpu_blocks` at the window boundaries. The difference must equal
  the model quanta above, and the final count must match the lane's
  `gpu_blocks` and Audio Stats. Record the exact `gpu_status` string,
  integer `added_latency_samples` and boolean `deadline_met`. These and
  `fallback_blocks` must match that lane's receipt values and types.
  Include `scheduled_deadline_misses`,
  `callback_overruns`, `protected_blocks` and `fallback_blocks` for the
  window. Count every host block with protected playback, even if it
  completes no model quantum. All four counters must be zero.
- Each lane also contains `callbacks`, one object per callback in order.
  Each object has a zero-based contiguous `index`, actual `frames` equal to
  `block_size` and the shared `scheduled_start_ns` for that index. Compute it
  as `monotonic_epoch_ns + floor(index * block_size * 1000000000 / sample_rate)`.
  Rounding each period separately causes drift, including at 44.1 kHz.
  Record each lane's measured `actual_start_ns` on the same clock and its
  positive elapsed `execution_ns`. Lanes may start at different offsets.
  Each `start_delay_ns` must equal `actual_start_ns - scheduled_start_ns`
  and be nonnegative. Require
  `(start_delay_ns + execution_ns) * sample_rate <= block_size * 1000000000`
  for every callback, including the last.

The monotonic clock is scoped to one capture file. `monotonic_epoch_ns`, all
scheduled and actual start times, delays and execution durations use one clock
shared by that file's lanes. Do not compare those clock values across cells,
formats, rates, block sizes, instance counts or tiers. Collection verification
checks each cell's timing internally, then relates cells by their matrix
coordinates and independently pinned receipt and capture bytes. `a2_session_id`
identifies the observed session for its cell and may recur in another cell, so
the collection does not impose a globally unique session-ID rule.

Retain the original traces and audio for review. Missing measurements leave
the cell unverified. A pin detects substitutions against the retained bytes.
Operator evidence cannot prove that a DAW ran or that a child produced
particular audio. The verifier neither acquires traces nor authenticates
their origin.

## Loop playback in Logic Pro and REAPER

Use the installed AUv2 in Logic Pro and separate VST3 and CLAP sessions
in REAPER. Check both A2 Lite and Full. Start with one enabled model.
Keep these observations alongside the corresponding cell receipt, with
its host, format, rate, block size, model hash and loaded module hash.
Do not mix a forced fallback into the uninterrupted GPU measurement.

1. Start on CPU, select GPU and record the full Audio Stats line once
   GPU blocks advance with zero fallback. A selected toggle or a ready
   message alone cannot establish GPU delivery.
2. Enable cycle or repeat playback. Cross several loop boundaries, then
   move one boundary off the buffer grid and add automation there. Capture
   the actual callback sizes and any new preparation, the status before
   and after each crossing, latency and audio continuity. A boundary need
   not split a callback. If no split was observed, leave that case open.
3. With steady callbacks and no other refusal, GPU blocks must continue
   advancing. Any confirmed short or oversized outer callback for that
   preparation must stop A2 submissions immediately, even if it completes
   no model block. Allow the already staged audio tail to drain. The
   status line must identify CPU fallback and the reason. Check Audio
   Stats for the full message. Historical GPU counts and a zero fallback
   counter can coexist with protected CPU playback. Treat any continued
   GPU delivery on that node after the tail, a misleading status or an
   audio dropout as a failure.
4. Stop and restart transport. Distinguish continuous callbacks,
   a long callback gap that releases the provider, and a new host
   preparation. A stopped node cannot resume submissions. Verify that
   any recovery uses a fresh node, with new GPU blocks advancing and
   no fallback in the new steady observation.

Keep the exact text, callback trace and rendered audio hashes with the
observation. If preparation or callback size cannot be established, mark
it unknown. A loop test does not replace any required runtime cell.

## Observe sign-in once per format

Sign-in is observed once in each of the five formats, not once per cell. The
person who owns the account signs in. Start signed out, sign in, load a catalog
tone, restart the host and check that the session persisted. Then sign out,
restart and check that the logout persisted. Write what was seen to one JSON
record with exactly these fields.

| Field | Value |
| --- | --- |
| `schema` | `tone3000.live-signin-record.v1` |
| `status` | `verified` |
| `format`, `host` | The pair from `matrix.host_formats` |
| `plugin_bundle_sha256` | The installed bundle, as in the manifest's `plugin.sha256` |
| `source_commit` | The approved source commit |
| `manifest_sha256` | SHA-256 of the format's approved prepared manifest |
| `recorded_timestamp_utc` | UTC ending in `Z`, after the manifest was prepared |
| `catalog_auth_persisted` | `true` or `{"passed":true}` |
| `explicit_logout` | `true` or `{"passed":true}` |

Prepare the format's one manifest before signing in. The record names that
manifest by SHA-256 and must be dated at or after it, so a manifest prepared
again, for example for another host build, needs a new sign-in observation.

Keep account names, codes, URLs, tokens and client identifiers out of it. Pin
its SHA-256 like a receipt. The manifest's `required_receipts` still names the
two sign-in fields, and this record supplies them for every cell of the format.
The verifier refuses a cell without the record, a record of another format,
host, installed bundle, source commit or manifest, a changed record, a cell that states
sign-in or logout itself, and a collection with two records for one format.
An observation of one format says nothing about another.

## Ten tests for v0.0.4

The only supported v0.0.4 publishing configuration runs A2 on the CPU
and requires ten cells, two in each format. The installer receipt must
include `"a2_execution": "cpu"` and no other `a2_*` fields. Historical
generic preflight fixtures without that selection used a 90-cell matrix.
They cannot publish as v0.0.4. Preflight blocks them even when the receipt
has a matching hash.

| Test | Rate | Buffer | Instances | GPU setting for A2 | Then |
| --- | --- | --- | --- | --- | --- |
| 1 | 48 kHz | 128 frames | 1 | Off | One A1 model on the GPU |
| 2 | 44.1 kHz | 32 frames | 4 | On | |

Both tests record Lite and Full as described in the next section, with these
differences. `result` is `cpu`, `GPU_or_CPU_path` states CPU, and `gpu_eligible` is
false. The Audio Stats line must be exactly the one for the test's GPU setting.

```text
GPU off: CPU audio · No A2 GPU calibration was found for this Mac. Using CPU.
GPU on:  CPU audio · GPU preferred · No A2 GPU calibration was found for this Mac. Using CPU.
```

The GPU button cannot be turned on while a rig holds only A2 models. For test 2,
load an A1 model in each instance, turn GPU on, then load the A2 model. The rig
keeps the setting. All four Standalone copies show the same line.

This line has no counters, so two crops of it can be the same image, and the checker
refuses a status screenshot that is used twice. Capture the whole screen with
something in it that changes, such as the transport position or the menu bar clock with seconds.
Some fields differ, because a receipt states only what somebody saw or heard.

| Field | In these tests |
| --- | --- |
| `rendered_output_sha256` | Leave it out. No file is rendered |
| `impulse_latency_frames` | Leave it out of each tier. No impulse is measured |
| `reported_latency_samples` | AAX only, in each tier: the delay Pro Tools shows for the plug-in, 0 at 48 kHz and 29 at 44.1 kHz. A2 on the CPU adds only the rate conversion. Leave it out elsewhere: the A2 CPU sound check compares it for AU, VST3 and CLAP, and Standalone shows none |
| `fixture_sha256` | Leave it out for Standalone, which plays a live input. The other formats play the pinned file |
| `editor_open_and_close` | For Standalone, quit the app and open it again. Closing its window quits it |
| `grouped_deadline_and_fallback` | `deadline_met` means that nobody heard a gap and the host showed no overload |

The checker refuses a value where the table says to leave the field out.

Test 1 ends with `a1_gpu_observation`. After A2 Full, load the pinned A1 model in
the same instance, turn GPU on, and play for at least 30 seconds.

| Field | Value |
| --- | --- |
| `result` | `gpu` |
| `a1_gpu_binding` | The [A1 binding](#record-each-host-observation) for one stage |
| `play_start`, `play_end` | `utc`, `text` and `screenshot`. The line reads `GPU audio` with `Fallback 0`, and GPU blocks increase |
| `audio` | As for a tier |

The screen and the ear are enough for this. The binding holds fixed values of the pinned
model, and its delay must match the `+384 samples` in the line. No file or recording is needed.

The checker refuses the line of the other GPU setting, any line that shows A2
on the GPU, an A2 `result` of `gpu`, a test 1 without its A1 observation, and
any other rate, buffer size or instance count.

**What these tests do not measure**

- They do not compare sound. The A2 CPU sound check does that for VST3, CLAP and AU.
  Standalone and AAX have no automatic sound comparison and are judged by ear.
- They do not measure latency.
- They time no callback.
- The other rates, buffer sizes and instance counts are not tried in a host.

## Show both A2 tiers in every release cell

The v0.0.5 baseline has 90 cells. Each one shows A2 Lite and then A2
Full on the same instances. Load Lite, observe, switch each instance to Full
and observe again. The switch is the cell's model change. A cell carries the
two observations in `tier_observations`, keyed `A2Lite` and `A2Full`. It keeps
`claims.realtime_a2` false and has no `a1_gpu_binding`.

These observations are not timing evidence. No callback time is recorded in a
host, and no in-host callback time is claimed. The real-time evidence is the
separate timing run.

Before the first cell, turn on **Per-Block NAM Size** in Settings, which shows
the tier buttons, and turn the info bar off. With the info bar on, a long
status line is shortened and loses its counters. The status line is painted, so
read it from the screen and keep a screenshot. It does not name the tier. The
screenshot of the selected tier button does.

Each tier observation has these fields.

| Field | Value |
| --- | --- |
| `tier` | `A2Lite` or `A2Full`, matching its key |
| `result` | `gpu`. Otherwise record `cpu` or `unsupported` with a `reason`; the cell fails on this Mac |
| `model_sha256`, `model_id` | The pinned A2 file and the tier's child identity |
| `restart` | `transport`; `audio_device` for Standalone, which has no transport |
| `instances` | One object per instance, with `index` from 1 |
| `impulse_latency_frames` | The impulse peak measured with this tier loaded, in frames |
| `audio` | `{"method":"ear","no_audible_fault":true}`, or a comparison with the CPU reference |

Each instance records `tier_screenshot` and four status samples, `play_start`,
`play_end`, `restart_start` and `restart_end`. A sample has `utc`, the whole
Audio Stats line in `text`, and `screenshot`. Both tiers show
`A2 workers realtime 1 · SDK fallback 0` in that line, and any other count fails
the cell. The footer can show a shorter line without the counts. Screenshots are `{"path","sha256"}` of a PNG file. Each instance also
records `instance_id`, its identity from the cell's grouped membership, in the
same order.
Play for at least 30 seconds between `play_start` and `play_end`, stop and
restart, then play for at least 30 seconds between `restart_start` and
`restart_end`. In each pair GPU blocks must increase and Fallback must not. A
playing sample reads `GPU audio` with `Fallback 0`: the plug-in counts no CPU
block while it starts. After the restart `GPU selected` is also
accepted with a `Fallback` count above 0, because an earlier fallback changes the
label. A line the plug-in cannot print, such as `GPU audio` with a fallback, is
refused, and so is a count that rises between two samples. Counts of late stops
are not shown by the plug-in and are not recorded.

Screenshots must be whole, non-interlaced PNG images, which a macOS screen capture
writes, and recordings PCM or float WAV files with audio in them. Samples older
than 30 days are refused. With four instances, all four play through the same
30 seconds in each window. The last sample comes before the receipt is
finalized. Two cells cannot share a live recording; they can share a CPU
reference.

Two cells cannot share a status screenshot. Tier button crops can look the
same in two cells. No status screenshot may serve as a tier button anywhere.

A recording host can replace the listener with `method` `cpu_reference`, a
`capture` and a `reference` file (WAV), the peak `residual_dbfs` and the
`tolerance_dbfs`, which is −95 dBFS or lower. The checker pins the two files
and compares the stated numbers. It does not compare the audio.

The capture and the reference must not hold the same bytes, and the Lite and
Full captures must not either, even as separate files. A recording from the GPU
is not bit-identical to a CPU render, and the two tiers are different models, so
identical bytes mean that one recording was used twice.

A cell with tier observations has no top-level `model_sha256`,
`reported_pdc_samples` or `impulse_latency_frames`. Each tier names its model,
each status line carries the delay, and each tier records its own measured
`impulse_latency_frames`.

The cell's `gpu_status_message` is the A2 Full `play_end` line of the first
instance that runs on the GPU. The collection refuses a cell without both tiers, a tier that did not
run on the GPU, swapped or relabeled tiers, and a status screenshot used for two
samples or two cells. One capture may show the same sample of several instances,
and crops of a tier button may repeat between cells. It cannot tell whether a screenshot shows what the
receipt says. A person has to check that.

For v0.0.5, the verifier requires three 90-cell collections on the same
approved installer. The baseline collection contains the ordinary host
receipts and the Lite and Full observations. The `A2Lite` and `A2Full`
collections each contain one explicit tier, one independently pinned callback
capture per cell and the corresponding calibration and model identity. Use
`--a2-tier A2Lite` or `--a2-tier A2Full` when checking one of those collections.
These collections are checked separately because a prepared manifest or a
receipt without its capture cannot establish the tier evidence. A receipt with
only an A1 binding or a CPU path can still be checked alone, but it does not
satisfy an A2 tier collection.

### Required cells and the four Standalone copies

Each v0.0.5 collection requires all 90 cells across five formats, 44.1, 48
and 96 kHz, 32, 64 and 128 frames, with one and four instances. No blocked
cell can be skipped or replaced with a baseline receipt.

**Explicit Standalone tiers.** Each four-instance cell in `A2Lite` and
`A2Full` requires four independent GPU processors in one app process, with one
active A2 stage per processor and uninterrupted GPU delivery on every lane.
Four stages in series cannot qualify. Four application copies have only one GPU
owner and provide baseline proof only.

Preflight marks the nine four-instance cells of each tier as `blocked` unless
the installed Standalone module it pins carries the marker
`tone3000.standalone-quad-lanes.v1`, which the app embeds only when it can run
four lanes (`--a2-lanes-support` prints it). The source holds one copy, stored with an explicit leading NUL, so it is always a whole NUL-delimited string; `tools/release/check_quad_marker.py <Standalone executable>` runs the preflight's own test on the built binary and macOS CI does so. Without the marker the explicit
Standalone preflight exits 2 with status `blocked`, retains all 18 rows and marks
the nine one-instance rows `pending`. Both explicit collections then remain
blocked at 81 usable cells out of 90 each. With the marker, the nine cells are
`pending`, the report carries `standalone_four_lane`, and the preflight
checklist tells the operator to start the app with the complete per-tier arguments given on each four-instance row, replacing the quoted model, fixture, fixture digest and evidence directory placeholders; one-instance rows carry no such arguments. The marker
only says the app can host four lanes. The receipt verifier still requires a
positive `process_id` equal to the loaded module's, and a distinct positive
`processor_id` for each lane, in the binding and in the capture lane.

### Opt-in one-processor raw callback export

For VST3, AUv2, CLAP, AAX and the ordinary one-processor Standalone, set
`TONE3000_A2_CAPTURE_DIR` to an existing absolute private directory before
the plug-in instance is created. Unset or empty leaves the export worker off.
The directory must belong to the current user and must not be group or world
writable. Before the worker starts, the processor opens and validates every
path component without following symlinks. The worker keeps that directory
descriptor and uses it to create a private
`a2-FORMAT-pPID-iINSTANCE/raw.json` file with exclusive creation. A short
window is `raw.partial.json`; a full window detached by release, reprepare or
destruction is `raw.failed.json` even if its rows are otherwise healthy. A full
window detached at the worker deadline, or with nonlive, protected, fallback,
dropout, discontinuous or changing-rig observations, is also `raw.failed.json`.
These two names are diagnostic inputs, never successful raw captures. The audio
callback records bounded scalar observations; serialization and file I/O run
on the control worker. Four-lane Standalone uses the separate recorder below.

The opt-in worker owns one 588-callback window at 44.1 kHz or 512 callbacks
at 48/96 kHz after a prepared, admitted single A2 rig, confirmed host shape
and a callback that actually observed live GPU delivery with a positive GPU
count. The worker consumes one nonzero published rig generation and refuses
admission if it has not armed within five minutes. Once armed, it never rearms
behind a queued lifecycle capture. A two-second bounded collection grace lets
an in-flight callback finish after the deadline. If the worker retires while
a writer still holds the window, the next quiescent release, reprepare or
destruction detaches its nonempty rows for diagnostic export. The pending
handoff is exchanged atomically so the worker and control side cannot write
the same capture twice. Lifecycle ownership is read and detached under the
same rig lock as arming, before cancellation. Lifecycle and deadline
dispositions are frozen at detachment, separate from the callback verdict;
the serializer reads all three without changing them. Collection rechecks the
deadline under the rig lock: a lock acquired after expiry gives the detached
window a diagnostic disposition even if the preceding retry check was early.
A worker exports only
the ticket it armed. Public arm and take operations are manual-only, and one
processor instance selects manual or automatic mode once. Successful file
creation still depends on a writable validated directory.
The provider's delivery path
state stays on the audio thread. Each single instance starts at its own next
callback after live delivery. `TONE3000_A2_CAPTURE_START_SAMPLE` and the older
`TONE3000_A2_CAPTURE_START_NS` are retired: setting either variable refuses
automatic capture. Separate DAW instances do not have a proven common cycle
origin under host buffering or delay compensation. The shared-context four-lane
Standalone recorder below supplies the four-lane path. A single-instance raw
capture is still observed evidence, not an independently planned schedule or
deadline proof.
A release, reprepare or destruction preserves a shorter nonempty window.
Zero-row lifecycle handoffs produce no file and end that worker's one-window
attempt; a later activation requires a new opt-in instance. A raw file carries model and
calibration identity, delivery counters and callback entry/exit observations.
The callback window carries its failure verdict with its lifecycle: completion
freezes that verdict, collection transfers it with the rows, and a late
callback cannot change it. Post-publication cancellation discards only an
empty window; a raced writer's rows remain diagnostic evidence.
It always has `schedule_valid: false`. Host time and validity remain raw;
neither a host timestamp nor the first observed entry is a scheduled start.

This export is a diagnostic input to the separately pinned schedule and audio
join described above. It is not a `tone3000.live-a2-capture.v1` file, a GPU
delivery verdict or proof of a deadline. The installed-host collection must
still provide independently observed planned starts, cycle IDs, period and
clock-domain mapping for the same window. The headless
`tone3000-test-a2-slot-handoff ... capture-io` control drives the five
factories with simulated admission and a test-only synthetic promotion,
including 40-row partial windows and
allocation-failure containment; it does not replace installed-host proof.

### Four lanes in one Standalone process

The default Standalone is unchanged: one processor, CPU, the same Login and
Logout. Four lanes are an explicit opt-in so that a tester starts them on
purpose:

```
TONE3000 --a2-lanes 4 --model <a2.nam> --a2-tier lite --a2-gpu on
```

- `--a2-lanes` accepts only `1` (the default) or `4`. Any other count is refused.
- Every lane is a distinct processor with its own parameters, histories and A2
  stage. `--model` and `--cabinet` load into every lane. `--lane-model N=file`
  and `--lane-cabinet N=file` override one lane. `--a2-tier lite|full` selects
  the tier in every lane. `--a2-gpu on|off` sets the GPU request in every lane.
- The four lanes share the one process and so the one A2 GPU owner.
- Ordinary four-lane mode receives device input. With `--a2-lane-fixture`, every
  lane receives silence from the first callback, including warmup and the armed
  interval, and again after recording ends or fixture loading fails. Device audio
  never enters the lane histories or GPU pipeline. During recording, each lane
  receives its own deterministic fixture path (offset and gain per lane, see
  `native/src/A2LaneAudio.hpp`). Qualification is configured before the first
  prepare and cannot be enabled or disabled later on the same processor. The
  manual production GPU-capture API requires the same launch-time isolation.
- Lane outputs are never mixed. The device hears one lane, the heard lane,
  lane 0 unless `--a2-heard-lane N` says otherwise. The editor is bound to the
  heard lane, so its controls, model picker and Audio Stats describe that lane
  only. The other lanes are silent at the device and are configured from the
  command line.
- `--a2-lane-fixture <WAV at the device rate, stereo> --a2-lane-evidence <directory>
  [--a2-lane-fixture-sha256 <hex>] [--a2-lane-warmup <seconds>]` starts a worker
  that the lane processor owns. It starts after audio is prepared, waits for the
  device's callbacks, loads the fixture, records one window of all four lanes
  after the warmup, and writes the evidence into a new directory. An existing
  evidence directory is refused, including after an audio restart; choose a new
  destination for each capture. A failed write may leave a partial directory,
  which is also never reused. The worker is joined before audio is
  released or the processor is destroyed. The capture is sized from the callback
  size the device actually delivers, not from the prepare maximum (Pulp prepares
  for at least 4096 frames). It is refused, with the reason printed, when that
  size is not 32, 64 or 128 frames or varies, when the fixture's rate differs from
  the device's, or when the four lanes are not all on the A2 GPU with one model
  block each.
- Four-lane mode never restores or saves the plug-in state that the ordinary
  Standalone keeps, so a session starts from its launch options and cannot
  overwrite the ordinary app's saved model, tier or GPU setting.
- The evidence directory holds `lane-evidence.json`, per lane input and output
  32-bit float stereo WAVs, and raw per-callback rows as JSONL with no filtering
  or aggregation: `callback-entry.jsonl` (the app's own observation of every
  callback) and `lane-N-callbacks.jsonl` (each lane's own window row: start and
  end clock readings, host time, position, rig generation, frame count,
  realtime and discontinuity flags, and before and after delivery counters for
  GPU blocks, fallback blocks, dropouts, protected CPU blocks, live and
  protected audio). `lane-evidence.json` carries the SHA-256 of each file, the
  app `process_id`, each lane's `processor_id`, and `complete`,
  `recorder_valid`, `windows_aligned` and `incomplete_reasons`.
  The quad control worker also serializes each already detached processor
  window as `lane-N-raw-a2.json` in `tone3000.raw-a2-capture.v1` format, with
  `instance_id` equal to that lane's `processor_id`. Pin each raw file
  independently alongside the manifest. An incomplete lane can lack a valid
  raw file; a complete manifest requires all four.
- Clock domain. `observed_entry_steady_ns` is `std::chrono::steady_clock` in
  nanoseconds, read once at the start of the wrapper's `process()` (CLOCK_UPTIME_RAW
  on macOS), and `observed_entry_mach_ticks` is `mach_absolute_time` read in the
  same callback. The evidence records the `mach_timebase_info` numerator and
  denominator, so nanoseconds = ticks * numer / denom. These are observed entry
  times, never scheduled starts: the schedule and deadlines belong to the capture
  producer. The shared entry stamp gates all four lane windows and the recorder so
  they begin at the same callback, and it is each row's `cycle_ns`, the identity of
  the outer cycle bound to all four lanes. It is never a lane's start. Each lane's
  rows (`lane-N-callbacks.jsonl`) carry `lane`, `outer_index`, `cycle_ns`, the
  lane's own `start_ns` and `end_ns` (its own `steady_clock` readings at the entry
  and exit of its `process()`), `since_cycle_entry_ns` (= `start_ns - cycle_ns`, the time since the observed cycle entry; it is not a scheduled delay and must never be copied into a live `start_delay_ns` field), the
  same instants in `mach_absolute_time` ticks and nanoseconds (wide-integer
  conversion with the timebase cached off the audio thread), raw `host_time_ns`
  and `position` with their own validity bits, discontinuity, rig generation, and
  `schedule_valid: false` (no schedule is claimed). `callback-entry.jsonl` adds
  the outer exit, read after lane dispatch and the output copy.
- Host time. The Pulp 1.333.0 Standalone supplies no host time, so `host_time_ns`
  and `host_time_valid` are recorded exactly as given (0 and false) and are never
  used as evidence or to decide `complete`.
- `complete` is true only when the recorder saw every callback valid, no callback
  was missed while recording, every lane's window is exactly the recorded
  callbacks (each row's `cycle_ns` equals that callback's entry), and for every
  row of every lane: a start not before its cycle, an end after its start and
  not after the outer exit, realtime, live before and after, the exact sample
  rate and block size, one rig, and no discontinuity or protected audio. Fallback,
  protected-CPU and dropout counters must equal their first value in every
  before and after snapshot, so a rise that is reset before the next callback
  still fails. GPU blocks advance only inside a callback (the audible delivery
  counter is credited by the process path, not by the worker), so each row's
  `after` must not be below its `before`, the next row's `before` must equal this
  row's `after` (a change between callbacks is a contradiction), and the total must
  advance by exactly the window's 128-frame model quanta (`callbacks * block * 48000 / (rate * 128)`).
  The counter is the SDK's callback-side selected-output counter, and its pacing is the producer's continuous-phase rule
  (`produce_live_a2_capture.py validate_raw`): with `num = block * 48000` and `den = rate * 128`, every callback's step
  is `floor(num/den)` or `ceil(num/den)`, and with `delivered` the blocks since the window start, `phase_low =
  max(phase_low, delivered*den - (i+1)*num)` must stay below `phase_high = min(phase_high, (delivered+1)*den -
  (i+1)*num)` (starting at 0 and `den`). The causal lead changes which input produced an output, not how many quanta a
  callback selects, so there is no latency allowance or slack: "2 then 0", every block credited to callback 0, and
  sorted or bursty legal steps are all refused, as is `0,1,1,0` at 48 kHz / 64 frames, whose prefixes are each in bounds. One
  initial phase `p` in `[0, den)` must give `delivered(k) = floor((p + k*num)/den)`; the native `evaluate()` calls
  `a2::advanceContinuousPhase` (`A2CallbackTiming.hpp`, the schedule's own helper) and `verify_lane_evidence.py` mirrors it.
- The raw checker also enforces what the recorder guarantees. A complete capture has exactly the recorder's window
  (512 callbacks at 48000 and 96000 Hz, 588 at 44100 Hz) of 32, 64 or 128 frame callbacks; a lowercase 64-digit
  `fixture_sha256`; `fixture_frames` of at least `frames + 3`; each lane's `path_offset_frames` and `path_gain` equal to
  the recorder's (0/1, 1/-0.75, 2/0.5, 3/-0.25); every input and output sample finite in the WAV and the PCM; and every
  lane's input equal, frame for frame in float32, to `fixture[n + offset] * gain` of lane 0's input, so one lane's files
  cannot stand in for another's. `check_manifest(directory, expected_heard_lane, fixture_path)` also compares lane 0's
  input with the fixture file when that path is given, after its digest, rate and length match the manifest; with the file,
  every lane is compared over its whole window against the complete transformed fixture. Every input must carry signal (an
  all-zero input is refused) and `fixture_frames` may not exceed what the native loader's 256 MiB limit can hold (67,108,864). Each lane's `added_latency_samples` must be the integer the A2 delay contract gives at the rate (`A2_ADDED_LATENCY`, 768 at 48 kHz; a test pins it to `verify_live_host_receipt.py`), and a supplied fixture file is read as the native loader reads it: one observed size that is nonzero and at most 268,435,456 bytes, then exactly that many bytes with nothing after them; a file that grew or shrank while it was read is refused before it is hashed. Every evidence file is read the same way through `read_exact_bounded(fd, limit, role)` (observed size within the limit, at most size + 1 bytes read, length equal to the size; the error names only the role). Mach readings must be unsigned 64-bit and the timebase fraction unsigned 32-bit, and diagnostics for missing inputs name a role, never a path. Every whole-number field is checked against a native width (unsigned 64-bit unless narrower, for example the 32-bit timebase), and no error message echoes a supplied value: it names the field only. The checker reads no signed native field (host time, position), so it has no int64 check. Process and processor ids, the sample rate, block size and per-callback frames are unsigned 32-bit, and every converted Mach reading (`ticks * numer // denom`) must fit unsigned 64-bit nanoseconds. The size of a fixture is observed once (`read_exact_bounded(..., minimum=1)`); a tick key that is present must be an unsigned integer whatever it holds (only an absent key or an integer zero says no Mach clock was recorded); a Mach lane needs a positive duration; and a heard-lane argument other than the text 0, 1, 2 or 3 is a fixed message with exit 2, whatever its length.
  An invalid callback while recording (lanes not ready, a shape mismatch, a lane
  dispatch failure) is counted as missed and ends the capture at that callback, incomplete and short
  of capacity, and every armed lane window is told to take nothing from then on (a stop stamp), so no lane
  keeps recording later callbacks. Any failure makes
  it false, and `incomplete_reasons` names each cause. Nothing is patched up or
  retried.
- **`lane-evidence.json` manifest (schema `tone3000.standalone-lane-evidence.v1`).**
  Raw app-side facts, not an approval. Every file below belongs to the same captured
  window, named by `window_id` (string, `w-<process_id>-<sample_rate>-<first cycle_ns>-<last cycle_ns>`).
  Top level: `process_id` (uint), `sample_rate` (uint), `block_size` (uint),
  `fixture_sha256` (string), `fixture_frames` (uint), `callback_count` (uint),
  `window_id` (string), `heard_lane_index` (uint 0-3: the lane the device copy used),
  `launch_heard_lane_index` (uint: `--a2-heard-lane` as given, default 0),
  `observed_heard_lane_mask` (uint: bit n set when lane n's output was copied to the device during
  the window; it must equal `1 << launch_heard_lane_index`, else the capture is incomplete),
  `heard_lane_fixed` (bool true: set at launch, no runtime switching),
  `heard_output_f32le_file` and `heard_output_f32le_sha256` (strings: the heard lane's output
  payload, equal to that lane's `output_f32le_*`; this is the window's rendered output a
  producer compares with `mix_sha256`/`rendered_output_sha256`), `first_outer_index` (uint, 0), `last_outer_index` (uint,
  `callback_count - 1`), `first_cycle_ns`/`last_cycle_ns` (uint), `complete` (bool),
  `recorder_valid` (bool), `windows_aligned` (bool), `incomplete_reasons` (array of
  string), `callback_entry_file` (string) and `callback_entry_sha256` (string, of
  `callback-entry.jsonl`), and `lanes` (array of four). Each lane object:
  `index` (uint 0-3), `processor_id` (uint, positive, distinct), `process_id` (uint),
  `window_id`, `first_outer_index`, `last_outer_index`, `channels` (uint 2), `frames` (uint),
  `input_wav_file`/`input_wav_sha256`, `input_f32le_file`/`input_f32le_sha256`/
  `input_f32le_frames`/`input_f32le_channels`, the same four with `output_`, and
  `callbacks_file`/`callbacks_sha256` (`lane-N-callbacks.jsonl`, whose rows carry `lane` and
  `outer_index`). The `.f32le` file is the bare interleaved little-endian float32 payload, with no
  header, and is byte-for-byte the data chunk of the same-named `.wav`. The digests are of file
  bytes. `fixture_sha256` is the digest of the fixture file the app loaded. Every row of
  `callback-entry.jsonl` also carries `heard_lane_index`. For the 0.0.5 explicit four-processor
  Standalone release cells the heard lane is fixed at 0 (`--a2-heard-lane 0`, the launch command the
  preflight emits), and the verifier requires `rendered_output_sha256` to equal lane 0's
  `output_sha256`; a nonzero heard lane is a diagnostic mode only.
  `tools/release/verify_lane_evidence.py <evidence dir> [expected heard lane]` (or
  `check_manifest(dir, expected_heard_lane)`) re-hashes every file, checks each payload equals
  its WAV's data chunk, and that the heard lane agrees in the manifest, the pinned output and
  every entry row. Passing the lane the producer asked for is what defeats a manifest and entry
  file repinned consistently to another lane. It also requires the canonical lane-specific
  file names (`lane-N-input.wav`, `-input.f32le`, `-output.wav`, `-output.f32le`, `-callbacks.jsonl`), so one
  lane's file cannot stand in for another's, and outer indices that run `first_outer_index` to
  `last_outer_index` exactly once each, in order, in the entry file and every lane's callbacks file. It checks raw agreement only.
- **Fixture provenance is frozen at preparation.** `fixture_sha256`, `fixture_frames` and
  `fixture_path` are copied when the capture is prepared and only that copy is reported. Replacing
  the fixture after preparation retires the prepared recorder (nothing arms until it is prepared
  again), and replacing it after a capture finished, before it is taken, is refused.
- **Open gate: no real GPU delivery yet.** Every row of successful A2 GPU delivery in this
  repository's tests is synthetic. The timing, counter and continuity rules are proven against
  constructed rows and the headless CPU path only. A real four-lane GPU run has not been done, and
  nothing here is evidence of one.
- **Loading the fixture.** The file is read once into one byte buffer whose size
  was checked, that buffer is hashed, and the same buffer is decoded (stereo PCM
  16/24/32 or float32, at the device rate). A wrong pin, another rate, a
  truncated or mono file, or a file replaced between pin and load is refused.
  The release pin (`--a2-lane-fixture-sha256`) is the SHA-256 of the selected
  derived WAV, never the hash of the JSON record.
- **Fixture chain for 44.1 and 96 kHz.** The preflight pins one 48 kHz stereo
  fixture, and the capture refuses a fixture at another rate than the device.
  `tools/release/derive_live_fixture.py derive --source <pinned.wav> --out-dir <dir>
  --record <record.json>` converts the pinned file (refused unless its SHA-256 is
  the pinned one, and unless it is stereo 48 kHz) with a fixed Kaiser-windowed-sinc
  polyphase resampler (16 zero crossings each side, beta 8.6, float32 stereo WAV
  out) and writes `fixture-44100.wav`, `fixture-96000.wav` and a record with the
  original's path, SHA-256, rate and frames, the method and its parameters, and
  each derived file's SHA-256, rate and frames. The record has no clock and the
  output is byte-reproducible. `verify --record ... --out-dir ... [--source ...
  --rebuild]` refuses any file that differs from its record and, with `--rebuild`,
  any file that the method does not derive from the source. Start the app with
  the derived file and `--a2-lane-fixture-sha256 <selected WAV sha256>`, which refuses a
  different file. `lane-evidence.json` then carries `fixture_sha256` (the bytes
  the app loaded), `fixture_frames`, and per lane `path_offset_frames`,
  `path_gain` and `input_wav_sha256`/`input_f32le_sha256`, so a reviewer chains original, derived fixture
  and each lane's input. Lane input is `fixture[n + offset] * gain`.
- This is raw app-side evidence. It is not a `tone3000.live-a2-capture.v1`
  record: the host schedule (`scheduled_start_ns`, deadlines) and the
  receipt's observations are still supplied independently, and the verifier's
  checks are unchanged.

**DAW formats.** For baseline and both explicit tiers, every instance must
run A2 on the GPU. Use four independent processors in one host process for
four-instance cells. Run one host at a time.

**Standalone baseline only.** Use four copies of the app for a four-instance
cell. In each sample exactly one copy runs on the GPU, and the other three play
on the CPU and show that another app is using A2 GPU audio. Which copy holds the
GPU is not fixed, but it stays the same between the two samples of a play
window. Each instance records the `process_id` of its copy. Lite and Full use the
same four copies, and one of them is the cell's recorded app process. Take each
sample of the four copies within 10 seconds, for example with one screen
capture, and keep all four playing together for at least 30 seconds in each
play window. Listen to all four. For a one-instance baseline cell, the sole
copy runs both tiers in sequence on the GPU.

For Standalone, stop and restart audio in the app's own settings. Change no
system audio device.

### Move and undo, once per format

In one cell of each format, while audio plays on A2 Full, move the NAM block to
another place in the chain and then undo the move. Listen through both steps.
With A2 on the GPU, the status line must read `GPU audio` or `GPU selected` again
and GPU blocks must increase after the undo. With A2 on the CPU, the line must
not change. In both cases the delay the plug-in reports must be unchanged, and
there must be no wrong sound. This is a hand step:
the checker does not record or require it. Tick it in the
[release checklist](release-v0.0.4-checklist.md#live-host-receipts).

The [publication check](release-v0.0.4-checklist.md#publication-gate) reruns the
release collection and fails without it. It only reads GitHub, so it does not
stop a release by itself: promote the draft only after it passes.

## Check the receipts on the installed machine

```sh
python3 -B tools/release/verify_live_host_receipt.py \
  --installer-receipt "$APPROVED_RECEIPT" \
  --installer-receipt-sha256 "$APPROVED_RECEIPT_SHA256" \
  --manifest "$MANIFEST" --manifest-sha256 "$MANIFEST_SHA256" \
  --receipt "$RECEIPT" --receipt-sha256 "$RECEIPT_SHA256" \
  --signin-record "$SIGNIN_RECORD" --signin-record-sha256 "$SIGNIN_RECORD_SHA256"
```

For the collection, prepare a JSON list of objects with `manifest`,
`manifest_sha256`, `receipt`, `receipt_sha256`, `signin_record` and
`signin_record_sha256`. Use absolute paths for the three files. Use the same approved manifest bytes across a format's
observations and the same REAPER build in both sessions.

```sh
python3 -B tools/release/verify_live_host_receipt.py \
  --installer-receipt "$APPROVED_RECEIPT" \
  --installer-receipt-sha256 "$APPROVED_RECEIPT_SHA256" \
  --collection "$COLLECTION" --collection-sha256 "$COLLECTION_SHA256"
```

The baseline collection requires the [ten cells](#ten-tests-for-v004) of a release
with A2 on the CPU, or the 90 unique cells of a release with A2 on the GPU: five
formats, 44.1/48/96 kHz, 32/64/128 frames and one/four instances. For v0.0.5,
the baseline and both explicit A2 tier collections each cover those 90 cells.
The checker reads the host plist,
fixture, installed bundle, build record and executable. It compares them with
the pinned records. Process mapping, rendered output, playback, UI, sign-in,
fallback and A2 observations remain operator evidence. A successful check
alone establishes neither realtime support nor release readiness.

The v0.0.5 baseline collection requires the Lite and Full observations without
a callback capture or raw replay. For each explicit tier cell, retain five
independently pinned file pairs in the collection entry. Use the existing
manifest, receipt and sign-in record plus `a2_capture`, `a2_capture_sha256`,
`a2_replay` and `a2_replay_sha256`. Pin the collection after reviewing its
inputs. In single-cell mode, add these arguments to the tier and calibration
options shown below.

```sh
--a2-capture "$A2_CAPTURE" --a2-capture-sha256 "$A2_CAPTURE_SHA256" \
--a2-replay "$A2_REPLAY" --a2-replay-sha256 "$A2_REPLAY_SHA256"
```

Retain the original raw processor exports and record their independent hashes
in the receipt as `a2_raw_lane_sha256`, an ordered array with one distinct
SHA-256 per instance. Record the reviewed replay manifest hash in the receipt
as `a2_replay_sha256` too. Never derive these pins from the v1 capture. Its
initial and final GPU counters alone cannot prove delivery in each callback.

The replay manifest is a closed JSON object. Every file reference below
uses exactly `path` (absolute physical file path) and `sha256` (lowercase
hex digest of the original bytes). Keep the referenced audio and all source
observations available during publication.

| Field | Value |
| --- | --- |
| `schema` | `tone3000.live-a2-replay.v1` |
| `producer_sha256` | Release-controlled producer digest reported by tier preflight |
| `raw_lanes` | Ordered array of raw processor file references matching the receipt |
| `observed_cell`, `audio_map`, `schedule`, `source_trace` | One file reference per producer input, including the independently observed schedule source |
| `quad_evidence`, `fixture_source` | Only for four-lane Standalone. References to `lane-evidence.json` and the original pinned 48 kHz fixture |
| `fixture_record`, `fixture_derived_dir` | Only for four-lane Standalone at 44.1 or 96 kHz. Derivation record reference and absolute physical directory path |

Every file in `raw_lanes` must be named exactly `raw.json`. Preserve
`raw.failed.json`, `raw.partial.json` and `raw.json.partial` as diagnostics.
Never rename or stage a failed or partial capture as a successful one.

Staging requires a Standalone build that exports all four raw lane files,
`lane-0-raw-a2.json` through `lane-3-raw-a2.json`. If any file is missing,
stop and repeat the capture with a build that supports raw export.

Use Python 3.12 or later for staging. The macOS system Python 3.9 cannot
run this command.

For a complete four-lane Standalone export, retain the originals and copy
each `lane-N-raw-a2.json` byte for byte to a separate `lane-N/raw.json`
for N from 0 through 3. Compare each copy against its independently recorded
original SHA-256. Reference the staged paths in lane order, then pin the
replay manifest and receipt. The lane digests stay unchanged. A path change
after pinning invalidates the manifest digest.

Record the SHA-256 of the manifest and each original raw export independently.
Use absolute physical paths and a new destination outside the original export.
The current user must own both the source directory and the existing destination
parent. The source must deny group and other writes. The destination parent
must have mode `0700`. The tool checks these permissions on open descriptors.

Keep both trees under exclusive operator control through staging and replay.
macOS renames resolve names at the time of the call. The tool assumes other
processes running as the same user cannot concurrently change these trees.
It cannot guarantee protection against substitution by a same-user process.

Keep diagnostics separate. The tool scans the source once and requires exactly
26 regular, single-link files. These are `lane-evidence.json`,
`callback-entry.jsonl`, and six files per lane from 0 through 3. Each lane
has `lane-N-raw-a2.json`, `lane-N-callbacks.jsonl`, and input and output files
in both WAV and f32le format. The manifest must list the lanes in order and
reference the canonical filenames. The tool checks each original raw file
and the manifest by descriptor, verifies the supplied digests and decodes
the JSON strictly. For the other 21 files it checks inventory and identity
only. Receipt replay verifies their contents.

```sh
python3 -B tools/release/stage_a2_raw_lanes.py \
  --source "$QUAD_EXPORT" --destination "$STAGED_LANES" \
  --manifest-sha256 "$QUAD_MANIFEST_SHA256" \
  --raw-sha256 "$LANE_0_SHA256" "$LANE_1_SHA256" "$LANE_2_SHA256" "$LANE_3_SHA256"
```

Keep the printed digest and private `staging.json` report with the operator
records. The report pairs the source and copy SHA-256 values after reading
back all four copies. **Staging does not qualify a capture.** It makes no
judgment about recorder completeness, callback validity or timing. Intake
never accepts the report as evidence. The staged set must still pass receipt
replay with the original lane evidence, independently pinned host schedule,
dispatch trace, installer and fixture chain.

The tool builds the entire set in a hidden directory on the destination
volume, syncs and verifies it, then publishes it with one exclusive
directory rename and syncs the parent. It reopens the published name relative
to the destination parent and compares the device and inode with the retained
transaction directory. A mismatch fails without printing a success digest.
Use the set only after exit zero and a matching printed report digest.

On failure before publication, cleanup uses retained directory descriptors
to remove only entries created by this attempt whose identities still match.
It removes the hidden directory only if its identity still matches and it is
empty. Quarantine any remaining or unexpected output.

If the tool creates a hidden `.stage-*` directory but cannot open it, it
cannot verify the directory’s identity for cleanup. It leaves the directory
in place, publishes nothing and exits nonzero with the fixed message
`refused: invalid or unavailable quad staging evidence`. After the command
exits, the operator may use `rmdir` on that specific directory only after
confirming it belongs to this attempt and is empty. Leave any unidentified
directory untouched.

An interruption before the rename can also leave a hidden directory with
partial copies. After the rename the complete set may be visible even if
the parent sync or exit failed. Quarantine interrupted output and retry
with a new destination.

Keep `quad_evidence` pointed at the original manifest, reference the four
copies in `raw_lanes` and run full receipt replay before qualification.

Preflight checks the producer and its sibling fixture reader against their
reviewed SHA-256 digests. Keep both in the same release tools directory.
All retained files must be regular, single-link files. Use absolute physical
paths without symbolic links or parent traversal for replay and nested audio.
The verifier bounds each read before parsing. The replay and quad manifests
and derivation record allow 64 KiB each. Each raw lane or quad JSONL file
allows 2 MiB. Other JSON inputs allow 4 MiB each. PCM has the exact stereo
window size, with 44 extra bytes for WAV headers. The original fixture allows
4 MiB and each derived fixture allows 16 MiB.

Use the recorder's exact filenames for four-instance Standalone evidence.
Keep `callback-entry.jsonl`, `lane-N-callbacks.jsonl` and each lane's
`lane-N-input` and `lane-N-output` files with both `.wav` and `.f32le` suffixes.
Use integer sample rates in the lane callback rows. Duplicate JSON keys and
blank JSONL rows invalidate the evidence. Rig generation and initial GPU
delivery must be positive. The final GPU count must be below 2^63.

The raw lane checker permits diagnostic files up to 64 MiB each and can
check a recording with no Mach clock. Neither allowance applies to release
intake. A diagnostic pass cannot qualify a capture that lacks Mach timing
or exceeds the tighter per-input limits above.

Four-instance Standalone intake checks steady time and Mach ticks independently.
Outer callbacks may touch, as may adjacent lanes inside the same callback.
Intervals must remain ordered and contained on both clocks. Raw diagnostics
can report a lane with equal entry and exit ticks. Release intake refuses that
lane because it has no measurable Mach duration. Record unsigned 64-bit
timestamps and positive unsigned 32-bit Mach timebase components. Compute
nanoseconds by integer division after multiplication and require the result
to fit in an unsigned 64-bit integer.

Receipt intake checks the producer source against its reviewed digest and
replays the original observations. The SHA-256 of the exact regenerated
`tone3000.live-a2-capture.v1` bytes must equal the independent capture pin.
A producer refusal, missing input, reused raw lane or changed byte fails the
cell. The single-cell and collection results include the raw, replay, producer
and capture digests. Publication repeats collection intake.

The installer receipt pins the calibration receipt and timing manifest.
The verifier checks those bytes, every installed calibration resource and
the linked timing table in all five executables before accepting either
tier. A name match alone is insufficient.

```sh
python3 -B tools/release/verify_live_host_receipt.py \
  --installer-receipt "$APPROVED_RECEIPT" \
  --installer-receipt-sha256 "$APPROVED_RECEIPT_SHA256" \
  --collection "$A2_LITE_COLLECTION" \
  --collection-sha256 "$A2_LITE_COLLECTION_SHA256" \
  --a2-calibration-receipt "$A2_CALIBRATION_RECEIPT" \
  --a2-calibration-provider-build "$A2_PROVIDER_BUILD" \
  --a2-timing-manifest "$A2_TIMING_MANIFEST" \
  --release-version 0.0.5 --a2-tier A2Lite

python3 -B tools/release/verify_live_host_receipt.py \
  --installer-receipt "$APPROVED_RECEIPT" \
  --installer-receipt-sha256 "$APPROVED_RECEIPT_SHA256" \
  --collection "$A2_FULL_COLLECTION" \
  --collection-sha256 "$A2_FULL_COLLECTION_SHA256" \
  --a2-calibration-receipt "$A2_CALIBRATION_RECEIPT" \
  --a2-calibration-provider-build "$A2_PROVIDER_BUILD" \
  --a2-timing-manifest "$A2_TIMING_MANIFEST" \
  --release-version 0.0.5 --a2-tier A2Full
```

Each A2 collection must contain exactly the same 90 format, rate, block and
instance cells. Every receipt is checked through the ordinary host and binary
verification first, then must name its requested tier and exact installer-pair
record, report live host evidence, and show uninterrupted GPU audio with a
positive block count, zero fallback and the full latency suffix. A prepared
manifest, an A1 binding, a CPU path, a fallback path or contradictory GPU
fields cannot satisfy this check. Each command verifies one tier. Neither
command authorizes publication.
