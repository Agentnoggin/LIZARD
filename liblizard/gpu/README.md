# LIZARD on the GPU

The sender turns packets into pictures. The receiver turns camera images back into
packets. The GPU can run both pipelines, and the CPU manages the transfer on either side.

| When | CPU | GPU on an accelerated path |
| --- | --- | --- |
| Open a file | Hash the file, prepare the session, solve each Wirehair chunk and upload its rows | Keep the rows available for the broadcast |
| Show a frame | Choose the layout and timing, submit work, handle presentation | Schedule packet IDs, generate packet bytes, encode and draw the picture |
| Read a frame | Queue captures and consume the results | Locate each code, sample it, decode the packets and check their CRCs |
| Finish a chunk | Remove duplicates, recover bytes with Wirehair and update the BLAKE3 tree | Continue processing incoming frames |

The [format guide](../../docs/format.md) explains the data on screen. This guide follows
the work through the [Slang kernels](slang/src/) and the code that dispatches them.

## Sending

A Wirehair solve prepares a set of rows from which the encoder can generate many
different repair packets. A long broadcast of the same file can reuse those rows across
frames and across receivers. No receiver has to tell the sender which packets it missed.

When the rows fit on the device, the host sends a **64-byte description** for an ordinary
batch of up to 16,384 packet positions. More complex schedules can use one description
per frame. The GPU keeps the packet history needed to hold some positions for several
refreshes while others change.

1. [`send_schedule`](slang/src/send_schedule.slang) assigns header and data positions,
   chooses chunks and permutes 32-bit packet IDs. With mixed refresh delays, one lane
   follows a position through the batch so that a held packet keeps its ID.
2. [`send_wh_blocks`](slang/src/send_wh_blocks.slang) reads the selected rows and
   writes each packet's 376 bytes into a 384-byte slot.
3. [`send_paint`](slang/src/send_paint.slang) computes CRC-64, adds LDPC parity,
   interleaves and whitens the bits, and maps them to constellation points.
4. [`send_irows`](slang/src/send_irows.slang) inserts the pilots and starts the inverse
   transform. [`send_ipic`](slang/src/send_ipic.slang) completes the transform.
   [`send_rsh`](slang/src/send_rsh.slang) combines the picture with the precomputed
   border and anchors for display.

