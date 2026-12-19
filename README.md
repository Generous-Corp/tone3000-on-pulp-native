# TONE3000 on Pulp

Native development preview of TONE3000 with a serial NAM and cabinet or reverb chain. Pulp supplies the plugin and audio contracts. Vellum supplies the editor. The original release, revision, and release notes are recorded in [upstream-source.json](upstream-source.json) and displayed in the plugin’s About panel.

## Build on macOS arm64

Use the [Pulp v1.301.0 macOS arm64 SDK](https://github.com/Generous-Corp/pulp/releases/tag/v1.301.0), which includes Vellum. Verify the archive against the published checksum and set `PULP_SDK` to its extracted directory. Set `PULP_SOURCE` to a Pulp checkout for the governed build wrapper.

```sh
cmake -S native -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$PULP_SDK"
"$PULP_SOURCE/tools/ci/governed-build.sh" cmake --build build
```

The default macOS build produces Standalone, AUv2, VST3, and CLAP. The preview starts on CPU. Enable **GPU audio** for an eligible WaveNet model in a 48 kHz session. **Audio Stats** shows delivered blocks, CPU fallback, and added latency. Each active GPU NAM stage adds 384 samples at 48 kHz. Unsupported models and hosts continue on CPU.

This source snapshot contains the pinned build inputs. [SOURCE-PROVENANCE.json](SOURCE-PROVENANCE.json) records the origins and revisions. The [product license](LICENSE) and the source dependency licenses apply. The desktop bundles also carry notices under their Resources directories.
