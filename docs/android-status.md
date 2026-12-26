# Android status

This is the current qualification boundary for the TONE3000 native audio
engine on Android arm64-v8a. The processor-only target is the only Android
build surface here. The editor and app remain unbuilt because Pulp and Vellum
do not publish an Android SDK for this checkout.

| Requirement | Status | Evidence |
| --- | --- | --- |
| Pulp for Android arm64-v8a | builds from source | Pulp publishes no Android SDK archive, so the port adds a Pulp checkout as a subdirectory with its UI, GPU, tests and examples off. |
| TONE3000 processor-only configure | builds | CMake configured `native` with `T3K_PROCESSOR_ONLY=ON`, the Pulp source checkout, and the arm64-v8a Android toolchain. |
| `tone3000-check-rig-state` arm64 binary | builds, not run | `file` reports `ELF 64-bit LSB pie executable, ARM aarch64`. |
| Editor, app and Vellum | missing | No Android editor or app target is configured in this change. No Android Vellum SDK is available. |
| Emulator or device test | unrun | The processor build and link do not need an emulator or device. A host with an Android device would install the containing app, load the native library, then run the check-rig-state fixture command through that app's native test entry point. |

## Processor-only commands

`PULP_SOURCE` is a Pulp checkout, `NDK` the Android NDK that Pulp pins and
`WORK` an empty directory.

```sh
cmake -S native -B "$WORK/tone3000" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-26 \
  -DCMAKE_BUILD_TYPE=Release -DT3K_PROCESSOR_ONLY=ON \
  -DT3K_PULP_SOURCE_DIR="$PULP_SOURCE" \
  -DPULP_ANDROID_UI_OFF=ON -DPULP_ANDROID_UI=OFF -DPULP_ENABLE_GPU=OFF \
  -DPULP_BUILD_TESTS=OFF -DPULP_BUILD_EXAMPLES=OFF
cmake --build "$WORK/tone3000" --target tone3000-check-rig-state
file "$WORK/tone3000/tone3000-check-rig-state"
```
