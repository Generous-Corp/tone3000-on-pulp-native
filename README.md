# TONE3000 on Pulp

Native development preview of TONE3000 with a serial NAM and cabinet or reverb chain. Pulp supplies the plugin and audio contracts. Vellum supplies the editor. The original release, revision, and release notes are recorded in [upstream-source.json](upstream-source.json) and displayed in the plugin’s About panel.

## Build on macOS arm64

Use the [Pulp v1.301.0 macOS arm64 SDK](https://github.com/Generous-Corp/pulp/releases/tag/v1.301.0), which includes Vellum. Verify the archive against the published checksum and set `PULP_SDK` to its extracted directory. Set `PULP_SOURCE` to a Pulp checkout for the governed build wrapper.

```sh
cmake -S native -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$PULP_SDK"
"$PULP_SOURCE/tools/ci/governed-build.sh" cmake --build build
```

The default macOS build produces Standalone, AUv2, VST3, and CLAP. The preview starts on CPU. Enable **GPU NAM** for an eligible WaveNet model in a 48 kHz session. **Audio Stats** shows delivered blocks, CPU fallback, and added latency. Each active GPU NAM stage adds 384 samples at 48 kHz. Unsupported models and hosts continue on CPU. Cabinet and reverb IRs run on CPU.

Select a NAM or IR with **Previous** and **Next**. **Move Earlier** and **Move Later** change its position in the serial chain and preserve its settings. The resulting order is saved in native presets and host sessions. **Active** bypasses the selected block while keeping its settings and assets. **Stereo IR** selects stereo playback or the left impulse response for both channels.

## Catalog

Open **Catalog** for the public Trending feed. Configure with `-DT3K_CATALOG_CLIENT_ID=<public client ID>` to enable device sign-in, search, and direct NAM and cabinet downloads. Use **Append** to add an asset to the end of the current rig. Loaded assets are embedded in saved sessions and native presets. The account token stays in editor memory.

## Presets

For an upstream preset with a supported serial NAM and IR chain, run `python3 tools/inspect_upstream_preset.py input.t3kpreset --output output.tonepreset`. The converter embeds the active assets and reports unsupported routing, effects, and parameters. Open the resulting file with **Open Preset**.

## Performance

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
