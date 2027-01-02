# How a LIZARD transfer works

A receiver can start with the hundredth frame, read only part of it, and still make
progress. Three pieces of information make this possible.

| Where to look | What the receiver learns |
| --- | --- |
| Border of each code | How to read this picture |
| First 12 bytes of each packet | Which transfer, chunk, and fountain symbol the bytes belong to |
| A periodically repeated session packet | The file's size, name, chunk size, and expected BLAKE3 hash |

The [C codec](../liblizard/src/) defines the picture format. The
[transfer header](../liblizard/src/xfer.h) and [Wirehair adapter](../liblizard/src/fountain.cpp)
define the current transfer. The format can change before 1.0. See [compatibility](history.md)
if you are working with an older recording.

## Read a frame from the outside in

![A LIZARD frame, a close-up of its corner, a cross-section of the border and a map of the frequencies in the picture](anatomy.png)

A **frame** is one displayed picture, or two square codes side by side in the 2:1 layout.
The decoder processes each square independently.

1. **Find the corners.** A mark at each corner gives a candidate outline. A known pattern
   around the border, the *timing track*, lets the receiver test the orientation and ring size.
2. **Map the square into the camera image.** Perspective explains most of the distortion.
   LIZARD also uses small squares inside the picture, called anchors, to measure how the lens
   bends the interior. The receiver replaces those squares with an estimate of the local
   background before decoding the signal.
3. **Read the format word.** This short message in the border gives the version, the number
   of packets in each coding tier, and the sender's clock. If the receiver cannot read it, it
   skips that square. The next square carries its own instructions.

The **ring** is the number of cells along one side of the border band. It determines the
geometry. The **version** determines the capacity. Any ring can carry any version.

| Ring | Width in band cells, including both margins, before the quiet zone | Interior anchors |
| --- | ---: | ---: |
| LIZARD-64 | 80 | 3 × 3 |
| LIZARD-128 (default) | 144 | 5 × 5 |
| LIZARD-256 | 272 | 7 × 7 |

The implementation also uses half-cell coordinates. For example, LIZARD-128 has
a span of 256 in those coordinates. A guard around the picture repeats its edges,
like a cyclic prefix in a radio signal.

## Why the picture looks like noise

Imagine a single set of evenly spaced stripes. You can move those stripes sideways
without changing their spacing. That shift is the **phase**. The sender chooses one
of four phases to represent two bits, or one of eight phases to represent three.

Now add thousands of such patterns together. The result looks like grey noise, but
a two-dimensional Fourier transform separates the patterns again. Each coefficient
represents a particular spacing and direction. This is a spatial form of OFDM.

LIZARD uses brightness alone, so the screen and camera need no shared color calibration.
Blur weakens fine patterns more than coarse ones. The default layout compensates by
adding more error correction at higher frequencies. The decoder estimates noise in each
band separately. Glare can cost a few packets while leaving others readable.

### How the spectrum is divided

A **sub-channel** holds 322 coefficients in frequency order. Two carry known signals
called pilots. The remaining 320 carry data. Each version adds 16 sub-channels, from
16 at version 1 to 1,536 at version 96. The codec chooses a square transform size
from 384 to 1,728 samples per side.

The six tiers below run from the coarsest patterns to the finest. The code rate
is the fraction of the encoded bits that carry information. A lower rate spends
more of the picture on error correction.

| Modulation | LDPC rate | Data coefficients per packet | Default share of data positions |
| --- | ---: | ---: | ---: |
| 8-PSK | 4/5 | 1,280 | 0% |
| 8-PSK | 2/3 | 1,536 | 0% |
| QPSK | 6/7 | 1,792 | About 39% |
| QPSK | 3/4 | 2,048 | About 26% |
| QPSK | 2/3 | 2,304 | About 15% |
| QPSK | 1/2 | 3,072 | About 20% |

The sender rounds the shares to whole packets that fill the picture exactly. For example,
version 30 has 480 sub-channels and 153,600 data coefficients. At the default split, the
four QPSK tiers carry 34, 19, 10, and 10 packets. That gives 73 packets, or 26,572 bytes
of payload, in each square.

### The format word

The sender enumerates all valid layouts, then combines the layout index with one of
7,201 clock settings. One setting represents a still picture. The others cover 1–240 fps
and a maximum refresh delay of 1–30 pictures. The resulting index fits in 48 bits.

Reed–Solomon coding expands the six bytes to 16, 32, or 64 bytes depending on the ring.
A fixed mask prevents a flat band from looking like an all-zero codeword. The receiver
checks the index range and uses the transmitted counts directly. See
[`fmt.h`](../liblizard/src/fmt.h) and [`fmt.c`](../liblizard/src/fmt.c) for the enumeration.

## From a file to packets

The apps can bundle a folder as a tar archive and compress a file with Zstandard.
All lengths, chunk boundaries, and hashes refer to the bytes **after** preparation.
The receiver verifies those bytes before it tries to unpack them.

### Chunks and repair packets

A **chunk**, called a *source block* in the code, is an independent Wirehair recovery
unit. The sender chooses a power of two from 1 KiB to 64 MiB. The default is 64 MiB.
Only the last chunk can be shorter. A 40-bit length field limits a transfer to one
byte less than 1 TiB. A smaller chunk size can lower that limit because there are
65,535 data chunk numbers.

