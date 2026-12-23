# Android on-device preparation kit

The kit lets the portable APK generate its ARM64 runner from an extracted
SCUS-97472 ISO. It includes the PS2 source generator, Clang and LLD, CPython
for the existing XFF analysis scripts, link inputs for API 28, and the
ROM-free runtime as PIC archives. It uses app-private storage for captures,
C++ files, object files and the resulting game library.

## Build

Use Android NDK 28.2.13676358, CMake 3.31.6, Ninja, Python 3.10 or newer and
the ARM64 FFmpeg prefix built by [build_ffmpeg.sh](../build_ffmpeg.sh).
Run from the repository root with your paths.

```sh
cmake -S PS2Recomp -B /work/sotc-kit-build -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=/sdk/ndk/28.2.13676358/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-28 -DANDROID_STL=c++_static \
  -DCMAKE_BUILD_TYPE=Release -DPS2X_BUILD_ANDROID_KIT=ON \
  -DPS2X_ENABLE_FFMPEG=ON -DPS2X_ANDROID_FFMPEG_ROOT=/work/ffmpeg \
  -DPS2X_ENABLE_AGRESSIVE_LOGS=OFF -DPS2X_ENABLE_IOP_RPC_TRACE=OFF \
  -DPS2X_ENABLE_DEBUG_UI=OFF
cmake --build /work/sotc-kit-build --target sotc_android_kit --parallel 2
python3 tools/android/stage_on_device_kit.py \
  --ndk /sdk/ndk/28.2.13676358 --runtime-stage /work/sotc-kit-build/android-kit/stage \
  --downloads /work/sotc-kit-downloads --output /work/sotc-apk-kit

cd PS2Recomp/android
./gradlew assembleDebug -PsotcPortable=true -PsotcOnDeviceKit=/work/sotc-apk-kit
python3 ../../tools/android/verify_on_device_apk.py app/build/outputs/apk/debug/app-debug.apk
```

The staging script verifies the tool downloads against pinned SHA-256
digests and checks the packaged ARM64 ELF files for Android PIE or shared
library format and 16 KiB load segment alignment. The linked libraries
and headers come from the pinned NDK and the runtime build. The APK
includes the notices under `assets/licenses/`. The APK verification checks
the native library allowlist and checks the embedded kit for unexpected files.

## Preparation

The APK installer extracts the tools into Android's read-only native library
directory. For the verified SCUS-97472 files, CPython applies the XFF
relocations locally and verifies the resulting inputs against the reference
captures. The APK carries only the layout and verification hashes. The
recompiler generates GAMECORE in one pass. If the static input checks fail,
the launcher builds intermediate runners and captures the modules with the
game's loader. The process marks the linked library read-only and checks that
it loads before recording its SHA-256 and publishing it.

Preparation checks free memory before starting another compiler in parallel.
The limit depends on CPU and available memory. Five or six workers require at
least eight cores, 7 GiB of usable RAM and 1.5 GiB above Android's low-memory
threshold. Five require 2.25 GiB available and six require 2.5 GiB available.
A batch can always run alone, and unusually large batches run in isolation.
Retrying can reuse completed objects. When a relink is needed, a saved object
plan skips source planning if the compiler, headers, recipe and generated
files still match. Each object still passes its SHA-256 check before linking.
The kit carries only the headers that game code reaches, so an update that
changes the renderer, the menus or another part of the prebuilt runtime links
again without compiling the game.
An older preparation can reuse its objects while creating the plan on its
first relink. Subsequent launches reuse the verified runner for the installed
kit. Keep the launcher on screen
during initial preparation. Debug diagnostics are in
`files/on-device/<kit-id>/work/static-o1/` and `work/o1/` under the kit directory.
The fallback captures use separate temporary memory cards. Gameplay uses
`files/memcards`.

The existing private play-bundle build remains available without the kit.
The on-device kit and the legacy player both target the SCUS-97472 game code.
