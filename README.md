# TONE3000 on Pulp

Native development preview of TONE3000 with a serial NAM and cabinet or reverb chain. Pulp supplies the plugin and audio contracts. Vellum supplies the editor. The original release, revision, and release notes are recorded in [upstream-source.json](upstream-source.json) and displayed in the plugin’s About panel.

## Build on macOS arm64

These examples are for local development only. Check the
[held SDK list](tools/release/README.md) before choosing a build input.
For v0.0.4, use only the SDK approved in the
[official SDK release contract](tools/release/README.md#release-validation).
All provenance and shipping checks must pass.

Use the [Pulp v1.321.0 macOS arm64 SDK](https://github.com/Generous-Corp/pulp/releases/tag/v1.321.0), which includes Vellum v0.2.13. Verify the archive against the published checksum and set `PULP_SDK` to its extracted directory. Set `PULP_SOURCE` to a Pulp checkout for the governed build wrapper.

```sh
cmake -S native -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$PULP_SDK"
"$PULP_SOURCE/tools/ci/governed-build.sh" cmake --build build
```

The default macOS build produces Standalone, AUv2, VST3, and CLAP.
New instances start on **CPU**. All five macOS release formats include
GPU audio support. Select **GPU** in the editor footer for an eligible
48 kHz A1 WaveNet model at a host rate of 44.1, 48 or 96 kHz.
Existing projects keep their saved choice. Older projects without a saved
GPU preference stay on CPU.

One active GPU stage adds 353, 384 or 768 samples at those rates,
respectively, in addition to any sample rate conversion. The footer reports
the added delay and explains when a model runs on CPU. A2 Lite and Full,
cabinets and reverb IRs use the CPU. A GPU preference alone does not
establish GPU delivery.

### Restoring catalog sign-in on macOS

The account menu shows **Settings** immediately. It checks for a saved account
without reading the token or prompting for Keychain access. The open menu adds
**Logout** for a saved account, even offline, or **Login** if none is saved.
Opening the catalog restores the saved session and can prompt for Keychain
access. Logging out clears the saved grant and stops restoration.

### Build and install with AAX

For local AAX development, use the [Pulp v1.321.0 macOS arm64 SDK](https://github.com/Generous-Corp/pulp/releases/tag/v1.321.0).
Set `PULP_SDK` to that SDK and `AAX_SDK_DIR` to your separately obtained Avid
AAX SDK. Use a fresh build directory to keep these settings separate from an
earlier build.

```sh
cmake -S native -B build-aax-release -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$PULP_SDK" -DPULP_ENABLE_AAX=ON -DT3K_AAX_PREVIEW=ON \
  -DPULP_AAX_SDK_DIR="$AAX_SDK_DIR" -DT3K_REQUIRE_CATALOG_SIGN_IN=ON \
  -DT3K_CATALOG_CLIENT_ID="$T3K_CATALOG_CLIENT_ID"
"$PULP_SOURCE/tools/ci/governed-build.sh" cmake --build build-aax-release \
  --target Tone3000Native_AU Tone3000Native_VST3 Tone3000Native_CLAP \
  Tone3000Native_AAX Tone3000Native_Standalone
```

Set `T3K_CATALOG_CLIENT_ID` to the registered public OAuth client ID before
configuring a distribution build. For a local build with public Trending only,
omit both catalog options.

### Install a published macOS release

For [v0.0.4 on Apple silicon](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/tag/v0.0.4),
download [TONE3000-0.0.4.pkg](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/download/v0.0.4/TONE3000-0.0.4.pkg)
and [its checksum](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/download/v0.0.4/TONE3000-0.0.4.pkg.sha256)
to the same folder. Run `shasum -a 256 -c TONE3000-0.0.4.pkg.sha256` there.
The installer SHA-256 is `b3621b8f67873eb8407c5ae2ed6b4aabba7a09a2590efd3f1b9805bf59a977ae`.

The notarized installer includes the standalone app, AUv2, VST3, CLAP and a
PACE-signed AAX without Fusion copy protection. The release notes report a
Logic check. Live REAPER and Pro Tools checks remain unverified. In v0.0.4,
choose **Sign In** once after a restart to restore a saved session. A2 runs
on CPU. GPU audio is optional for eligible A1 models.

For a fresh install, quit your DAWs and remove any installed bundles named
**TONE3000 Native Preview** from Applications and the AU, VST3, CLAP, and AAX
plugin folders. System-wide locations can require administrator approval.
Run the signed and notarized combined installer, then reopen the DAW and rescan
if needed. See [AAX signing and host verification](docs/aax-copy-protection.md).

The v1.302.0 Intel SDK builds the processor, and the x86_64 test runner passed under Rosetta 2. The macOS universal package needs an x86_64 Vellum SDK with the native editor bridge. The released Pulp SDKs for Windows x64 and ARM64 and Linux x64 and AArch64 also lack that bridge. Full editor delivery on those platforms needs a released Vellum editor SDK and native build, host, and package qualification. [Linux and Windows SDK release work](https://github.com/Generous-Corp/vellum/issues/1228)

Select a signal-chain tile to open its block controls. The power button bypasses the selected block and preserves its settings and assets. For a Catalog block, click the model name to search its captures or use the arrows to switch models.

## Catalog

Click an empty signal-chain slot to browse the public Trending feed. Configure with `-DT3K_CATALOG_CLIENT_ID=<public client ID>` to enable device sign-in, search, and direct NAM and IR downloads. Selecting a tone downloads its first compatible capture and adds it to the chain. Use the empty slot’s **Load File** menu for a local NAM or WAV. Loaded assets are embedded in saved sessions and native presets.

## Presets

The editor browses saved user presets from its per-user preset folder. The header arrows step through the list and wrap at either end. **New rig** clears the chain and restores the audio controls to their defaults while retaining the CPU/GPU choice.

To convert a supported upstream preset, run `python3 tools/inspect_upstream_preset.py input.t3kpreset --output output.tonepreset`, then use **Open Preset**. The converter embeds active assets and reports unsupported routing, effects and parameters. All nine upstream v0.0.14 factory presets convert. The repeatable audio comparison covers eight. Dumble Spread uses independent Wobble modulation, so its unmodified renders can differ even on the same build.

Newly converted stereo branches take the left input before the head, as in the original. This affects Dual Orange Merge, Stereo Crunch Verb and Stereo Fuzz. Previously saved rigs keep their stereo downmix. To use the updated routing, convert the upstream preset to a new file. See the [factory benchmark](docs/benchmarks.md) for historical replay.

## Performance

The signed v0.0.4 candidate used **28.8% less render CPU** than upstream
v0.0.14 in the median of three one-instance A2 preset comparisons where
both builds matched audio and met every deadline. Callback p95 fell 32.4%.
Only two of those presets also passed with four serial instances. Their
median reductions were 24.8% for render CPU and 15.9% for callback p95.
These short VST3 tests ran at 48 kHz and 128 frames on a busy M5 Max.
Four instances of Ampeg Bass Drive missed deadlines in both attempts.
See the
[results, exclusions and repeatable test](docs/benchmarks.md#2026-12-30-signed-v004-candidate-against-upstream-v0014).

### Historical preview measurements

A local VST3 build from upstream v0.0.14 source and this port's CPU mode ran in the same offline Pulp v1.301.0 host on an Apple M5 Ultra. Each run used the same A2 Lite model, mono IR and stereo input at 48 kHz with 128-frame callbacks. Each result is the median of twelve runs per build after warmup. Process CPU and resident memory include the host and plugin threads.

| Input IR | Build | Median callback | p95 callback | Process CPU | RSS |
| --- | --- | ---: | ---: | ---: | ---: |
| 44.1 kHz, 0.08 s cabinet | Upstream | 16.77 µs | 18.02 µs | 31.87 ms | 63.58 MiB |
| 44.1 kHz, 0.08 s cabinet | Port | 8.62 µs | 9.58 µs | 16.52 ms | 24.21 MiB |
| 44.1 kHz, 1.17 s reverb | Upstream | 15.62 µs | 82.02 µs | 49.47 ms | 101.35 MiB |
| 44.1 kHz, 1.17 s reverb | Port | 8.42 µs | 24.98 µs | 18.14 ms | 27.10 MiB |

The peak sample difference between the two builds was −115.47 dBFS for the cabinet and −101.19 dBFS for the reverb. The preview supports serial NAM and IR chains. Live authenticated catalog verification, upstream routing, and preset compatibility are still in development.

The released v0.0.14 VST3 and installed preview 2 also ran in the same offline host, using a serial NAM and 48 kHz cabinet preset with the gate off. The host rendered five seconds of stereo audio at 48 kHz using 128-frame callbacks. Each build ran twelve times in fresh processes, alternating in ABBA order after a 500 ms settle and 1,024 silent preroll blocks. The paired audio difference peaked at −113.72 dBFS.

| Measured median | Released upstream | Preview 2 (CPU) |
| --- | ---: | ---: |
| Median callback | 15.23 µs | 8.25 µs |
| p95 callback | 17.10 µs | 9.38 µs |
| Process CPU during render | 29.33 ms | 15.98 ms |
| Resident memory after render | 62.81 MiB | 26.14 MiB |
| Bundle load | 11.89 ms | 4.07 ms |
| Synchronous state-restore call | 5.90 ms | 2.80 ms |

Bundle load and synchronous restore timings exclude asynchronous loading and editor startup. These results apply to the tested input. A separate input through the same serial fixture missed the −95 dBFS parity criterion at −93.54 dBFS in the gate-off state.

A separate paced WaveNet test compared the port's CPU and GPU modes at 48 kHz in 127-frame callbacks. GPU mode delivered 1,873 blocks with zero fallback and added 384 samples (8 ms). This fixture used more process CPU (697.27 vs. 313.64 ms) and resident memory (42.34 vs. 19.50 MiB) in GPU mode. The GPU path keeps a CPU model advancing so it can supply latency-aligned output if a GPU deadline is missed.

The `tone3000-render-model` build target accepts a `.tonepreset` or NAM as input and supports `--vst3`, `--metrics`, `--block`, `--pace on`, and `--gpu on` for reproducing these workload classes.

## Licenses and provenance

This source snapshot contains the pinned build inputs. [SOURCE-PROVENANCE.json](SOURCE-PROVENANCE.json) records the origins and revisions. The [product license](LICENSE) and the source dependency licenses apply. The desktop bundles also carry notices under their Resources directories.
