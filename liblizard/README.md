# liblizard

liblizard turns bytes into pictures and camera frames back into verified files.
Use the [C API](include/lizard.h) from a native application, the [Kotlin binding](bindings/kotlin/)
on the JVM or Android, or the [WebAssembly binding](bindings/wasm/) in JavaScript.

If you want to run the apps, start with the [project README](../README.md).
For the bytes on the wire, see the [format guide](../docs/format.md).

## Choose an entry point

| What your application already has | What to use |
| --- | --- |
| A display size and a target frame rate | `liz_pick` and `liz_geometry_of` choose a format and give its pixel dimensions. |
| A file and a place to show frames | `liz_sender` prepares a sequence of frames on background threads. |
| A camera managed by LIZARD | `liz_session` handles capture, decoding, storage, and delivery. |
| Your own source of camera frames | `liz_receiver` processes the frames on CPU workers or the GPU. |
| Your own event loop and pixel buffers | `liz_encoder_paint` and `liz_decode` handle one frame at a time on the CPU. |
| Your own frame codec or a packet transport | `liz_tx` produces packets. `liz_rx` consumes verified packets and checks file integrity. |

The low-level codec is stateless between pictures. The **transfer** keeps track of
which packets have arrived and which chunks are complete. Reuse the transfer across
frames, even if the picture format changes.

## Try a transfer in memory

