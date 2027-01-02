# How the camera stays in sync

A display and a camera can both say **60 Hz** and still drift apart. In one Galaxy S26
measurement, the camera started a capture every 16.650 ms while the screen changed pictures
every 16.667 ms. That small difference moves the exposure by about a millisecond each second.

Eventually the camera catches the end of one picture and the start of the next. Their
patterns overlap and fewer packets survive. LIZARD measures the overlap using two known
signals in the picture. It can then tell whether to move the next exposure earlier or later.

[Controller implementation](../liblizard/core/rx/phase_lock.cpp) · [Constants and state](../liblizard/core/rx/phase_lock.h) · [Frame format](format.md)

## Two pilots reveal the direction of drift

Every sub-channel reserves coefficient 0 for a **count pilot** and coefficient 160 for a
**reference pilot**. The reference stays the same. The count pilot changes sign according
to a two-bit frame counter that cycles through 0, 1, 2, and 3. Even sub-channels carry
the low bit. Odd sub-channels carry the high bit.

| Frame counter | 0 | 1 | 2 | 3 |
| --- | ---: | ---: | ---: | ---: |
| Low bit, even sub-channels | 0 | 1 | 0 | 1 |
| High bit, odd sub-channels | 0 | 0 | 1 | 1 |

Consider frame **2**. Its low bit differs from both neighbors, so light from either
neighbor weakens the low-bit reading. Its high bit differs from frame **1** alone.
That second reading tells the receiver how much of the blend came from the previous
picture. On frame **3**, the high bit instead distinguishes the next picture.

The pilots have their own positions. Holding a packet for several display intervals
leaves the counter free to advance on every frame.

## Recover the frame counter

For each sub-channel $j$, let $p_j$ and $q_j$ be the correlations of the received count
and reference pilots with their known symbols. With equal weights, the two readings are

```math
r_0 = \frac{\sum_{j\ \mathrm{even}} p_j}{\frac12\sum_j q_j},
\qquad
r_1 = \frac{\sum_{j\ \mathrm{odd}} p_j}{\frac12\sum_j q_j}.
```

The denominator cancels changes in overall signal level. The implementation weights the
sub-channels by reliability and normalizes each group by its own total weight.

For a clean capture, each reading has magnitude $K$, ideally close to one. A negative
reading means the corresponding bit is set. Using brackets for a condition worth 1
when true and 0 otherwise, the counter estimate is

```math
\hat c = [r_0 < 0] + 2[r_1 < 0].
```

## Estimate how much of each neighbor leaked in

Let $a$ be the previous picture's contribution and $b$ the next picture's contribution.
The current picture supplies the rest. Assume the current picture dominates the exposure
and the display advances one count at a time. Flipping a pilot changes a contribution
from positive to negative, so its effect on the sum is twice its share.

```math
|r_0| = K(1-2a-2b),
\qquad
|r_1| =
\begin{cases}
K(1-2a) & c\ \mathrm{even},\\
K(1-2b) & c\ \mathrm{odd}.
\end{cases}
```

For an even counter, solve for the two shares directly.

```math
a = \frac{1}{2}\left(1-\frac{|r_1|}{K}\right),
\qquad b = \frac{|r_1|-|r_0|}{2K}.
```

For an odd counter, exchange $a$ and $b$. For example, suppose frame 2 has
$K=1$, $|r_0|=0.70$, and $|r_1|=0.80$. The previous frame accounts for 10% of the
exposure and the next for 5%. Moving the exposure later should improve the reading.

## Fit several captures together

One capture is noisy. The controller estimates $K$, $Ka$, and $Kb$ by weighted least
squares over recent captures, using up to about a second of observations. For each
counter bit $\beta$, define $d^-_\beta$ and $d^+_\beta$ as indicators that the bit
differs from the preceding or following capture.

```math
|r_\beta| = K - 2Ka\,d^-_\beta - 2Kb\,d^+_\beta + \varepsilon.
```

The neighboring counters come from their own pilot signs. This lets the fit account for
a repeated or skipped picture. The spread of the pilot measurements across sub-channels
gives each reading a standard error. Its weight is the inverse variance.

## Adjust the exposure

The timing error is $e=a-b$. A positive error means the exposure started too early.
When both neighbors contribute significantly, the controller uses a correction of
$h=Ge$ milliseconds, where $G$ is the learned gain. It waits until the difference is
at least three estimated standard errors.

```math
\sigma_e=\sqrt{\sigma_a^2+\sigma_b^2},
\qquad |e|\geq 3\sigma_e.
```

Android can extend a capture interval. Extending one interval by $h$ shifts all later
captures by that amount. To move earlier by $x$ on a display with period $T_d$, the
controller can delay by $T_d-x$ and land at the same phase in the next picture.
Camera timestamps tell the controller how much of the requested delay actually happened.

Three cases need special handling.

- **Clean capture.** Neither neighbor contributes significantly. Hold the current phase
  and compensate for the estimated drift.
- **One visible neighbor.** The exposure is at the edge of a clean interval. Move away
  from the visible neighbor and use later observations to estimate the interval's width.
- **Deep blend.** If too few readings have reliable signs and the median low-bit magnitude
  falls below 0.35, move a quarter of a period and measure again.

## Learn the drift

The controller compares fits separated by a time $\tau$. Between them it applied a
correction $h$ and followed an assumed drift $p_{\mathrm{line}}$. The observed change
in error constrains both the gain $G$ and the actual drift $p$.

```math
G\,\Delta e-p\,\tau=-h-p_{\mathrm{line}}\,\tau.
```

The controller maintains a joint estimate of gain and drift with their covariance.
It gives uncertain observations less weight and limits the influence of a sudden
change in aim. When several recent observations disagree with the old pace, their
median can replace it. That lets the lock adapt when the user points the phone at
a different screen.

The pilots also correct **spatial** alignment. A small error in the sampling grid
rotates coefficients by an amount that depends on their frequency. Both decoders
estimate this shift and undo it before decoding the packets.

[Camera settings](using-lizard.md#keep-the-camera-in-sync) · [GPU signal processing](../liblizard/gpu/back/DESIGN.md)