Each chunk contains $K = \lceil L / 364 \rceil$ source symbols, where $L$ is its length
in bytes. The final symbol is zero-padded. Wirehair V3 uses profile `WHV3K002` with
codec seed 0. The sender's separate scheduling seed changes the order in which packets
appear on screen.

- IDs 0 through $K-1$ carry source symbols. Larger IDs carry repair symbols.
- A full 64 MiB chunk has **184,366 source symbols**. Source and repair symbols share
  the same space of $2^{32}$ IDs per chunk. The scheduler permutes that space before
  beginning another pass.
- If a chunk fits in one symbol, every ID carries the same padded bytes.

A receiver usually needs about $K$ distinct packets for a chunk. Some sets require
additional repair packets. The sender keeps broadcasting, so the receiver can wait for
more information without asking for a particular missing packet.

The sender interleaves chunks and gives a short final chunk fewer turns. Larger chunks
reduce the number of independent recoveries that must finish before the file is complete.
Each active recovery costs more memory, about 155 MiB for a full 64 MiB chunk in the
measured configuration, in addition to application storage.

### Packet layout

The transfer layer produces a **376-byte block**. All three header fields are little-endian.
The frame codec appends an eight-byte CRC before LDPC encoding.

| Byte offsets | Length | Field |
| --- | ---: | --- |
| 0–3 | 4 | Unsigned Wirehair packet ID within the chunk |
| 4–5 | 2 | Chunk number, 0 through 65,534 for data |
| 6–11 | 6 | Transfer object identifier (TOI) |
| 12–375 | 364 | Source symbol, repair symbol, or session description |
| 376–383 | 8 | CRC-64/LIZARD, stored most significant byte first |

A **TOI** lets the receiver group packets even if it sees several screens or receives
data before the session header. The file TOI derives from the encoded description using
BLAKE3. Renaming the file or changing its compression changes that description. The
optional sender name is excluded, so two screens showing the same file with the same
description can contribute to one transfer. The session header uses its own TOI.

### Session description

Chunk number 65,535 is reserved for control packets. Packet ID 0 in that space carries
the session header, a CBOR map that fits into a single payload. The sender repeats
the header during the broadcast. Its cadence depends on the number of fresh positions
per frame and the length of a pass. The interval is odd so a camera that sees alternate
pictures can encounter a header in either phase.

| CBOR key | Value | Presence |
| ---: | --- | --- |
| 0 | Chunk size exponent, 10–26. An exponent of 26 means 64 MiB. | Required |
| 4 | Transmitted length in bytes | Required |
| 5 | 32-byte BLAKE3 root | Required |
| 6 | Filename | Optional |
| −1 | Compression method, 1 for Zstandard | Optional |
| −2 | Sender name | Optional |

The reference sender allows up to 255 bytes per name and 307 bytes across both names.
A receiver skips unknown negative keys. An unknown nonnegative key prevents it from
presenting the file. It rejects the old RaptorQ key 3 even if key 0 is also present.

## From packets to light and back

The sender protects each block with CRC-64 and an LDPC code. It interleaves the coded
bits and scrambles them with a known sequence called *whitening*. It maps the bits
to phases, adds pilots, and takes an inverse 2D Fourier transform. Finally it clips
the extremes, scales the image to the display, and draws the anchors and border.

The receiver samples the brightness through its fitted geometric map. It removes
uneven illumination and transforms the picture back to frequencies. The pilots reveal
any remaining offset in the sampling grid. The [phase lock](phase-lock.md) also uses
them to detect exposures that straddle a display update.

For each bit the decoder estimates both its value and its reliability. It reverses the
whitening and interleaving and runs LDPC decoding. Only packets that satisfy every parity
check and pass the CRC enter the transfer. The CPU and GPU implementations can disagree
on a faint signal. They use the same acceptance checks.

## Verify the file without rereading it

Wirehair recovery runs on CPU workers while the receiver continues processing camera frames.
Each worker hashes the bytes it just recovered. A power-of-two chunk aligned to its size
forms a BLAKE3 subtree, so workers can finish in any order.

For a 1 GiB transfer, the receiver saves sixteen 32-byte chaining values, one per 64 MiB
chunk. Once all chunks arrive, it combines those **512 bytes** in file order and compares
the result with the root in the session header. A single-chunk file is hashed directly.

Every byte contributes to the hash once during normal recovery. The receiver needs no
second pass over the completed file. If the root differs, it discards the failed recovery
and collects the file again. The header contains the root alone, so it cannot identify
which individual chunk was wrong.

[Transfer code](../liblizard/src/xfer.c) · [Receiver workers](../liblizard/core/rx/xfer_rx_core.cpp) · [GPU pipelines](../liblizard/gpu/README.md)

## Prior work

**PixNet** (Perli, Ahmed, and Katabi, MobiCom 2010) used OFDM to transmit from an LCD
to a camera. It tiled small codes across the display and adapted error protection
to the way blur affects different frequencies.

**FOCUS** (Hermans et al., MobiSys 2016) organized a single picture into sub-channels
ordered by spatial frequency. A camera could recover the lower bands even when the finer
patterns were lost. LIZARD builds on that idea with a self-describing border, interior
anchors, pilots, soft-decision LDPC, and a fountain code across frames.

[Back to LIZARD](../README.md)
