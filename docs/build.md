# Build LIZARD

Run these commands from the repository root in a Bash shell unless a step changes
directories. Use the same revision for both ends of a transfer. Generated assets and
the native libraries that load them must also come from the same revision.

| Target | What to build |
| --- | --- |
| [Web](#web) | WebAssembly modules, optionally the WebGPU decoder assets, then the static site |
| [Android](#android) | WebAssembly tables, GPU assets, then the APK |
| [Desktop](#desktop) | WebAssembly tables, GPU assets, FFmpeg, the native library, then the Compose app |
| [Library only](../liblizard/README.md#build) | A CMake preset for your target |

## Common tools

The app builds use Node.js 22, CMake 3.22 or newer, a C++17 toolchain, and
[Emscripten](https://emscripten.org/). CI uses emsdk 6.0.9. The media build also uses
standard Unix build tools, `curl`, and `tar`. The first build downloads and verifies
the [FFmpeg sources](../liblizard/ffmpeg/README.md).

The native apps use Gradle with JDK 17. Desktop packaging uses a separate JetBrains
Runtime 25 toolchain, which Gradle can download. The packaged app includes its runtime.

### Build the WebAssembly modules

Activate your emsdk environment. These examples assume it is installed at `$HOME/emsdk`.

```sh
source "$HOME/emsdk/emsdk_env.sh"
liblizard/build.sh
```

The script writes the codec, threaded engine, and media reader to
`liblizard/bindings/wasm/dist/`. It also produces the format tables in `liblizard/build/`.
The generator reads these tables when it builds the GPU assets for the native apps.

### Generate GPU assets

Run this step for Android and desktop. On the web it enables GPU reception and lets you
regenerate the sender shaders after editing Slang.

```sh
lizard-android/build.sh tools
lizard-android/build.sh gen
```

The script lives under Android because the apps share a generator. It runs on the build
host and needs no phone or GPU. The `tools` step installs a checksum-verified build of
Slang 2026.22 under `liblizard/.tools/` on Linux x86-64 or Apple Silicon. On other hosts,
supply the same `slangc` version on `PATH`.

The full run writes `liblizard/out/` and updates the web sender's generated
[WGSL module](../liblizard/gpu/send_wgsl.mjs). If you only need the web **decoder**
and already have the pinned compiler, use `LIZ_GEN=web lizard-android/build.sh gen`.
That writes `liblizard/out/web/tree.tar` and skips the native and sender shader builds.

## Web

After [building the modules](#build-the-webassembly-modules), start the development server.

```sh
node lizard-web/server.mjs
```

Open [the local app](http://localhost:8080/lizard-web/index.html). For a phone, use the
HTTPS address the server prints. The server uses OpenSSL to create a self-signed certificate.
`RIG_HTTP` and `RIG_HTTPS` override ports 8080 and 8443. The development server exposes
the repository to devices on your network, so use it on a trusted network.

The sender uses the checked-in WebGPU shader module. For WebGPU **reception**, generate
the decoder assets before starting the server or packaging the app. The receiver can use
the CPU when the GPU assets are absent or the device fails its startup test.

### Package the static site

```sh
liblizard/build.sh app
```

Serve the contents of `lizard-web/app/` over HTTPS. The generated `_headers` file lists
the policies needed for cross-origin isolation. If your host ignores that file, configure
these response headers for the pages and workers so the threaded engine can share memory.

```http
Cross-Origin-Opener-Policy: same-origin
Cross-Origin-Embedder-Policy: require-corp
```

### Check the web app

The browser tests use `google-chrome` on `PATH`. Run them separately so the tests do not
compete for GPU time. `APP=1` selects the packaged site. Without it, the sender check
uses the source pages and also exercises the worker directly.

```sh
node lizard-web/check_refresh.mjs
node lizard-web/check_send.mjs
ENC=gpu node lizard-web/check_send.mjs
APP=1 ENC=gpu node lizard-web/check_send.mjs
node lizard-web/check_app.mjs
```

The [web workflow](../.github/workflows/web.yml) checks that the site builds from a
clean checkout. It skips decoder asset generation. To test WebGPU reception, include
the [GPU assets](#generate-gpu-assets) in your local build.

## Android

Start with the [WebAssembly modules](#build-the-webassembly-modules) and
[GPU assets](#generate-gpu-assets). Install Android SDK platform 36, the Android build
tools, NDK 27.1.12297006, and CMake 3.22.1. Set `ANDROID_HOME` to the SDK directory.
Gradle can also read `sdk.dir` from `lizard-android/local.properties`. The shell scripts
use `ANDROID_NDK_HOME` or look for the NDK under the SDK directory.

```sh
lizard-android/build.sh apk
```

The script builds FFmpeg for Arm64 if needed, then runs `assembleDebug`. The APK is
`lizard-android/app/build/outputs/apk/debug/app-debug.apk`. It targets Arm64 devices on
Android 10 or later.

To install on a connected test device with USB debugging authorized, use

```sh
adb devices
adb install -r lizard-android/app/build/outputs/apk/debug/app-debug.apk
```

An in-place update requires the installed app and the APK to use the same signing key.
The [Android workflow](../.github/workflows/android.yml) shows how release builds package
the native libraries, shaders, and notices.

## Desktop

Build the [WebAssembly modules](#build-the-webassembly-modules) and
[GPU assets](#generate-gpu-assets) first. The desktop build includes the
[shared UI](../lizard-ui/) as a Gradle project. Gradle resolves the Android plugin
for the shared project, but the desktop build needs no Android SDK.

CMake needs JNI headers. Set `JAVA_HOME` to a JDK if it cannot find them.
Build FFmpeg **before configuring CMake** to include image and video input.

### Linux

Install the X11, XRandR, and zlib development headers. MJPEG webcams use
`libturbojpeg.so.0` at runtime. NASM enables FFmpeg's x86 assembly. Debian packaging
also needs `dpkg-deb` and `fakeroot`.

```sh
liblizard/ffmpeg/build.sh linux
cmake -S lizard-desktop/native -B lizard-desktop/build/native -DCMAKE_BUILD_TYPE=Release
cmake --build lizard-desktop/build/native --target lizard_desktop cam_check lizard_receive
cd lizard-desktop
./gradlew run
```

Run `./gradlew packageDeb` from `lizard-desktop/` for a Debian package, or
`./gradlew createDistributable` for an unpacked application.

### Windows x64

The desktop workflow cross-compiles the native library on Linux with the POSIX-thread
MinGW-w64 compilers. The following commands assume `JAVA_HOME` points to the build JDK.

```sh
liblizard/ffmpeg/build.sh windows
cmake -S lizard-desktop/native -B lizard-desktop/build/win \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/liblizard/cmake/mingw-w64.cmake" \
  -DLIZ_JDK_INCLUDE="$JAVA_HOME/include"
cmake --build lizard-desktop/build/win --target lizard_desktop
```

On Windows, place `lizard_desktop.dll` under `lizard-desktop/build/native/` and copy
the GPU tree, FFmpeg DLLs, and camera dependencies to the paths used by the
[desktop workflow](../.github/workflows/desktop.yml). Run `gradlew.bat packageMsi`
from `lizard-desktop`. The presenter requires a Vulkan driver.

When editing the native code, avoid C++ `thread_local` objects with destructors on this
MinGW target. Their teardown has caused heap corruption at thread exit. Check the DLL
for `__cxa_thread_atexit` with `x86_64-w64-mingw32-nm`.

### macOS on Apple Silicon

Use macOS 13.3 or later and the Xcode command-line tools. The native library links
Metal. The app compiles the generated Metal Shading Language sources at runtime.

```sh
liblizard/ffmpeg/build.sh macos
cmake -S lizard-desktop/native -B lizard-desktop/build/native -DCMAKE_BUILD_TYPE=Release
cmake --build lizard-desktop/build/native --target lizard_desktop cam_check lizard_receive
cd lizard-desktop
./gradlew packageDmg
```

For the complete Windows and macOS packages, follow the platform jobs in the
[desktop workflow](../.github/workflows/desktop.yml). They also stage libusb, Aravis,
and the Windows USB driver helper.

### Check the receiver without a camera

On Linux, run the simulated camera checks from the repository root. An empty
`LIZ_V4L2_NODES` keeps the checks from probing the machine's cameras.

```sh
LIZ_V4L2_NODES= lizard-desktop/build/native/cam_check all
```

For a real device, `lizard-desktop/build/native/lizard_receive list` prints camera IDs.
The [recording guide](using-lizard.md#inspect-the-frames) shows how to replay and unpack
a capture without a window.

## Where to look next

- [Library presets and tests](../liblizard/README.md#build)
- [GPU variants and startup checks](../liblizard/gpu/README.md)
- [Media dependencies](../liblizard/ffmpeg/README.md)

The public checkout includes the code, model weights, and portable tests. Some source
comments refer to local recordings, training scripts, or lab notes under `research/`,
`scripts/`, or `archive/`. Those directories are outside the published repository.
