# Image and video input

LIZARD can decode a saved picture or video using the same receiver that reads a live
camera. Choose **File** on the web or pass `file:<path>` to the native receiver.
Use the [replay reader](../../docs/using-lizard.md#read-a-recording) for `.lizard` files.

The [media reader](../core/cam/media_source.cpp) uses three FFmpeg libraries to open
local files and decode video frames. The LIZARD build disables FFmpeg networking,
command-line programs, and unrelated codecs.

## Supported inputs

A container and the codec of its video track must both be supported. For example,
an MP4 containing H.264 can be read, while the `.mp4` extension alone tells you
little about the track inside.

| Input | Enabled formats |
| --- | --- |
| Containers | MP4, QuickTime, Matroska, WebM, AVI, MPEG-TS, FLV, IVF |
| Elementary streams | H.264, HEVC, MPEG-4 Part 2, MJPEG |
| Video codecs | H.264, HEVC, VP8, VP9, MPEG-4 Part 2, MPEG-1, MPEG-2, Motion JPEG, ProRes |
| Images | PNG, APNG, JPEG, BMP, TIFF, WebP, GIF |

The reader produces eight-bit brightness samples. It scales down 10- and 12-bit video
and converts RGB or palette images using the weighted sum $(77R+150G+29B)/256$.
A still image gives the decoder one opportunity to recover packets. For video, the
reader waits for space in the queue so the decoder can inspect every frame in order.

The native [file camera](../core/cam/media.cpp) accepts multiple paths, one per line
after `file:`. A directory contributes its files in path order. In 1:1 mode the reader
uses the full frame. In 2:1 mode it splits the frame along its long dimension.

## Build

Run the command for your target from the repository root **before** configuring
the native library. The [build script](build.sh) caches the verified source archives
in `liblizard/.tools/ffmpeg/`. It builds unmodified sources into
`liblizard/build/ffmpeg/<target>/`. An optional second argument sets another output path.

| Command | Toolchain and output |
| --- | --- |
| `liblizard/ffmpeg/build.sh linux` | Host GCC, system zlib, shared libraries in `lib/` |
| `liblizard/ffmpeg/build.sh windows` | MinGW-w64 on Linux, bundled zlib, DLLs in `bin/` |
| `liblizard/ffmpeg/build.sh android` | NDK Clang, Arm64 API 29, 16 KiB page alignment, copies in `jniLibs/arm64-v8a/` |
| `liblizard/ffmpeg/build.sh macos` | Apple Silicon, system Clang, shared libraries using `@loader_path` |
| `liblizard/ffmpeg/build.sh wasm` | Emscripten, SIMD, static libraries including zlib, single-threaded |

Each build also produces `include/`, `configuration.txt`, and `licenses/`.
Install NASM before building to enable x86 assembly.

## Native loading

[Core CMake](../core/CMakeLists.txt) looks for `include/libavformat/avformat.h`
under the target's FFmpeg directory. Set `LIZ_FFMPEG_DIR` at configure time to
use a different build. When the header is absent, the rest of the receiver can build
without image and video input. Reconfigure and rebuild after supplying the headers.

At runtime, the reader looks beside the native LIZARD library and then uses the system
library search path. Set `LIZ_FFMPEG` to restrict the search to a directory. Setting
it to an empty string disables media input. If the build has headers but a file fails
to open, check that all three shared libraries are present and match the expected
major versions.

## WebAssembly

[`liblizard/build.sh`](../build.sh) builds the FFmpeg Wasm target if needed, then
links the reader into `bindings/wasm/dist/lizard-media.mjs` and `lizard-media.wasm`.
The receiver loads this module in a worker when you select a file. It mounts the
file read-only and reads on demand, keeping memory use independent of a full copy
of the input. The media module itself uses one thread. The rest of the web app
uses a separate threaded engine.

## Source offer

The build uses [FFmpeg 9.0.2](https://ffmpeg.org/releases/ffmpeg-9.0.2.tar.xz)
under LGPL 2.1 or later, with GPL and nonfree components disabled. Windows and
WebAssembly also build [zlib 1.3.1](https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz).
The script checks these SHA-256 values before extraction.

| Archive | SHA-256 |
| --- | --- |
| `ffmpeg-9.0.2.tar.xz` | `8c3850283eb25fa026482078a04051e0be17347b09ef81a0849bec15a96e002e` |
| `zlib-1.3.1.tar.gz` | `9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23` |

Native applications load replaceable shared libraries, with ABI majors 61 for
`libavutil`, 63 for `libavcodec`, and 63 for `libavformat`. To relink the static
web module against modified libraries, use the [Wasm entry point](../bindings/wasm/media.cpp),
[reader](../core/cam/media_source.cpp), and [`lizard_media` target](../CMakeLists.txt).
The generated `configuration.txt` records the build flags.
