# TONE3000 screen and interaction parity

Upstream is [TONE3000 v0.0.14](https://github.com/tone-3000/tone3000-plugin/tree/v0.0.14).
The port capture is from `d2b1884ea56f5de73a3a282d61a20a322e48235d`. The inventory below uses
all 126 named upstream testbed states. All 126 upstream captures exist. The
baseline run produced 10 equal-size pairs. The Settings and inline model
picker runs added three pairs. The loaded mono chain, hot meters and stretched
mono chain runs added three more. The signed-out account menu and the branch-and-merge fixture add one pair each,
leaving 108 states without matching port captures. All 18 pairs have pixel differences. Differences include renderer and fixture differences and
require review by control. No row has enough evidence to sign off as 1:1.

The pair paths below are relative to the checkout. The files are local build
artifacts. Each pair places upstream on the left and the Vellum port on the right.
The raw counts are in `report.json` and the port fixture checks are in
`interaction.log`, both under `build-parity-latest/screen-parity-d2b1884`.
The later Catalog fixes have local fixture evidence in
`catalog-change-interactions.log` and `catalog-fixture-rig.log` in the same directory.

The account fixture uses `--account <reference fixture images>` to open the menu
through the header button. The `--settings` capture also clicks the Settings
row, verifies that the menu closes and the row dispatches the Settings action,
then renders the Settings view. The harness uses fixture callbacks. Hosted
navigation and live sign-in still need their own checks.

For the account menu, run the Pulp region comparison at `--size 1024x614`
with `--regions native/tools/account-menu-parity-regions.json`. The Settings
gear now uses a rounded six-lobe outline. Reference ink coverage increased
from 46.2% to 96.7%, clearing the 90% coverage floor. The region's combined
similarity score remains below the default threshold.

The Pulp v1.305.1 and Vellum 0.2.8 offscreen repeat rebuilt all 17
paired captures. All 17 had matching dimensions and visual differences.
The block options, gallery, preset and account menus, model navigation,
EQ, and Settings interaction checks passed on that build. The latest
pairs and action logs are under `build-sdk-1.305.1/editor-actions`.

The native offscreen Pulp editor host also opened the Pulp v1.305.1
AUv2 and VST3 bundles and clicked through the account menu to Settings
while audio rendered. The Settings captures were byte-identical across
formats. Both captures grew from 2048 × 1228 to 2560 × 1720 at 2× backing
scale. Each editor reopened twice, and both host state checks passed
with zero audio render errors. This run did not use a Catalog client or
a third-party DAW. Logs, action script and captures are under
`build-sdk-1.305.1/native-editor`.

The signed AUv2 and VST3 from `f6cfc1edd6d39c73aaa24be3dc02e34325752528`
produced byte-identical Settings captures at 1024 × 614 and 1280 × 860
logical pixels with 2× backing scale. The released upstream AU probe's
account and Settings clicks left the main screen visible, so that run
cannot qualify either upstream screen. The
[local Settings comparison](../build-sdk-1.305.1/exact-f6cfc1e/signed-settings-au/settings-fixture-ab.png)
uses the pinned upstream testbed frame on the left and the signed port
AU on the right. The port lacks Show Info Bar and places Show Pitch Shift
below the model controls. Both items affect what is visible before scrolling.

The later port added Show Info Bar and matched the visible Settings row
order and spacing. The offscreen AU
probe opened Settings and recorded the synthetic Escape event, but the
main header did not return. The installed Pulp editor's host-offered key
route accepts Space only, so a hosted keyboard parity test must exercise
the native key route and verify the resulting screen and focus.

Run `tone3000-capture-main --check-editor-settings-escape` to test how the
editor handles a key offered through Vellum. Only the first plain Escape
press closes visible Settings. The test covers two editors, the About
screen, the X button, transport, musical typing, arrows and modified keys.
Live AU delivery remains unverified. Vellum 0.2.13 forwards plain keys to
the DAW unless the editor claims keyboard focus. Settings leaves that focus
with the host so Space and Return remain available for transport.

## Branch-and-merge fixture

The `main-stereo-branch-merge` pair uses the pinned upstream testbed's
Vox, Marshall, Roland, and Neve artwork, in the same lanes. The port capture
uses the gallery's normal tile layout and clips. Reproduce the candidate with
`tone3000-capture-main <capture.png> --routed <reference fixture images>`.
The local side-by-side image is
[upstream and Vellum](../build-sdk-1.305.1/main-stereo-branch-merge-ab.png).

The images are both 2048 × 1228. The loaded tile rectangles and routing
rail endpoints align. 535,002 of 2,514,944 pixels differ across the full
screen. The port still lacks the stereo mode selector, per-lane pan and
solo rail, input selector, and Align controls shown in this reference.
This baseline predates the lane and Align controls. The updated routed
fixture captures pan, link, swap, Solo, polarity, and the basic Align
control. In the [updated local pair](../build-sdk-1.305.1/main-stereo-routing-controls-ab.png),
540,721 of 2,514,944 pixels differ. The
gallery action probe exercises lane swap, Solo, polarity, and Align.
The stereo mode and input selectors still need coverage, and native
host interaction requires a separate pass.

## Hosted model and state restore

The notarized Apple Silicon package built from
`6050f4ca1d914638990e53d230eace556ddf9b6d` passed 24 hosted checks. Eight
checksum-matched NAM fixtures covered LSTM, WaveNet A1 and A2, slimmable
models, and conditioned WaveNet. Each rig used the same 2.665 s stereo
reverb WAV at 44.1 kHz (`5318f54e0aa436e226837249877e6f8d5ae765f4caaa5a6c3a09ff5030ac3f10`).
AUv2, VST3, and CLAP each rendered identical samples after restoring state
into a fresh instance. The checks used `tone3000-check-rig-state` against
the signed bundles extracted from the package and loaded the assets from disk.

## How to verify a state

1. Use the upstream scenario as the reference. Pin the revision, logical size, scale,
   wrapper and seeded state. For network-backed screens, replay the same response
   and artwork in both builds so content does not shift during comparison.
2. Drive both builds through the real entry point with the same click, tap, key,
   scroll or load. Assert the resulting state. Capture before and after for
   controls that change appearance, even when the full screen barely changes.
3. Attach the equal-size pair and compare named regions for the affected controls.
   Record missing controls, extra controls, layout differences and any unverified
   behavior in the matching row. Keep port-specific GPU controls as the documented
   feature exception.
4. Run a separate live service pass. Assert the result shape and interaction outcome
   even when results or artwork change. Verify authentication, selection, progress,
   cancellation, file delivery, loading, audible playback, and state restore.
   A prior port attempt reached model enumeration and received HTTP 403 from the
   file host. A subsequent signed-in manual Native Preview test loaded
   “MRSH JT100 I Crunch BAL3 CAB2” from “Marshall JTM-100 Black Flag 1967 -
   Crunch.” The owner supplied a screenshot showing the loaded A2 block. The
   exact preview revision, audible playback, state restore, and a matched
   signed-in run of the official app remain unverified. Recorded replay
   separately exercises delivery, real DSP, state restore, cancellation, and
   denial.


The notarized Pulp v1.305.1 Catalog-enabled tester's AU bundle opened
live Trending results in the offscreen native host. The first NAM card
opened the in-editor sign-in screen. Both runs restored state and
reported zero audio render errors. These checks cover the signed-out
entry path. Live browser approval, NAM download, and IR append remain
open for this build. The next signed tester also loaded Cabinet IR cards
when the Cabinet chip was clicked and returned to the unfiltered results
when clicked again. It hid pagination while signed out. The native host
recorded zero render errors. The local frames and script are under
`build-sdk-1.305.1/catalog-tester-e55b6c36/catalog-filter`.

The newer notarized feature tester repeated that signed-out sequence
in the native offscreen AU host after the Spread and Pitch changes.
Trending loaded live results, the Cabinet chip changed the result list,
clearing it restored Trending, and selecting a tone opened device sign-in.
The host restored all 27 parameters with zero render errors. The receipts
are under `build-sdk-1.305.1/feature-tester-4f844939/catalog-au`.

Catalog screens in both products are native controls backed by TONE3000 API
responses. On desktop, sign-in and external links use the system browser.
Upstream iOS uses the system-provided authentication sheet for sign-in.

Generate a comparison report and image pairs from the two capture directories.

```sh
python3 native/tools/compare-editor-captures.py "$SCENARIOS" "$UPSTREAM_CAPTURES" "$PORT_CAPTURES" \
  --side-by-side "$PARITY_PAIRS" > "$PARITY_REPORT"
```

The command exits 1 when raw pixels differ or a capture is missing. Keep its
JSON and the action logs together. Repeat on the exact release build, including
native host checks for AU and VST3. Use a test host away from the desktop for
AUv3 validation and check extension crash reports in addition to the validator.


## Main editor and block detail

Load local models and IRs. Open and close each detail, toggle bypass, and verify the audio changes. Change EQ, select another model, and compare state and rendered audio. Repeat with mono, stereo, branch and merge routes, active meters, tuner modes and resizing.

| Upstream state | Visual comparison | Functional evidence | Pair |
| --- | --- | --- | --- |
| Signal chain - mono (`main-mono`) | Different | Partial. All three seeded tiles dispatch the expected block selection. | [A/B](../build-sdk-1.305.1/editor-actions/pairs/main-mono.png) |
| Signal chain - hot meters (clip latched) (`main-meters-hot`) | Different | Partial. Seeded clipping state, tile hit tests, and clip-clear click with a before/after capture. | [A/B](../build-sdk-1.305.1/editor-actions/pairs/main-meters-hot.png) |
| Signal chain - empty (`main-empty`) | Different | Partial. Insert hit test and live Trending entry | [A/B](../build-sdk-1.305.1/editor-actions/pairs/main-empty.png) |
| Block detail card (`main-detail`) | Port capture missing | Unverified | — |
| Block detail card, local file (`main-detail-local`) | Different | Partial. Bypass click and changed power state | [A/B](../build-sdk-1.305.1/editor-actions/pairs/main-detail-local.png) |
| Block detail card, local file matched to its TONE3000 tone (`main-detail-local-matched`) | Port capture missing | Unverified | — |
| Signal chain - mono, stretched column (`main-mono-stretched`) | Different | Partial. 160-pixel vertical stretch and three tile hit tests. | [A/B](../build-sdk-1.305.1/editor-actions/pairs/main-mono-stretched.png) |
| Block detail card, stretched column (`main-detail-stretched`) | Port capture missing | Unverified | — |
| Block detail - info view (`main-detail-info`) | Port capture missing | Unverified | — |
| Block detail - info view, signed out (`main-detail-info-signed-out`) | Different | Partial. Info, sign-in action and scrolling fixture | [A/B](../build-sdk-1.305.1/editor-actions/pairs/main-detail-info-signed-out.png) |
| Block EQ - slider view (`main-detail-eq-sliders`) | Different | Partial. EQ open, enable and control edits | [A/B](../build-sdk-1.305.1/editor-actions/pairs/main-detail-eq-sliders.png) |
| Block EQ - curve view (`main-detail-eq-curve`) | Different | Partial. Band drag, Q and filter type edits | [A/B](../build-sdk-1.305.1/editor-actions/pairs/main-detail-eq-curve.png) |
| Block detail - model picker open (`main-detail-model-select`) | Different. Inline list matches the upstream placement and shows the current model. | Partial. Fixture opens from model name and selects a row. Model neighbor, page wrap and tally restore checks pass. | [A/B](../build-sdk-1.305.1/editor-actions/pairs/main-detail-model-select.png) |
| Block detail - model picker searched (`main-detail-model-search`) | Different. The same query displays the same first five results. | Partial. Fixture types the query, moves the highlight through the scroll boundary, and checks Enter selection, Escape dismissal and focus return. Live sign-in and DAW selection remain open. | [A/B](../build-sdk-1.305.1/editor-actions/pairs/main-detail-model-search.png) |
| Signal chain - stereo, independent lanes (`main-stereo`) | Port capture missing | Unverified | — |
| Signal chain - stereo, branched (`main-stereo-branched`) | Port capture missing | Unverified | — |
| Signal chain - stereo, merged (`main-stereo-merged`) | Port capture missing | Unverified | — |
| Signal chain - stereo, merged into an amp (`main-stereo-merged-amp`) | Port capture missing | Unverified | — |
| Signal chain - stereo, branched and merged (`main-stereo-branch-merge`) | Different. Loaded tile positions and rails align. | Partial. Offscreen tile and merge selection passed. | [A/B](../build-sdk-1.305.1/main-stereo-branch-merge-ab.png) |
| Signal chain - stereo, routing menu (`main-stereo-routing-menu`) | Port capture missing | Unverified | — |
| Tuner - no signal (`main-tuner-idle`) | Different | Partial. Port renderer fixture and local tuner audio checks | [A/B](../build-sdk-1.305.1/editor-actions/pairs/main-tuner-idle.png) |
| Tuner - in tune (`main-tuner-intune`) | Different | Partial. Port renderer fixture and local tuner audio checks | [A/B](../build-sdk-1.305.1/editor-actions/pairs/main-tuner-intune.png) |
| Tuner - flat (`main-tuner-flat`) | Different | Partial. Port renderer fixture and local tuner audio checks | [A/B](../build-sdk-1.305.1/editor-actions/pairs/main-tuner-flat.png) |
| Tuner - sharp (`main-tuner-sharp`) | Different | Partial. Port renderer fixture and local tuner audio checks | [A/B](../build-sdk-1.305.1/editor-actions/pairs/main-tuner-sharp.png) |
| Tuner - accidental (`main-tuner-accidental`) | Different | Partial. Port renderer fixture and local tuner audio checks | [A/B](../build-sdk-1.305.1/editor-actions/pairs/main-tuner-accidental.png) |


For the loaded mono scenarios, pass the pinned reference's fixture image
directory to `tone3000-capture-main` with `--mono`, `--mono-hot`, or
`--mono-stretched`. The capture reads those images from disk and uses
the same tile layout and hit targets as the editor. Use `--mono-hot-cleared`
to click the lit input indicator and assert it is hidden and no longer
hit-testable. Compared with `--mono-hot`, the cleared capture changes
only the 12 by 12 pixel LED region at 2×. The three equal-size
pairs show the active preset name in white and the remaining differences
in gallery artwork rendering, meters, stereo routing, and the Spread
control. The undo and redo header actions now expose chain history, and
the offscreen harness checks that only the available action can run.
The rig test checks reorder, coalesced gain edits, asset removal, redo
invalidation, and history reset on project restore. The fixture exercises tile selection callbacks.
Live DSP, host resizing and a matched account session need separate runs.


## Loading, transfers and sign-in

Drive the real controls through loading, success, failure, cancel and retry. Verify that cancelling keeps the previous rig and leaves no partial model. After success, verify the downloaded asset, its destination or cache policy, the active block, audible output and saved-state restore. Check browser handoff, return, expired codes and offline behavior.

The recorded-response host test at `6392330a6774ca5151c9fe9fe5a6200b4bb6fb34`
resolves the first compatible model and replays file delivery and redirects
for A2 NAM and WAV IR bytes. Both loaded and recalled rigs render identically
to direct local-file loads. It also checks a denied response and cancellation
after a successful response. The fixture does not authenticate, contact the
file service, or exercise the native progress UI. Run with
`tone3000-check-rig-state --replay-catalog-download <file.nam> <cabinet.wav>`.
See `build-parity-latest/catalog-replay-proof/replay.log` and
`long-ir-replay.log`, which includes the 7.64-second upstream factory IR.

| Upstream state | Visual comparison | Functional evidence | Pair |
| --- | --- | --- | --- |
| Block downloading (gallery) (`load-tile-loading`) | Port capture missing | Unverified | — |
| Block downloading (detail card) (`load-detail-loading`) | Port capture missing | Unverified | — |
| Block download failed (detail card) (`load-detail-failed`) | Port capture missing | Unverified | — |
| Offline modal (`load-offline-modal`) | Port capture missing | Unverified | — |
| Offline with cached models (`load-offline-cached`) | Port capture missing | Unverified | — |
| Sign in - waiting on the browser (`load-oauth-leaving`) | Port capture missing | Unverified | — |
| Sign in - browser could not be opened (`load-oauth-browser-failed`) | Port capture missing | Unverified | — |
| Sign in - AUv3: the device page, the app as the other way in (`load-oauth-app-device`) | Port capture missing | Unverified | — |
| Sign in - AUv3: code expired (`load-oauth-app-device-expired`) | Port capture missing | Unverified | — |
| Sign in - link copied (`load-oauth-copied`) | Port capture missing | Unverified | — |
| Sign in - phone: getting a code (`load-oauth-device-requesting`) | Port capture missing | Unverified | — |
| Sign in - phone: scan or type the code (`load-oauth-device`) | Port capture missing | Unverified | — |
| Sign in - phone: code expired (`load-oauth-device-expired`) | Port capture missing | Unverified | — |
| OAuth - returning from TONE3000 (`load-oauth-returning`) | Port capture missing | Unverified | — |
| Sign in - failed (`load-oauth-error`) | Port capture missing | Unverified | — |
| Update available (`load-update-notice`) | Port capture missing | Unverified | — |


## Host and device banners

Change the audio device, permissions or stream configuration that triggers each banner. Verify the action, dismissal and recovery on the matching platform and wrapper.

| Upstream state | Visual comparison | Functional evidence | Pair |
| --- | --- | --- | --- |
| Banner - microphone access denied (`banner-mic-denied`) | Port capture missing | Unverified | — |
| Banner - no audio input (`banner-no-input`) | Port capture missing | Unverified | — |
| Banner - device disconnected (`banner-disconnected`) | Port capture missing | Unverified | — |
| Banner - no audio output (`banner-no-output`) | Port capture missing | Unverified | — |
| Banner - input muted (by the user) (`banner-input-muted`) | Port capture missing | Unverified | — |
| Banner - input muted to prevent feedback (`banner-feedback-muted`) | Port capture missing | Unverified | — |
| Banner - feedback risk (`banner-feedback-risk`) | Port capture missing | Unverified | — |
| Banner - ASIO available (Windows) (`banner-asio`) | Port capture missing | Unverified | — |
| Banner - large buffer latency (`banner-buffer`) | Port capture missing | Unverified | — |
| Banner - not running at 48 kHz (`banner-rate`) | Port capture missing | Unverified | — |


## Catalog and model picker

Replay recorded results and click through chips, search, sort, scrolling, tone cards, model selection and return. Cover empty, error and loading states. Separately verify the live service through authentication, model selection and download.

| Upstream state | Visual comparison | Functional evidence | Pair |
| --- | --- | --- | --- |
| Tone browser - search (signed in) (`browser-search`) | Port capture missing | Unverified | — |
| Toast - over the tone browser (`browser-toast`) | Port capture missing | Unverified | — |
| Tone browser - clearing a chip closes its open menu (`browser-sort-cleared`) | Port capture missing | Unverified | — |
| Tone browser - window at 1.3x, the body holds 1x (`browser-zoom-wide`) | Port capture missing | Unverified | — |
| Tone browser - window at 1.6x, three columns (`browser-zoom-three-up`) | Port capture missing | Unverified | — |
| Tone browser - window at 1.6x, a filter menu (`browser-zoom-menu`) | Port capture missing | Unverified | — |
| Tone browser - signed out: trending preview (`browser-signed-out`) | Port capture missing | Partial. Live Trending results in the standalone | — |
| Tone browser - signed out: gear chip (`browser-signed-out-gear`) | Port capture missing | Unverified | — |
| Tone browser - signed out: no trending tones of a type (`browser-signed-out-empty`) | Port capture missing | Unverified | — |
| Tone browser - signed out: the CTA under the list (`browser-signed-out-footer`) | Port capture missing | Unverified | — |
| Tone browser - signed out: a card clicked (`browser-signed-out-card`) | Port capture missing | Unverified | — |
| Tone browser - signed out: signing in (`browser-signed-out-signing-in`) | Port capture missing | Unverified | — |
| Tone browser - signed out: signed in from the CTA (`browser-signed-out-signed-in`) | Port capture missing | Unverified | — |
| Tone browser - signed out: loading (`browser-signed-out-loading`) | Port capture missing | Unverified | — |
| Tone browser - signed out: trending failed (`browser-signed-out-error`) | Port capture missing | Unverified | — |
| Tone browser - loading (`browser-loading`) | Port capture missing | Unverified | — |
| Tone browser - nothing found (`browser-empty`) | Port capture missing | Unverified | — |
| Tone browser - search failed (`browser-error`) | Port capture missing | Unverified | — |
| Tone browser - loading a picked tone (`browser-picking`) | Port capture missing | Partial. Picking UI fixtures and recorded NAM/IR delivery, load and restore. Live unverified | — |
| Tone browser - results scrolled under the filter row (`browser-scrolled`) | Port capture missing | Unverified | — |
| Tone browser - search text (`browser-search-typed`) | Port capture missing | Unverified | — |
| Tone browser - gear chip (`browser-gear`) | Port capture missing | Unverified | — |
| Tone browser - verified creators (`browser-verified`) | Port capture missing | Unverified | — |
| Tone browser - Profile menu (`browser-profile-menu`) | Port capture missing | Unverified | — |
| Tone browser - Recently used (`browser-profile-recent`) | Port capture missing | Unverified | — |
| Tone browser - Search within a profile (`browser-profile-search`) | Port capture missing | Unverified | — |
| Tone browser - empty profile stream (`browser-profile-empty`) | Port capture missing | Unverified | — |
| Tone browser - more filters (`browser-filters-expanded`) | Port capture missing | Unverified | — |
| Tone browser - Sort menu (`browser-sort-menu`) | Port capture missing | Unverified | — |
| Tone browser - Format: IR (`browser-format-ir`) | Port capture missing | Unverified | — |
| Tone browser - Tags menu (`browser-tags-menu`) | Port capture missing | Unverified | — |
| Tone browser - tags picked (`browser-tags-picked`) | Port capture missing | Unverified | — |
| Tone browser - Sort set (`browser-sort-newest`) | Port capture missing | Unverified | — |
| Tone browser - Calibrated parked under IR gear (`browser-calibrated-ir`) | Port capture missing | Unverified | — |
| Tone browser - Format menu (`browser-format-menu`) | Port capture missing | Unverified | — |
| Tone browser - Creators menu (`browser-creators-menu`) | Port capture missing | Unverified | — |
| Tone browser - back where it was left (`browser-return`) | Port capture missing | Unverified | — |
| Tone browser - filters set, collapsed (`browser-filters-active-collapsed`) | Port capture missing | Unverified | — |
| Tone browser - search by audio (`browser-audio-modal`) | Port capture missing | Unverified | — |
| Tone browser - audio clip ready (`browser-audio-ready`) | Port capture missing | Unverified | — |
| Tone browser - audio file refused (`browser-audio-file-error`) | Port capture missing | Unverified | — |
| Tone browser - audio search listening (`browser-audio-searching`) | Port capture missing | Unverified | — |
| Tone browser - audio search could not listen (`browser-audio-search-error`) | Port capture missing | Unverified | — |
| Tone browser - audio results (`browser-audio-results`) | Port capture missing | Unverified | — |
| Tone browser - audio results, filters open (`browser-audio-filters`) | Port capture missing | Unverified | — |
| Tone browser - audio results loading (`browser-audio-loading`) | Port capture missing | Unverified | — |
| Tone browser - audio search failed (`browser-audio-failed`) | Port capture missing | Unverified | — |
| Tone browser - audio search, no matches (`browser-audio-empty`) | Port capture missing | Unverified | — |


## Settings

Open Settings through the account menu. Exercise Plugin Settings and standalone System Settings. Check every applicable option against the original, including its default, whether it applies immediately, and whether it survives reopen or restart.

Pulp’s released editor contract can open a separate Audio/MIDI settings
window. It does not provide audio-device enumeration, hardware setting
readback, or mutations to the editor. The inline System Settings tab needs
a host-owned device interface for those operations.

The Settings pair is from `88b04a8e2d004369eb1d4c1e7064d07569b9dbd6`.
Offscreen tests exercise **Show Gate**, both **NAM A2 Size** choices, the
per-block display preferences, and the revealed A2 and normalization
actions. The interaction also checks that a bypassed block ignores the
normalization control. The real A2 fixture verifies that existing blocks,
saved presets and host state retain their tier and normalization values.
With normalization on, the fast and serial render paths agree within
the test tolerance. Both differ from the normalization-off result.

Regenerate the Settings capture with `tone3000-capture-main settings-plugin.png
--settings`. The comparison report, block detail capture and interaction
log are in `build-parity-latest/block-options-proof`. The port now uses a
Vellum scroll view for the Settings page, matching the upstream viewport
behavior. A shortened offscreen viewport can scroll to and activate the
version and licenses control. Expanding it restores the unscrolled layout,
and the default-size capture is pixel-identical to the previous port capture.
The notarized CLAP payload separately passed overflow → Settings → close
in the offscreen host. The standalone System Settings and missing Settings
sections remain open.

| Upstream state | Visual comparison | Functional evidence | Pair |
| --- | --- | --- | --- |
| Plugin Settings (in a DAW) (`settings-plugin`) | Different | Partial. Gate, A2 and per-block display preferences, version action and close | [A/B](../build-sdk-1.305.1/editor-actions/pairs/settings-plugin.png) |
| Plugin Settings - Advanced (`settings-advanced`) | Port capture missing | Unverified | — |
| MIDI Mapping - empty (`settings-midi-empty`) | Port capture missing | Unverified | — |
| MIDI Mapping - mappings + learn armed (`settings-midi-learning`) | Port capture missing | Unverified | — |
| MIDI Mapping - choosing a control (`settings-midi-picker`) | Port capture missing | Unverified | — |
| Presets (`settings-presets`) | Port capture missing | Unverified | — |
| Account (`settings-account`) | Port capture missing | Unverified | — |
| System Settings (standalone) (`settings-system`) | Port capture missing | Unverified | — |
| System Settings - mic access denied (`settings-system-mic-denied`) | Port capture missing | Unverified | — |
| System Settings - feedback risk (`settings-system-feedback-risk`) | Port capture missing | Unverified | — |
| System Settings - input muted to prevent feedback (`settings-system-input-muted`) | Port capture missing | Unverified | — |
| System Settings - sample rate warning (`settings-system-rate96`) | Port capture missing | Unverified | — |


## Menus, popovers and controls

Open each menu or deck with its actual trigger. Verify selection, dismissal, keyboard navigation and the effect on the rig or saved preferences.

| Upstream state | Visual comparison | Functional evidence | Pair |
| --- | --- | --- | --- |
| Account menu - signed out (`chrome-account-signed-out`) | Different | Partial. Offscreen click opens the menu over the three-tile rig. Settings dispatch passes in the same harness. Login and hosted routing need verification. | [A/B](../build-sdk-1.305.1/editor-actions/pairs/chrome-account-signed-out.png) |
| Account menu - signed in (`chrome-account-signed-in`) | Port capture missing | Unverified | — |
| Preset save popover (`chrome-preset-save`) | Port capture missing | Unverified | — |
| Preset browser (`chrome-preset-browse`) | Port capture missing | Unverified | — |
| Toast - Preset Saved (`chrome-toast-saved`) | Port capture missing | Unverified | — |
| Spread enabled (mono) (`chrome-spread-on`) | Different | Partial. Faceplate enable, Offset, power, Balance, and independent output meters. An offscreen AU drag changed the Balance parameter. | [A/B](../build-sdk-1.305.1/spread-balance/chrome-spread-on-ab.png) |
| Gate advanced deck (`chrome-gate-deck`) | Port capture missing | Unverified | — |
| Pitch advanced deck (`chrome-pitch-deck`) | Different | Partial. Offscreen hit testing verified the Pitch anchor, deck, and Buffer control. Settings persisted Show Pitch Shift, and the AU latency property followed power and buffer changes in the native host. | [A/B](../build-sdk-1.305.1/pitch-editor/chrome-pitch-deck-ab.png) |
| Spread advanced deck (`chrome-spread-deck`) | Different | Partial. Hosted right-click opened the deck and Wobble changed the parameter. The AU restored its state with zero parameter differences or audio render errors. Pre-chain placement remains pending. | [A/B](../build-sdk-1.305.1/spread-balance/chrome-spread-deck-ab.png) |
| Align advanced deck (advert state) (`chrome-align-deck`) | Port capture missing | Unverified | — |
| Auto-balance listening (`chrome-auto-balance`) | Port capture missing | Unverified | — |
| Input mode menu (`chrome-input-mode`) | Port capture missing | Unverified | — |
| Dual mono (`chrome-dual-mono`) | Port capture missing | Unverified | — |
| Tile context menu (`chrome-tile-menu`) | Port capture missing | Unverified | — |
| Hint bar hidden (`chrome-hints-off`) | Port capture missing | Unverified | — |
