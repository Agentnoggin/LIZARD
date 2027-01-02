# What sets the transfer speed?

The useful number is how many **new, verified bytes** the camera collects each second.
A fast sender can paint frames that a camera never sees. A camera can capture two copies
of the same packet. Neither increases the amount of file data recovered.

For example, at the current default rate split, one 480-sub-channel code carries 73 packets.
At 60 fps, with 364 bytes per packet, that gives **1,594,320 payload bytes per second**
before session headers, repeated packets, losses, and any extra repair packets. Two such
codes double the number of positions. Whether the camera can read both is a separate question.

## Camera measurements

These are **historical measurements** from earlier formats with 460 or 471 payload bytes
per packet. The current packet carries 364. The border, pilots, and error correction have
also changed. A direct conversion by packet size would give a misleading estimate.

| Receiver and capture | Sender and conditions | Observed throughput |
| --- | --- | --- |
| Galaxy S26 Ultra, 1080p, handheld | Two LIZARD-256 codes, 672 sub-channels each, Nov 1, 2026 | 4.3 MB/s median |
| Galaxy S26 Ultra, 1080p, tripod | Two codes, 736 sub-channels each at 60 fps, Nov 18, 2026 | 4.4–4.8 MB/s in one-second samples over 6 s |
| Galaxy S26 Ultra, 4K | Two LIZARD-256 codes, 1,024 sub-channels each, Nov 7, 2026 | 6.2 MB/s median over 24 s |
| Surface Pro 9, built-in camera | Two codes at 15 fps | About 1 MB/s, reported without a log |
| Logitech C930e webcam | MJPEG, manual focus, Nov 16, 2026 | 75–127 KB/s median across runs |

There is no comparable current-format measurement here for a single code or a phone browser.
When comparing settings, keep the screen, distance, crop, and exposure constant. Record the
receiver's rate and the time until file verification. Those can tell different stories if
one chunk takes longer to recover than the rest.

## GPU scheduling

A January 2027 desktop test compared the Wirehair V3 sender before and after moving packet
scheduling to the GPU. Both builds generated repair packets and painted frames on the
Ryzen 9 9950X integrated GPU using Vulkan. They used the same 68 MiB file, one 480-sub-channel
code, 73 packet positions, and a 1,168 × 1,168 output.

| Median per build | CPU scheduling | GPU scheduling |
| --- | ---: | ---: |
| Completed frames per second, uncapped | 1,757.67 | 1,758.16 |
| CPU time on the scheduling thread per frame, uncapped | 4.33 µs | 0.79 µs |
| Process CPU time per frame, uncapped | 9.32 µs | 3.65 µs |
| Process CPU time per frame, paced at 60 fps | 51.35 µs | 42.00 µs |

The uncapped test alternated run order across 16 pairs of 2,960 frames per build.
The mean paired throughput change was +0.024%, with a 95% bootstrap interval from
−0.042% to +0.085%. Throughput was effectively unchanged. At 60 fps the median paired
reduction in process CPU time was 16.4% across eight pairs of 150 frames per build.

The test consumed completed GPU frames offscreen. It excluded file preparation, display
presentation, and camera capture. The process time includes the benchmark and driver.
These figures describe encoding capacity only.

## Refresh delays

In a simulation of the S26 camera, a 33 ms exposure at 30 fps spanned roughly two pictures
on a 60 fps screen. When every packet changed on every picture, the simulated receiver
read no packets. Holding the 2/3 and 1/2 tiers for two or four pictures raised that to
260–370 packets per second.

The [mixed refresh example](using-lizard.md#serve-fast-and-slow-cameras-together)
left no blind timing interval in the tested simulations. A simulated 60 fps phone still
received about 90% of its full rate. Actual exposure and display timing vary.

## Hardware coverage

- **Desktop.** Most development and measurement took place on Linux x86-64. The app has
  also run on Windows hardware. The build service checks Apple Silicon and Metal.
- **Phone as a camera.** Direct USB on Linux sustained 41–42 MB/s over a USB 2 cable.
  This is the speed of the camera link to the PC. In a separate loopback test capped at
  42 MB/s, compression raised delivery of a 1080p 2:1 crop from about 22 to 31 captures
  per second. The Windows and macOS cable paths still need hardware testing.
- **Machine vision.** The desktop receiver uses [Aravis](https://github.com/AravisProject/aravis)
  for USB3 Vision and GigE Vision. Tests used a simulated GigE camera on Linux loopback
  at 60 and 120 fps. Physical cameras still need validation.
- **Registration.** A lens simulation using 69 published calibrations measured how many
  packets survived relative to a distortion-free image. Interior anchors raised that
  fraction from about two thirds to about 97%.

[Back to the guide](using-lizard.md) · [Back to LIZARD](../README.md)
