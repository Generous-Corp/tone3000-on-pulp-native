# Host-only evidence

The hosted workflow must run on GitHub's public `ubuntu-24.04` and `windows-2025` x64 runners. This lane cannot prove either platform's compiler, SDK loader, CLAP/VST3 module loading, or Windows DLL behavior. It also cannot prove the macOS arm64 reference was reproduced on another CPU. The workflow records the peak difference without using it as a gate. Build success, rig-state restore, finite audio, and non-silent audio remain gates.

The `ci/reference-arm64.hex` fixture was rendered on macOS arm64 from the pinned NAM and IR fixtures with the processor-only renderer. Refresh it only from a macOS arm64 host and record the renderer and SDK revisions with the change.

## Host browser check

Run this only on a real host with the approved browser environment. Do not run it in this lane.

```sh
python3 tools/run_browser_acceptance.py --platform native --workflow .github/workflows/native-portability.yml
```

## Lane lessons applied

- Used the current Pulp release asset and published SHA-256 instead of an unpinned SDK download.
- Kept the workflow on hosted x64 runners with read-only repository permissions and no secrets.
- Reused the existing rig-state checker and parity checker, and kept the cross-CPU residual informational.
- Avoided browser, GUI, standalone, and app launches in this lane.
- Kept the local build commands under `~/bin/leased-build` and used the processor-only entry point for macOS validation.
- Kept the generated reference compact so the PR does not ship a large binary artifact.
