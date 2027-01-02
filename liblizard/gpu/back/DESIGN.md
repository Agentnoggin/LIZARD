# From a registered square to verified packets

The [front half](../README.md#receiving) finds a square in the camera image and reads its
border. The back half takes that coordinate map and the decoded format word and returns
packets that passed CRC-64. It also reports how far each block got. The transfer layer
on the CPU can use a good packet even if every other block in its frame failed.

For the wire format, start with the [illustrated guide](../../../docs/format.md).
For the implementation, follow [`backHalf` in build.cpp](../../core/dec/build.cpp)
through the [Slang kernels](../slang/src/). The section numbers below also appear
in shader comments.

## 1. Work per frame

Here a **frame** is one square. A **block** is one LDPC codeword. It protects a
376-byte **packet** and an eight-byte CRC. Together they occupy
3,072 information bits, or 24 columns of 128 bits each.

| Stage | Unit of work | Output |
| --- | --- | --- |
| Gate | Batch | Accepted frame lists and dispatch sizes |
| Transform | Four columns, then one frequency row | Complex coefficients in the useful half of the spectrum |
| Soft decisions | Eight sub-channels at a time, with frame-wide fits | Signed confidence values, pilot measurements and a quality estimate per block |
| LDPC and CRC | One workgroup per block | Verdict, iteration count and any verified packet |

A sub-channel contains 322 complex coefficients. Positions 0 and 160 carry the count
and reference pilots. The other 320 supply two real components each, so the layout
counts **640 data slots** per sub-channel. Each slot holds one component.
QPSK maps two bits to a complex point. The 8-PSK tiers map three.

| Tier, in frequency order | Encoded bits per block | Data slots per block |
| --- | ---: | ---: |
| 8-PSK 4/5 | 3,840 | 2,560 |
| 8-PSK 2/3 | 4,608 | 3,072 |
| QPSK 6/7 | 3,584 | 3,584 |
| QPSK 3/4 | 4,096 | 4,096 |
| QPSK 2/3 | 4,608 | 4,608 |
| QPSK 1/2 | 6,144 | 6,144 |

Each version adds 16 sub-channels. The six block counts must fill the available slots
exactly. At version 96 the densest layout fits 384 blocks. The format word selects
the layout independently for each frame. Ring size determines the geometry of the
border and anchors, while bandwidth determines the transform size.

| Picture side in samples | 384 | 512 | 768 | 1,024 | 1,152 | 1,280 | 1,536 | 1,600 | 1,728 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Maximum sub-channels | 64 | 128 | 304 | 560 | 704 | 880 | 1,264 | 1,376 | 1,536 |

## 2. The gate and working buffers

[`gate.slang`](../slang/src/gate.slang) runs one workgroup. It clears the counters,
verdicts, iteration counts and result count. It then lists frames that have a valid
map, an accepted format word, an available picture plan and a layout that fills
the picture. A missed frame contributes no work to the transform.

The front half writes `sel = (ring, 1 + g.x, pictureSlot, g.y)`. The two configuration
words are an internal representation of the decoded layout. They differ from the
48-bit index transmitted in the border. [`cfg.slang`](../slang/src/lib/cfg.slang)
unpacks them as follows.

| Word | From least to most significant field |
| --- | --- |
| `g.x` | QPSK 1/2, 2/3 and 3/4 counts, then version, eight bits each |
| `g.y` | 8-PSK 4/5, 8-PSK 2/3 and QPSK 6/7 counts, nine bits each |

For capacity `B`, `LISTS` starts with one count and space for `B` frame indices per
picture size. Seven more words per frame hold width and height, `g.x`, the row limit,
ring, an entry in the list of all accepted frames, and `g.y`. Width and height are
interleaved. The remaining fields occupy separate arrays.

`ARGS` contains four indirect dispatch triples per picture size for the two transforms,
the reduction and soft processing, followed by one triple per tier. Nine sizes and six
tiers take 126 words, or 504 bytes. Frames sharing a picture size can have different
row limits. Each dispatch covers the largest requirement in its group and a workgroup
outside its frame's range returns before the first barrier.

| Buffer | Contents |
| --- | --- |
| `PART` | Three partial sums and the mean for each column |
| `COEF` | Two four-float vectors per frame containing the fitted surface coefficients |
| `Y` | Column transform, contiguous in the horizontal direction for the row pass |
| `S` | Complex coefficients on the compact half-disc |
| `EP` | Four floats per sub-channel, reused as the pilot fit progresses |
| `L` | 160 words per sub-channel, four signed eight-bit readings per word |
| `BLK` | A floating-point estimate and a decline flag per block |
| `PILOT` | Two readings and their standard errors per frame, followed by the array of two-component shifts |
| `V`, `ITS` | Verdict and signed iteration result per block |
| `BCOUNTS` | Eight counters per frame, listed in section 9 |
| `REC` | One count followed by compact records for verified packets |

## 3. Transform and brightness correction

The camera may see one side of the screen as brighter than the other. A smooth
brightness gradient can drown out the lowest frequencies. The decoder estimates
that gradient while sampling the picture, then removes it in the frequency domain.
This saves a full read and write of the sampled image.

For a picture of side $n$, define two centered one-dimensional functions.

```math
c_i=\frac{2i+1-n}{n},\qquad
q_i=c_i^2-\frac{1}{n}\sum_{j=0}^{n-1}c_j^2
```

The five basis images are $c_x$, $c_y$, $c_x c_y$, $q_x$ and $q_y$. They are mutually
orthogonal on the square grid. Each coefficient is the dot product of the sampled
image with its basis image divided by the squared norm of that basis.

1. [`pass1`](../slang/src/pass1.slang) samples four columns per workgroup as described
   in section 10. For each column it accumulates the sum of luma, its dot products
   with the two vertical bases, and its mean. Subtracting the mean keeps the DC term
   out of half-precision storage. Two real columns share a complex Stockham FFT.
2. [`reduce`](../slang/src/reduce.slang) combines the column sums across the image.
   The horizontal bases depend only on column index, so the reduction has everything
   it needs to fit all five terms.
3. [`pass2`](../slang/src/pass2.slang) transforms the retained rows across the image.
   It uses the column means for the zero-frequency row. It subtracts the fitted
   surface using the precomputed transforms of the two bases.

For example, if $C$ is the transform of the linear basis, the cross term contributes
$p_{xy} C_u C_v$ at frequency $(u,v)$. Terms that depend on only one coordinate
contribute only on the corresponding frequency axis. The constant component carries
no payload.

Real input gives conjugate symmetry. Keeping one half-disc suffices. The shader stores
the corrected transform scaled by $1/n^2$. `UV` maps each coefficient in sub-channel
order to an index in `S`. `UC` gives its signed horizontal and vertical frequencies.
The same tables serve all layouts at that size. `Y` and `S` use half or full precision
according to the plan.

## 4. From coefficients to soft decisions

### Estimate noise once per sub-channel

[`tnoise`](../slang/src/tnoise.slang) uses 32 lanes per sub-channel. It multiplies
the stored coefficients by $n$ before taking moments in single precision. This keeps
small fourth powers representable. Rotation and sign changes preserve magnitude, so
this step can precede alignment and whitening.

For the rescaled samples $y$, let $m_2$ and $m_4$ denote the means of $|y|^2$ and
$|y|^4$ over all 322 coefficients. The estimated signal power, noise power and
soft-decision scale in these units are

```math
A^2=\sqrt{\max(2m_2^2-m_4,0)},\qquad
N=\max(m_2-A^2,0.02m_2),\qquad
k=0.7\frac{2\sqrt{2A^2}}{N}.
```

The quality estimate is $J(A^2/N)$, with $J(g)=0$ for nonpositive inputs. For positive
inputs the approximation is

```math
J(g)=\left(1-2^{-0.3073(2\sqrt{g})^{1.7870}}\right)^{1.1064}.
```

When noise power is zero the shader writes zeros. Otherwise it saves the estimate,
the scale adjusted for the original units of `S` and the inverse noise power in `EP`.

### Align the grid and remove whitening

[`talign`](../slang/src/talign.slang) uses the two pilots in each sub-channel to
estimate a common horizontal and vertical sampling offset. It fits the shift twice,
first at the original coordinates and then around the first estimate. Weighting by
inverse noise power limits the influence of glare. The shader rotates the pilots
back and leaves `EP` holding the quality, count pilot, reference pilot and scale.

[`tsoft`](../slang/src/tsoft.slang) applies the same rotation to the data and reverses
the whitening signs. It scales each axis, clamps it to the range from −10 to 10,
multiplies by eight and rounds ties to even. Two complex points fit in one word.
The 8-PSK tiers use a quarter of the scale here. Their three bit likelihoods are
computed later by `psk8Llr` from the two stored components.

### Summarize each frame

[`tblocks`](../slang/src/tblocks.slang) combines the count pilots separately for
even and odd sub-channels and normalizes both against the reference pilots. It
also reports the uncertainty of each ratio. These readings feed the
[camera timing controller](../../../docs/phase-lock.md). A missing group produces
an undefined reading, so it cannot masquerade as a confident zero.

## 5. Which blocks merit a decode?

A block can straddle sub-channel boundaries. Its quality is the mean of the
sub-channel estimates weighted by how many of its slots fall in each one.
For $k$ information bits and $n_t$ transmitted bits the decoder declines a block
when its estimate is below $0.2k/n_t$. The cutoff is 0.15 for the 3/4 code.

This decision saves a workgroup from running LDPC on a weak block. A block above
the cutoff still has to satisfy every parity check and the CRC. The threshold
applies to one block, so a poor region leaves the rest of the picture usable.

## 6. LDPC decoding

[`tldpc`](../slang/src/tldpc.slang) runs one dispatch per tier and one workgroup per
codeword. The inverse bit map gathers soft readings into codeword order. The two
8-PSK tiers compute their bit likelihoods during this gather.

The parity-check matrix consists of cyclic shifts of size 128. The decoder sweeps
its block rows in alternating directions. Each layer updates the posterior values
immediately, so the next layer sees the new information. For each check, the smallest
and second-smallest incoming magnitudes suffice to produce every outgoing message.
The sign excludes the destination bit's own sign.

The integer min-sum update uses a normalization of $13/16$. Check messages saturate
at magnitude 127 and posterior values at 8,191. A population count on the parity
results gives the number of failed checks after each iteration. Zero advances the
block to CRC verification. The limit is 30 iterations.

The three shader variants differ in how workgroup memory holds the posterior values.
One packs two 16-bit values in a word and uses atomic updates. The others use separate
32-bit or 16-bit elements. The [`xcheck` tool](../README.md#checks) compares forms
on the same soft readings.

### Smart decoding

After an unsuccessful iteration, the optional learned stopping rule estimates whether
further work is worthwhile. It can abandon a block. It has no way to accept one.

The network receives six values. Four describe the number of unsatisfied checks
now, at the best iteration so far, at the first iteration and at the previous one.
The last two are the iteration number and the growth of the posterior magnitudes.

```math
S_t=\sum_i\min(|L_{i,t}|,1016),\qquad
g_t=\min\left(65535,\left\lfloor\frac{256S_t}{S_1}\right\rfloor\right).
```

If $S_1=0$, the growth input is 256. Two hidden ReLU layers produce a score.
A score below the trained threshold stops the workgroup. [`plan.h`](../../core/dec/plan.h)
selects the [weights](stop/) by check count, so both 2/3 tiers share a model.
The training target allowed one lost recoverable block per thousand on the validation
channel. A camera with different noise or blur may give a different tradeoff.

## 7. CRC and result records

A clear syndrome establishes that the bits form a codeword. The decoder still has
to check the packet. [`crc64.slang`](../slang/src/lib/crc64.slang) splits the 376
bytes into 94 four-byte contributions. Precomputed powers account for the bytes
following each contribution. Their XOR gives the CRC to compare with bytes 376
through 383, stored most significant byte first.

| `V` | `ITS` | Meaning |
| ---: | ---: | --- |
| 0 | 0 | No block ran in this slot |
| 1 | Positive | Passed parity and CRC |
| 2 | −2 | Below the quality cutoff |
| 3 | −3 | Learned stop |
| 3 | −1 | Iteration limit |
| 4 | Positive | Passed parity, failed CRC |

A verified block reserves a record by atomically incrementing `REC[0]`. Records
can arrive in any order. Each occupies 96 words, or 384 bytes.

| Word in record | Contents |
| --- | --- |
| 0 | Frame index in the low 16 bits and block index in the high 16 bits |
| 1 | Iterations used |
| 2–95 | The 376 packet bytes, including the transfer header |

The on-screen block and the result record happen to have the same length. The record
replaces the eight CRC bytes with eight bytes of metadata. The indices describe the
capture. The packet ID and chunk number live inside the packet itself.

## 8. Where the tables come from

| Data | Source |
| --- | --- |
| Version, six counts, layout enumeration and clock | [`fmt.c`](../../src/fmt.c) |
| Ring geometry and sample positions | [`layout.c`](../../src/layout.c) |
| Spectrum, pilots, whitening and tier mapping | [`lizard_phy.c`](../../src/lizard_phy.c) |
| Parity checks and bit maps | [`ldpc.c`](../../src/ldpc.c) and [`codes.h`](../../core/dec/codes.h) |
| FFT plans, basis transforms, row limits, CRC powers and bindings | [`build.cpp`](../../core/dec/build.cpp) |
| Model paths and device limits | [`plan.h`](../../core/dec/plan.h) |

The native host builds the tables from the codec. [`sim/ob.mjs`](../../sim/ob.mjs)
exposes the shapes and positions for experiments. When the format changes, regenerate
the [GPU assets](../../../docs/build.md#generate-gpu-assets) together so the host
and shaders agree on the same layout.

## 9. Submitting a batch and reading it back

[`front.cpp`](../../core/dec/front.cpp) schedules the search, registration, word
reader and back half together. Two lanes can be in flight. Each owns its writable
buffers. Both share immutable tables and model weights. The gate resets output
state before the indirect dispatches, so a frame skipped this time cannot inherit
a result from the previous use of the lane.

`BCOUNTS` holds eight words per frame in this order.

| Index | Count |
| ---: | --- |
| 0–2 | Columns transformed, rows transformed and coefficients stored |
| 3–5 | Blocks attempted, verified and written to the result buffer |
| 6–7 | Sub-channels processed and total LDPC iterations executed |

For a lane of capacity $B$ and at most $M$ blocks per frame, the record capacity is
$BM$. The back half reserves the following readback space, rounded up to eight bytes.

| Contents | Bytes |
| --- | ---: |
| `REC` count and record space | $4+384BM$ |
| `V` and `ITS` | $8BM$ |
| `BCOUNTS` and `PILOT` | $56B$ |

The host gets this data with the batch results in one readback. Comparing the three
block counts distinguishes a weak capture from a full result buffer. The large
transform and soft-decision buffers stay on the device.

## 10. Sampling inside the first transform

Each output sample corresponds to a point inside the ring. With picture span $s$,
margin $m$ and transform side $n$, sample $i$ lies at $m+(i+1/2)s/n$ on either axis.
The same transform can therefore read more than one ring size.

[`pass1`](../slang/src/pass1.slang) combines the perspective transform, fitted lens
distortion and a cubic Hermite mesh of local anchor residuals. It evaluates the full
mapping at the outer columns of a four-column group every eight rows, then interpolates
between those nodes. The filtered texture lookup clamps to the camera image's outer
texel centers.

The anchors are useful registration marks, but their sharp edges would spread energy
across the spectrum. The sampler fills their footprints with the local shading estimate
and applies the fitted gain before accumulating the column sums. Those same samples
enter the FFT immediately. There is no intermediate rectified picture to allocate,
write or sample again.