Device memory and storage-buffer limits matter. For example, the WebGPU sender caps the
solved rows at 128 MiB and also checks the adapter's limits. Painting a frame on the GPU
alone doesn't establish that packet generation ran there. See the
[scheduling measurements](../../docs/measurements.md#gpu-scheduling) for what the
fully resident path saved on an integrated GPU.

## Receiving

The decoder treats one square as one input frame. A side-by-side capture supplies two.
Each frame has its own geometry and format word, so a batch can mix picture sizes and
code rates. The border size alone never tells the decoder how large a transform to run.

### Find the square and read the border

| Stage | Kernels | Result |
| --- | --- | --- |
| F1 | `pyramid` | Four image scales, each formed by averaging groups of four pixels. |
| F2 | `fcn2_x`, `fcn2_net` | A convolutional network scores locally standardized patches. Each 16 × 16 tile keeps its four strongest proposals. |
| F3 | `select` | A histogram sets a cutoff across scales. Up to 256 peaks survive per frame. |
| F4 | `classify` | A second network estimates corner probability, orientation and module size for each peak. |
| F5 | `vote`, `peaks`, `gather` | Corners vote along diagonals toward the center. Strong intersections give candidate quadrilaterals. |
| F5 | `complete`, `trace` | Border lines and timing cells can locate missing corners. The curvature of the inner edge gives a first lens estimate. |
| F6 | `score`, `pick` | Compare the timing track across orientations and ring sizes, with and without lens correction. Keep the best fit. |
| F7 | `nodes`, `refit` | Match border samples to the known pattern and refine the perspective transform. |
| F7 | `anch_sums`, `anch_find`, `anch_refit`, `anch_fit` | Find the interior anchors, refine the lens model and estimate local displacement, shading and gain. |
| F8 | `word` | Read the 48-bit format word and recover the picture size, six packet counts and sender clock. |

The first search uses levels 2 through 4. [`redo`](slang/src/redo.slang) schedules the finer
level 1 only for images in which that search missed the square. Every candidate still
has to match the timing track. A weak format word can also rule out a promising match.

The three rings carry 16, 32 or 64 Reed–Solomon symbols. Six symbols hold the information.
[`word`](slang/src/word.slang) ranks the readings by confidence, solves for candidate
words, rejects out-of-range values and scores the remaining candidates against the cells.

### Recover packets

| Stage | Kernels | Result |
| --- | --- | --- |
| B1 | `gate` | Group accepted frames by picture size and set the work counts for subsequent stages. |
| B2 | `pass1`, `reduce`, `pass2` | Sample through the fitted map, remove slow changes in brightness and retain the useful part of the spectrum. |
| B3 | `tnoise`, `talign`, `tsoft`, `tblocks` | Estimate noise, correct the sampling offset and assign a confidence to each reading. Skip blocks with too little usable signal. |
| B4 | `tldpc` | Decode each remaining block, verify its CRC-64 and append successful packets to the output. |

The [decoder design](back/DESIGN.md) gives the buffer layouts, equations and verdicts.
The CPU reads the results once per batch. It never needs to fetch a rectified image or
decide which picture size to launch between stages.

### Batch size and latency

[`front.cpp`](../core/dec/front.cpp) keeps two batches in flight. A staging ring with
four more slots than the maximum batch size lets the caller release each capture after
upload. Work starts with the available frames, so a large maximum needn't delay a single
frame while the rest of a batch fills.

Memory, texture layers and buffer sizes set the initial ceiling. The generated plans
support 1, 2, 4, 8, 16 or 32 frames. The controller skips first-use timings for each lane
and then watches elapsed time. A batch over 400 ms, or three consecutive batches above
90% of that limit, halves the target. Sixteen consecutive batches with room to double
can raise it again, up to the ceiling.

## Device selection

Linux, Windows and Android use Vulkan. macOS uses Metal. The browser can run WGSL
through WebGPU. The [build guide](../../docs/build.md#generate-gpu-assets) explains
how to generate the assets for each platform.

- [`plan.h`](../core/dec/plan.h) names the models and shader variants.
  [`build.cpp`](../core/dec/build.cpp) builds layouts, tables and dispatch recipes
  from the codec and trained weights. [`gen.mjs`](../gen/gen.mjs) compiles them
  into a matching set of assets.
- The native decoder tries compatible variants on known frames. Variants differ in
  network arithmetic (`int8`, `f16` or `f32`) and use of subgroup operations (`-sg`).
  Device limits also constrain workgroup shapes. The selection cache is `gpu-forms.json`.
  Automatic selection can use the CPU when no hardware variant works. An explicit GPU
  request reports a failure.
- The [web worker](../../lizard-web/engine-worker.mjs) can start on WebAssembly while
  it tests the WebGPU decoder. Receiving on WebGPU needs `out/web/tree.tar`. The sender
  has its own [generated WGSL module](send_wgsl.mjs).

## Checks

After generating the assets and configuring the [Linux preset](../README.md#linux),
run these commands from `liblizard/`.

```sh
cmake --build --preset linux --target tx_check lizard_gpu_check
LIZ_ASSETS=out build-native/linux/core/tx_check whcheck 133m 240 249
build-native/linux/core/lizard_gpu_check info
```

The sender check uses a synthetic 133 MiB file, 240 frames and 249 packet positions
per frame. It compares GPU output with the CPU schedule and bytes. Set `LIZ_VK_DEVICE`
to a substring of the Vulkan adapter's name to select a device.

For a receiver check, substitute the path to a [recording](../../docs/using-lizard.md#record-a-replay).

```sh
LIZ_OUT=out build-native/linux/core/lizard_gpu_check replay ./capture.lizard
LIZ_OUT=out build-native/linux/core/lizard_gpu_check xcheck ./capture.lizard
```

`replay` reports detected squares, accepted words, verified packets and GPU time.
`xcheck` runs alternative LDPC kernels on identical input and compares their decisions
and iteration counts. When comparing the CPU and GPU decoders as a whole, measure
verified bytes and elapsed time on the same recording. Include a capture with no code
as a negative control. The two finders can legitimately choose different corners.

For WebGPU, use the [browser checks](../../docs/build.md#check-the-web-app).
