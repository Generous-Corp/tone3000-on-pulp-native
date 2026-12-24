# Android status

This is the current qualification boundary for the TONE3000 native audio
engine on Android arm64-v8a. The processor-only target is the only Android
build surface here. The editor and app remain unbuilt because Pulp and Vellum
do not publish an Android SDK for this checkout.

| Requirement | Status | Evidence |
| --- | --- | --- |
| Pulp source build for Android arm64-v8a | works | Pulp main configured and built with NDK 30.0.14904198, API 26, UI off, GPU off, tests off and examples off. The Pulp static targets built successfully. |
| Pulp install prefix | works | `cmake --install` completed with exit status 0 after building the generated `SheenBidi` and `pulp-runtime-pins` prerequisites. The prefix contains the Android static libraries and headers used by the source consumer. |
| TONE3000 processor-only configure | works | CMake configured `native` with `T3K_PROCESSOR_ONLY=ON`, the Pulp source checkout, and the arm64-v8a Android toolchain. |
| `tone3000-check-rig-state` arm64 binary | works | The governed build completed with exit status 0. `file` reports `ELF 64-bit LSB pie executable, ARM aarch64`. |
| Editor, app and Vellum | missing | No Android editor or app target is configured in this change. No Android Vellum SDK is available. |
| Emulator or device test | unrun | The processor build and link do not need an emulator or device. A host with an Android device would install the containing app, load the native library, then run the check-rig-state fixture command through that app's native test entry point. |

## Processor-only commands

`PULP_SOURCE` is a Pulp checkout beside this repository. `NDK` is the pinned
Android NDK directory. `WORK` is an empty build directory. `PREFIX` is the
Pulp install prefix inside `WORK`.

```sh
cmake -S "$PULP_SOURCE" -B "$WORK/pulp" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-26 \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX" \
  -DPULP_ANDROID_UI_OFF=ON -DPULP_ANDROID_UI=OFF \
  -DPULP_ENABLE_GPU=OFF -DPULP_BUILD_TESTS=OFF -DPULP_BUILD_EXAMPLES=OFF \
  -DPULP_USE_CCACHE=OFF
~/bin/leased-build -- cmake --build "$WORK/pulp" --target pulp-format-core pulp-gpu-audio
~/bin/leased-build -- cmake --build "$WORK/pulp" --target SheenBidi pulp-runtime-pins
~/bin/leased-build -- cmake --install "$WORK/pulp" --prefix "$PREFIX"

cmake -S native -B "$WORK/tone3000" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-26 \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$PREFIX" \
  -DT3K_PULP_SOURCE_DIR="$PULP_SOURCE" -DT3K_PROCESSOR_ONLY=ON
~/bin/leased-build -- cmake --build "$WORK/tone3000" --target tone3000-check-rig-state
file "$WORK/tone3000/tone3000-check-rig-state"
```
