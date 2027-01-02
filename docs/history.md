# Format history and compatibility

Use the same build for sending and receiving. Until the format freezes, a version number
on the app alone may be insufficient. The **version** encoded in a picture describes its
capacity, not the release of LIZARD that painted it.

## Development branch

The current branch uses Wirehair V3. The tagged v0.5.0 release uses RaptorQ. A camera can
recognize the border of a frame from the other build while the file transfer still fails.

| Transfer field | Tagged v0.5.0 | Development branch |
| --- | --- | --- |
| Fountain code | RaptorQ | Wirehair V3, WHV3K002 |
| Default and maximum chunk size | 16 MiB | 64 MiB |
| Packet ID within a chunk | 24 bits | 32 bits |
| Critical CBOR key for chunk size | 3 | 0 |
| Header and payload | 12 and 364 bytes | 12 and 364 bytes |

The new ID uses the spare byte in the header. The chunk number and object identifier
move one byte later. Changing the critical CBOR key lets each receiver reject a transfer
it cannot interpret. Recreate any pre-rendered stream with the new sender if you want
a Wirehair receiver to read it.

The move to [GPU scheduling](../liblizard/gpu/README.md#sending) changes the order in
which a fixed seed produces packets. It leaves the Wirehair packet layout unchanged.

## Earlier releases

### [0.5.0](https://github.com/Agentnoggin/LIZARD/releases/tag/v0.5.0)

For a matching pair of **v0.5.0** apps, download the installers for
[Android](https://github.com/Agentnoggin/LIZARD/releases/download/v0.5.0/lizard-0.5.0-beta.apk),
[Windows x64](https://github.com/Agentnoggin/LIZARD/releases/download/v0.5.0/lizard-0.5.0-beta-windows-x64.msi),
[macOS on Apple Silicon](https://github.com/Agentnoggin/LIZARD/releases/download/v0.5.0/lizard-0.5.0-beta-macos-arm64.dmg)
or [Linux amd64](https://github.com/Agentnoggin/LIZARD/releases/download/v0.5.0/lizard-0.5.0-beta-linux-amd64.deb).

The border moved to whole modules. The six modulation and code-rate combinations
introduced two optional 8-PSK tiers. The 48-bit format word describes an exact fit of
packets across 96 versions. Blocks shrank to 376 bytes before the CRC. The file's object
identifier began covering its description, excluding the optional sender name.

This release also introduced the Band controls, pause and resume, and a choice between
learned and classical LDPC stopping rules. Its frames are incompatible with 0.4.

### [0.4.0](https://github.com/Agentnoggin/LIZARD/releases/tag/v0.4.0)

Each frame gained a self-contained layout and clock. The earlier animated header gave
way to a single CBOR session description carried in the data stream. Every packet
identified its object, so receivers could keep data that arrived before the description.
CRC-64 replaced CRC-32C. The receiver began computing a BLAKE3 subtree for each completed
chunk and checking the root at the end.

The native sender gained GPU fountain encoding, configurable refresh delays, and stream
files. macOS switched to Metal. The web receiver at this point used CPU decoding.
The development branch again supports WebGPU reception.

### [0.3.0](https://github.com/Agentnoggin/LIZARD/releases/tag/v0.3.0)

RaptorQ replaced Wirehair V2. A 40-bit identifier combined a 16-bit chunk number with a
24-bit symbol number. Static and animated format words shared the border. Animated words
carried fragments of a longer header.

### [0.2.4](https://github.com/Agentnoggin/LIZARD/releases/tag/v0.2.4)

Compression moved into file preparation. The fountain encoder could then treat each
chunk as a sequence of bytes with a length known from the file description.

## Road to 1.0

The project plans to publish the 1.0 format vectors before freezing the format.
The [current vectors](../liblizard/test/vectors.mjs) exercise the development codec.

[Current format](format.md) · [Back to LIZARD](../README.md)
