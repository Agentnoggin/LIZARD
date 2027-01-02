# LIZARD

Send a file by showing it on a screen. Point a camera at the screen to receive it.
The file travels through light, so the two devices need no network connection, pairing, or return channel.

[Try the web app](https://fosslabs.dev) · [Download the apps](https://github.com/Agentnoggin/LIZARD/releases) · [Watch a transfer](https://www.youtube.com/shorts/pjcAtQ7GcVQ) · [Build from source](docs/build.md)

**One screen can serve a whole room.** Start the broadcast once. Each receiver can join halfway through,
miss frames, and finish at its own pace. Keep the broadcast running until everyone has the file.

> [!IMPORTANT]
> Use matching builds on both devices. The development branch uses **Wirehair V3**.
> The [v0.5.0 release](https://github.com/Agentnoggin/LIZARD/releases/tag/v0.5.0) uses RaptorQ.
> They cannot exchange files, even though a development build may still display `0.5.0`.
> For Wirehair, build both ends from the same revision.

## Send your first file

1. On the device with the file, choose **Send**. Pick a small file, leave the defaults in place,
   and press **Start**. Make the code as large as the screen allows.
2. On the other device, choose **Receive**, allow camera access, and press **Start**.
   Keep all four corners and the entire border in view. If you see two codes, frame both.
3. Watch progress on the **receiver**. Once it verifies the file, save or open it.
   The sender gets no acknowledgement, so pause it yourself when you finish.

If the receiver finds the code but makes little progress, move closer or lower **Bandwidth** on
the sender. If it loses the border, back up slightly. The [camera and tuning guide](docs/using-lizard.md)
covers slower webcams, two-code layouts, and mixed audiences.

Anyone who can capture the broadcast can collect the file. LIZARD checks the bytes against the hash
in the broadcast. It provides no encryption or proof of who sent them.

## Where it runs

| Platform | Send and receive |
| --- | --- |
| [Android](lizard-android/) | Use the phone screen or rear camera. The app targets 64-bit Arm devices running Android 10 or later. |
| [Desktop](lizard-desktop/) | Windows x64, Linux x86-64, and macOS on Apple Silicon. Receive with a webcam, a [tethered Android phone](docs/using-lizard.md#use-a-phone-as-a-pc-camera), or a machine vision camera. |
| [Web](lizard-web/) | Open the site on both devices. The camera needs HTTPS or localhost. The app can use WebGPU for sending and receiving. |

You can also [decode a recording](docs/using-lizard.md#read-a-recording) or
[prepare a broadcast for later playback](docs/using-lizard.md#prepare-a-broadcast-for-playback).

## What the camera sees

![Three LIZARD frames with 64, 128 and 256 cells along each side of the border](docs/frames.png)

The grey square looks like noise. It is a sum of stripe patterns at different angles and scales.
Shifting each pattern by a fraction of a stripe encodes the data. The border tells the camera
where to look and how to read this particular frame.

Blur tends to erase fine stripes first. A receiver can still recover packets from the broader
patterns, even when much of a frame is unreadable. It keeps packets that pass error correction
and a CRC check. Wirehair combines them across frames to rebuild the file, and BLAKE3 verifies
the result.

This gives the receiver two chances to make progress. A partly readable frame can contribute
packets, and a later frame can supply what an earlier one missed.

[Explore the frame and packet format](docs/format.md) · [How the camera stays in sync](docs/phase-lock.md)

## Performance

Try the **Test stream** before sending a large file. It helps you find the fastest settings
your camera can actually read. Increasing the amount of data on screen can slow a transfer if
the camera loses too many packets.

Earlier phone tests reached **4.3 MB/s handheld** with two codes side by side. Those tests used an
older packet format. See [measurements and limitations](docs/measurements.md) for the hardware,
test conditions, and what the numbers mean for the current build.

## Building and contributing

The development branch is alpha software. The wire format can change before 1.0.
The [build guide](docs/build.md) covers the web app, Android, desktop packages, and local checks.
The [format history](docs/history.md) explains which changes affect compatibility and links
to installers for the tagged release.

| If you want to… | Start here |
| --- | --- |
| Embed LIZARD or use its command-line tools | [liblizard and its C, Kotlin, and WebAssembly APIs](liblizard/README.md) |
| Understand how a file becomes a picture | [Transfer and signal format](docs/format.md) |
| Work on the CPU codec | [Reference implementation](liblizard/src/) and [test vectors](liblizard/test/vectors.mjs) |
| Work on the GPU pipelines | [Slang kernels and host code](liblizard/gpu/README.md) |
| Change the Android and desktop screens | [Shared Compose UI](lizard-ui/) |
| Add or debug media input | [FFmpeg integration](liblizard/ffmpeg/README.md) |

The design builds on [earlier work in screen-to-camera communication](docs/format.md#prior-work),
especially FOCUS. LIZARD is an independent implementation.

## License

LIZARD uses the [Mozilla Public License 2.0](LICENSE). See [NOTICE](NOTICE) for third-party
credits and licenses, including Wirehair's [license](liblizard/vendor/wirehair/LICENSE)
and [patent grant](liblizard/vendor/wirehair/PATENTS.md).