After building the [WebAssembly modules](#webassembly), run this example as an ES module
from `liblizard/`. It sends a short text file through the actual pixel encoder and decoder.
No camera, GPU, or server is required.

```js
import { init, Sender, Receiver } from "./bindings/wasm/index.mjs"

await init()
const bytes = new TextEncoder().encode("Hello from LIZARD")
const tx = new Sender({ name: "hello.txt", bytes }, { blocks: 30 })
const rx = new Receiver()

try {
  for (let i = 0; i < 10 && !rx.file; ++i) {
    rx.push(tx.frame())
  }
  const file = rx.file
  if (!file) throw new Error("No complete file after ten frames")
  console.log(file.name, new TextDecoder().decode(file.bytes))
} finally {
  rx.free()
  tx.free()
}
```

The output is `hello.txt Hello from LIZARD`. In a real receiver, pass an `ImageData`
object or a pixel buffer and dimensions to `push`. Keep feeding frames until `file` is
available or the user cancels. The ten-frame limit belongs to this example.

### Understand the units

The API field `blocks` in a **format** is the version number, from 1 to 96.
Each step adds 16 sub-channels. For example, `blocks: 30` selects 480 sub-channels.
With the default rate profile that gives **73 packets** in a single square.
Use `geometry.frameBlocks` or `liz_geometry_of` for buffer sizing.

| Unit | Meaning |
| --- | --- |
| Ring | Border size. API values 0, 1, and 2 select 64, 128, and 256 cells. The default is 128. |
| Code | One square. A frame may hold one square or two side by side. |
| Block | One 376-byte packet, including its 12-byte header. The frame codec adds and checks the CRC. |
| Source block | One independently recoverable file chunk, normally 64 MiB. |
| Symbol | The 364-byte payload from a source or repair packet. |

Use `liz_blocks_for` for a default packet count and `liz_tiers_for` for the count
and space per coding tier. `liz_tiers_share` takes requested shares in thousandths
and finds whole packet counts that fill the frame. `liz_tiers_default` returns the defaults.
For a custom sender, `liz_refresh_places` maps tier delays onto packet positions and
`liz_refresh_held` tells you which positions to repeat.

## Build

Run each example from `liblizard/`. The [CMake presets](CMakePresets.json) require
CMake 3.22 or later and use `build-native/<preset>/` for build output. For app
builds, including the GPU asset generator, see [Build LIZARD](../docs/build.md).

### Linux

```sh
cmake --preset linux
cmake --build --preset linux
ctest --preset linux
```

This builds the shared library, tests, and command-line tools. To install under a
local prefix, run `cmake --install build-native/linux --prefix "$PWD/build/install"`.

CMake checks for these optional inputs at **configure time**. If you add one later,
run `cmake --preset linux` again and rebuild.

| Input | What it enables |
| --- | --- |
| Node.js and the [WebAssembly build](#webassembly) | The `pick_table` comparison with the web sender |
| [Generated GPU assets](../docs/build.md#generate-gpu-assets) in `out/` | GPU kernels and model weights under `share/lizard` on installation |
| [FFmpeg headers](ffmpeg/README.md) under `build/ffmpeg/linux/` | Still images and videos as receiver input |

### Other native presets

Use the same configure and build commands with the desired preset name.

| Preset | Result and prerequisites |
| --- | --- |
| `linux-asan` | AddressSanitizer and UndefinedBehaviorSanitizer checks for the codec and transfer. Run `ctest --preset linux-asan`. |
| `jvm` | JNI support for the Kotlin binding. Point `JAVA_HOME` at a JDK. |
| `windows` | `lizard.dll` cross-compiled from Linux with POSIX-thread MinGW-w64. |
| `android-arm64` | Arm64 native library. Use `ANDROID_NDK_HOME` or NDK 27.1.12297006 under `ANDROID_HOME/ndk/`. |

For macOS, use the [desktop CMake build](../docs/build.md#macos-on-apple-silicon).
The library has no dedicated macOS preset.

### WebAssembly

Activate emsdk first. The first command builds everything the web app uses.
The second adds the portable fallback for consumers of the JavaScript package.

```sh
./build.sh
./build.sh mvp
cd bindings/wasm
npm test
npm run test:mvp
```

| Module in `bindings/wasm/dist/` | Role |
| --- | --- |
| `lizard.mjs` | SIMD codec and transfer with WebAssembly exception handling |
| `lizard-mvp.mjs` | Scalar WebAssembly 1.0 fallback with JavaScript exceptions |
| `lizard-mt.mjs` | Web app engine with workers, shared memory, browser storage, and WebGPU integration |
| `lizard-media.mjs` | [Image and video reader](ffmpeg/README.md#webassembly) loaded by the web receiver |

Each module has a corresponding `.wasm` file. The npm package ships the first two.
`init()` chooses SIMD when the runtime supports both SIMD and WebAssembly exceptions.
Pass `init(options, { build: "mvp" })` or `init(options, { build: "simd" })` to select
one explicitly. `hasSimd()` tests only SIMD.

The `wasm` and `wasm-mvp` CMake presets build the individual library modules.
`./build.sh` also generates the web app's format tables and `build/ob.mjs`, which
the picker tests use. `./build.sh mt` rebuilds the threaded engine alone.

The web app uses the SIMD and threaded builds. Its workers share a WebAssembly heap
and use WasmFS with the origin private file system (OPFS) for storage.
[Cross-origin isolation](../docs/build.md#package-the-static-site) is required.
The [receiver worker](../lizard-web/engine-worker.mjs) starts on CPU threads and
can switch to WebGPU after testing the device. The [sender worker](../lizard-web/send-worker.mjs)
reads selected files on demand and prepares their Wirehair rows.

### Kotlin

```sh
cmake --preset jvm
cmake --build --preset jvm
cd bindings/kotlin
./gradlew :lizard:test
./gradlew :lizard-android:assembleRelease
```

The last command builds the Android AAR. It needs the SDK, NDK 27.1.12297006,
CMake 3.22.1, and the generated GPU tree. Set `ANDROID_HOME` or put `sdk.dir` in
`bindings/kotlin/local.properties`. Use `-PlizardVariants=f32-sg,f32` to select
a subset of the decoder variants.

The standalone JVM binding packages Linux x86-64 natives. The desktop app also
compiles the Kotlin sources and registers `dev.lizard.Session` in its own JNI library.
The apps share [Kotlin utilities](kotlin/) for format selection, tar archives,
and receiver statistics.

## Runtime behavior

### Transfer and verification

To drive a sender yourself, create a transfer with `liz_tx_new`, `liz_tx_new_path`,
or `liz_tx_new_read`. Call `liz_tx_next` for the number of **fresh** packets in
each frame. Keep the previous packets for held positions. Set a deterministic
schedule with `liz_tx_seed` before the first frame if you need repeatable tests.

On receive, use `liz_layout_rects` to split a capture into one or two square regions.
Pass only verified packets to `liz_rx_frame`. Use `liz_rx_progress` to display
progress and `liz_rx_data` for a completed in-memory file. A directory-backed store
can retain unfinished transfers.

Wirehair V3 reconstructs each chunk on the CPU. Workers hash the recovered bytes
immediately, then combine the saved BLAKE3 chaining values in file order. A root
mismatch causes the receiver to collect the file again. See [the packet layout and
verification rules](../docs/format.md#packet-layout).

### Native engines

The native engines use Vulkan on Linux, Windows, and Android, and Metal on macOS.
The sender can keep its frame ring on the GPU even when the CPU paints the frames.
Supply the generated assets when using the native presenter.

With enough device memory, the GPU generates packets from solved Wirehair rows and
paints the frames directly. If the rows exceed the budget, the CPU generates packets
and the GPU can still paint. The receiver uses the GPU for frame processing when
available. See [GPU selection and fallback](gpu/README.md#device-selection).

### Receive sessions

`liz_session` owns one data directory and serializes requests on a session thread.
Most calls enqueue work. Read session statistics for the outcome. Handing over an
Android preview surface waits for the camera.

| Input | Backend |
| --- | --- |
| Webcam | V4L2 on Linux, Media Foundation on Windows, AVFoundation on macOS |
| Android rear camera | Camera2 through the NDK, with direct buffer access on the GPU path |
| USB3 Vision or GigE Vision | Aravis 0.8, loaded at runtime. `LIZ_ARAVIS` overrides discovery. |
| Android phone connected to a PC | USB tether or Android Open Accessory. `LIZ_LIBUSB` overrides libusb discovery. |
| `upload:<path>` | A `.lizard` replay or pre-rendered stream |
| `file:<path>` | [FFmpeg media reader](ffmpeg/README.md), also available for lists of files |
| Simulated camera | `LIZ_CAMERA_SIM` for automated checks |

The session keeps settings per camera, manages phase lock, and can record replays.
`liz_session_phase_lock` controls timing on cameras that support it.
`liz_session_smart_decoding` changes the LDPC stopping rule and recreates an active
receiver. Android exposes the preview surface through `liz_session_preview_window`
and the PC link through `liz_link` and `liz_usb_accessory`.

A completed file moves into `kept/` until the application places it. Use `liz_kept`
to find pending files and `liz_kept_placed` to acknowledge placement. If a handoff
fails, the store retains the file for another attempt.

### Errors and threading

Use each handle from one thread at a time. On failure, read `liz_last_error_code()`
and `liz_last_error()` on the calling thread. The JavaScript and Kotlin bindings expose
`LizardError` and `LizardException`. Unsupported session operations return
`LIZ_E_UNSUPPORTED`. Timing-sensitive native threads request higher scheduling priority
when permitted. Set `LIZ_PRIORITY=normal` to keep normal priority.

## Tools and tests

### Stream files

After a Linux build with GPU assets, run these commands from `liblizard/`. For a
repeatable example, use the library header as input and ask for 25 frames. Choose
a new output filename if you already have a `demo.lizard` file.

```sh
build-native/linux/lizard_stream export include/lizard.h demo.lizard --frames 25 --assets out
build-native/linux/lizard_stream check demo.lizard
build-native/linux/lizard_stream play demo.lizard --assets out
```

With the default layout, expect 73 verified packets per picture and 1,825 across
the recording. `check` tries to recover the file three ways, using all frames,
even frames alone, and odd frames alone. `play` compares the player's output
byte for byte against the stored frames.

The [stream tool](api/tools/stream.cpp) defaults to LIZARD-128, 480 sub-channels
and 15 fps. Without `--frames`, it records 2.5 passes through the file. It rounds
the frame count up to an odd number. That way, a camera catching every other frame
sees the positions it missed when the loop repeats.

Export and playback use the native sender. The `check` command runs on the CPU
and also works in a build with `LIZ_GPU=OFF`.

Use `--blocks`, `--ring`, `--fps`, and `--codes` to change the layout. Choose
`--frames` or `--cycles` for duration. `--painter`, `--seed`, and `--level` select
the painter, scheduling seed, and CPU compression level. The corresponding C functions
are `liz_sender_export`, `liz_sender_play`, `liz_sender_stream`, and `liz_lizard_kind`.

### Model Context Protocol

[`lizard_mcp`](api/tools/mcp.cpp) exposes the C API over standard input and output,
one JSON-RPC message per line. A client launched from the repository root can use

```json
{ "command": "liblizard/build-native/linux/lizard_mcp" }
```

Call `tools/list` to discover format, painting, decoding, round-trip, session, and sender
tools. The server accepts `--assets`, `--data`, and `--cache`. `LIZARD_ASSETS` and
`LIZARD_DATA` also set the first two directories. Disable the build with `-DLIZ_MCP=OFF`.

The optional [app control channel](../lizard-ui/src/commonMain/kotlin/dev/lizard/ui/Control.kt)
is separate from the stdio server. Start the desktop app with `LIZARD_CONTROL=1` or
set `adb shell setprop debug.lizard.control 1` before launching Android. `app_connect`
uses loopback port 47240. On Android, its `adb` option sets up port forwarding.
The app tools can read state, change settings, and exercise the same buttons as a user.

### Test coverage

- [Native round trips](api/tests/roundtrip.c) exercise geometry, picking, the test stream,
  memory and directory transfers, and session storage. `lizard_roundtrip --dump DIR`
  writes frames for the Wasm comparison. Set `LIZ_NATIVE_DUMP` for `npm test`.
- [Fountain tests](test/fountain_test.cpp) exercise recovery and packet ordering.
  [GPU checks](gpu/README.md#checks) compare the scheduler and packet bytes against the CPU.
- [Engine checks](api/tests/engine.c) exercise native frame production. Run
  `build-native/linux/lizard_engine send out gpu` with generated assets.
- [WebAssembly tests](bindings/wasm/test/) and [Kotlin tests](bindings/kotlin/lizard/src/test/)
  exercise the bindings. [Desktop camera tests](../docs/build.md#check-the-receiver-without-a-camera)
  cover capture and session integration.

### Build options

`LIZ_GPU`, `LIZ_JNI`, `LIZ_TESTS`, `LIZ_MCP`, and `LIZ_SAN` select components and
instrumentation. `LIZ_GPU_TREE` sets the generated asset path and `LIZ_GPU_VARIANTS`
controls the installed variants. `LIZ_WASM_DIST` sets the module output directory.
`LIZ_WASM_MVP`, `LIZ_WASM_THREADS`, and `LIZ_WASM_MEDIA` select Wasm targets.
`LIZ_VERIFY_POINTS` enables the border point comparison used by `./build.sh verify`.
