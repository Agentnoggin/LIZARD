# Using LIZARD

[First transfer](../README.md#send-your-first-file) · [Tuning](#tune-the-broadcast) · [Phone as camera](#use-a-phone-as-a-pc-camera) · [Recordings](#read-a-recording)

The sender keeps showing fresh packets. Each receiver collects the ones it can read and
checks the finished file on its own. A late arrival can start immediately. If three phones
finish at different times, the first two can leave while the third keeps collecting.

## Choose what to send

- **One file.** The apps can compress a file with Zstandard when it saves space. The receiver
  checks the transmitted bytes before unpacking them. If you get a `.zst` file, a standard
  Zstandard tool can unpack it.
- **Several files or a folder.** LIZARD bundles them into one tar archive. Android can unpack
  it into a folder. The web receiver can save the `.tar`.
- **Test stream.** Use the known test pattern to aim the camera and measure how much data gets
  through. Switch back to your file when you have a reliable signal.

Use the same build at both ends. If an older app sees the code but never recognizes a file,
check [format compatibility](history.md) before changing camera settings.

### Pause and resume

Choose **Pause** when you need to put the camera down. Choose **Start** to continue
collecting packets from the same broadcast. The sender can keep running while you
are away. You never need to rewind it to the point where you stopped.

In the native apps, check **Unfinished** for partial transfers. To continue one, show
the same file with the same name, compression and chunk size. Changing any of those
can give the file a new [transfer identifier](format.md#packet-layout).

## Tune the broadcast

Start with one code and the default settings. Change one thing at a time and watch the
**receiver's** rate for several seconds. The sender can tell you how much data it displays.
Only the receiver knows how much arrived.

| What you see | What to try |
| --- | --- |
| The receiver rarely finds the code | Keep the whole border in view, including the corners. Avoid glare and hold the camera close to perpendicular to the screen. |
| The border stays in view but few packets arrive | Move closer or lower **Bandwidth**. A lower setting sends fewer packets per frame and gives the camera coarser detail to resolve. |
| A webcam or browser reads intermittently | Try 15 fps on a 30 fps camera. A longer display interval gives an exposure a better chance of falling inside one frame. |
| One square leaves a lot of unused screen space | Try **2:1**. It puts two square codes side by side. Include both in the camera crop and compare the combined rate. |
| The phone gets hot or falls behind | Lower capture resolution or [let a PC decode the phone's frames](#use-a-phone-as-a-pc-camera). |
| A large file seems to slow near the end | Keep receiving. The last chunk may still need distinct repair packets even after the other chunks have enough. |

### Bandwidth, ring, and code rate

**Bandwidth** controls how many spatial frequencies carry data. A higher setting can move
more bytes per frame when the camera resolves the fine detail. **Ring** controls the border
geometry independently. Start with LIZARD-128. LIZARD-256 leaves more space for the picture
and requires the camera to resolve smaller border features.

On desktop, mobile, and the web, **Send → Band** lets you divide the picture between
error-correction rates. The percentages must add up to 100% before you can start.
The default uses QPSK. For a close, steady camera, try more 6/7 or enable an 8-PSK
tier. For a distant or moving camera, try more 1/2. Every frame describes its layout, so
receivers follow the change automatically.

### Serve fast and slow cameras together

**Refresh** controls how many pictures a packet stays in the same place. A delay of 1
sends a new packet every picture. A delay of 4 holds it for four pictures. A slow exposure
can span a screen update and still read places that stayed the same.

For a kiosk running at 60 fps, try this starting point in **Send → Band**.
Leave the optional 8-PSK tiers off for this example.

| QPSK rate | Refresh delay | New packets per second at each position |
| --- | ---: | ---: |
| 6/7 | 1 | 60 |
| 3/4 | 1 | 60 |
| 2/3 | 2 | 30 |
| 1/2 | 4 | 15 |

The slower tiers give a webcam more time to read each packet. Faster cameras still see
fresh data in the other tiers. Receivers discard repeats by ID. For a single fast camera,
try a delay of 1 everywhere first. See the [simulation results](measurements.md#refresh-delays).

### Keep the camera in sync

Android can adjust capture timing to avoid blending two screen frames. Leave **Phase lock**
on when the sender and camera run at similar rates. The lock also works with supported
machine vision cameras using software triggers. With the lock enabled, capture is limited to
60 fps. Turn it off to use higher rates offered by the camera.

Ordinary webcams usually lack the necessary timing control. For those cameras, adjust
the sender's frame rate or refresh delays. [How phase lock works](phase-lock.md)

## Use a phone as a PC camera

The phone handles capture, cropping, and phase lock. The PC receives the cropped frames
over USB and runs the decoder. This cable connects the camera to its decoder. The file
still crosses from the broadcasting screen to the camera through light.

### USB tethering

1. Connect the phone to the PC with a data cable. On the phone, open **Receive**.
2. Enable USB tethering in Android settings or use **Receive → Settings → PC link**.
3. On the PC, open **Receive → Settings → Camera**, select the phone by name, and
   press **Start**. The phone switches to the PC decoder and starts its camera.

Discovery uses UDP port 47231 on the tether. The frame stream uses TCP port 47230.
If the phone is missing from the list, choose **Phone by address** and enter the address
shown under **PC link** on the phone.

### Direct USB

For a connection without tethering, select the USB phone under **Camera** and press
**Start**. Accept the accessory prompt on Android. The phone switches to Android Open
Accessory mode and reconnects as USB device `18d1:2d00` or `18d1:2d01`.

| Platform | Setup |
| --- | --- |
| Linux | The Debian package depends on `libusb-1.0-0` and installs `/lib/udev/rules.d/70-lizard.rules`. Reconnect the phone after installation. |
| Windows | If the phone says **no USB driver**, choose **Install USB driver**. This requires administrator approval. Explorer may lose file access while WinUSB controls the phone. Use **Receive → Settings → Remove USB driver** to restore its driver. |
| macOS | The package includes libusb. See [hardware coverage](measurements.md#hardware-coverage) for test status. |

Start or pause from either end. If either device stops hearing from the other for three
seconds, the link stops. **Receive → Settings → Compression** trades phone CPU time for
less USB traffic. Turn it off if the phone struggles to compress frames and the cable
has bandwidth to spare.

## Read a recording

In **Receive**, set **Camera** to **File** and choose an image or video. A still image
can supply only the packets it shows. A recording can supply the rest over time.
See [supported media formats](../liblizard/ffmpeg/README.md#supported-inputs).

Two kinds of `.lizard` file share a container. A **replay** preserves what a camera saw,
including blur and missed frames. A **stream** preserves what a sender painted.
Use a replay to reproduce a decoding problem and a stream to run a display repeatedly.

### Record a replay

In the Android or desktop app, enable **Receive → Developer Tools → Save replays**.
**Replay size** sets the raw frame budget, from 256 MB to 8 GB, with 1 GB by default.
The recorder drops the oldest frames when the buffer fills. Stop capture to write the
file. Use **Download** on Android or **Show in folder** on desktop.

To replay on desktop, choose **Receive → Settings → Camera → File** and open
the `.lizard` file. The app uses the recorded timing and crop. For a 2:1 capture, the
app rejoins the two halves.

### Prepare a broadcast for playback

In **Send → Control → Export**, choose the number of passes and a size limit.
**Hide codes** lets the app prepare frames without showing them. Later, select
**Send → Control → Source → Stream** to play the file at its recorded rate.
This is useful when a kiosk can display frames faster than it can generate them.

### Inspect the frames

A `.lizard` file is a ZIP archive. The ZIP comment identifies the kind of recording.
The entries contain losslessly compressed brightness samples and `meta.json` with
dimensions, timing, crop, and other metadata. Frame compression uses JPEG-LS median
prediction followed by Zstandard.

After [building the desktop tools](build.md#desktop), run these commands from the
directory containing `lizard_receive`. Replace `capture.lizard` with your recording.

```sh
./lizard_receive --camera upload:capture.lizard --layout 1:1
./lizard_receive unpack capture.lizard frames
./lizard_receive pack frames rebuilt.lizard
```

Choose the layout recorded in the file. The unpacked directory contains numbered
`.gray` files and `meta.json`. The [stream tool](../liblizard/README.md#stream-files)
can also export and check broadcasts without a window.
