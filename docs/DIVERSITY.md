# Two-antenna reception (diversity)

The VRX Pro has two antenna ports, each with its own receive chain in the AR8030. Analog FPV suffers from fast
fading: as the aircraft moves and turns, the signal at one antenna can drop by 20 dB or more for a few milliseconds
while the other antenna still has it. A receiver that can use either antenna, and switch fast enough, loses the
picture far less often. This page describes how AnalogAscention does that, what was tried, and what was measured.

Labels: **box** = measured live on the development unit; **replay** = real recordings through the decoder;
**simulation** = a fading model. Radio details: [HARDWARE.md](HARDWARE.md).

## What the radio allows

- The two chains share one synthesizer and sample clock; their samples are coherent [box].
- But the two chains' sample taps are separate registers that cannot be read at the same instant, and the radio has
  no combiner in the analog signal path [box]. So **combining** the two antennas (adding them in phase, maximal
  ratio combining) is not possible; the receiver can only **select** one antenna at a time. In theory combining
  would add up to 3 dB over selection with equal antennas; in fading about 1.5 dB [simulation]. Selection gets most
  of the benefit.
- An antenna change in the middle of a picture line shows as a visible step or a dotted line. The change has to be
  placed where the video carries no picture: the horizontal blanking, ideally the sync tip.

## History

| Date | What happened |
|---|---|
| up to 0.1.0-beta3 | analog mode received on **one antenna**. The image's "chain B" read was a 16-bit read that the radio's bus returns as chain A, so every diversity mode read chain A twice. Found and fixed on 2026-12-02 |
| 0.1.0-beta4 | chain B read correctly (high half of a 32-bit read); three schemes on the standard path; **per-line** selection the default |
| development, DMA path | the antenna **swap bit** found in the radio (2026-12-06): one register bit swaps the chains at the taps, so both antennas can be read through the fast tap. The switch is timed into the sync tip from the host's line timing |

## Standard path (release 0.1.0-beta4)

On the standard path the radio's CPU reads the sample tap in a loop and pauses briefly in every line's horizontal
blanking (to hand USB buffers over). Diversity uses those pauses:

| Scheme (SIGNAL > RECEPTION > Diversity) | How it decides |
|---|---|
| FRAME | the other chain is probed once per USB frame (six lines); the next frame is read from the stronger chain |
| LAST-LINE PROBE | as FRAME, probed in the frame's last line pause, so the decision is fresher |
| **PER LINE** (default) | in every line pause, two reads of the other chain against the last two of this one; switch when the other is 25 % stronger (level averaged over about two pauses). The switch happens inside the pause, so it never lands in the picture |

The host gets the chain used after each pause in the frame header and applies that chain's own DC offset.

**Measured on the box** (2026-12-03, NTSC, a shadow moved over the antennas by hand): fields with the picture locked.

<p align="center"><img src="images/chart-diversity-box.png" width="600" alt="Fields locked: per line 88.6 %, per frame 73.7 %, one antenna 20.5 %"></p>

**Replay with emulated fading** (15 dB C/N, 3 to 30 m/s): luma PSNR 27.4 - 28.0 dB with PER LINE, against an
ideal selector's 28.1; FRAME falls from 27.6 to 22.3 dB as the fading gets faster, close to one antenna (21.8 dB).
Per-frame switching only follows slow shadowing; per-line switching also follows fast fading.

Known artefact: a few dots at the picture's left edge in PER LINE (the samples right after a pause), mostly
removed in 0.1.0-beta4, a remainder open.

## DMA path (the default on `main`)

The DMA path reads the tap without pauses, so there is no natural place to switch, and reading chain B through its
own tap needs 32-bit reads that cost the radio about seven times as much (mode 53, tried and set aside: under a
hand-cover test the radio's rule held the weaker antenna and the picture went; a host-side guard was added).

The current design (stream mode 59, radio image `analogascention-dmadiv.img`, the default on `main` since
2026-12-06):

1. **One tap, both antennas.** The DMA reads only tap A. To change antenna, the radio sets or clears the swap bit
   (BB+0x208 bit 2): tap A then carries the other antenna. The change reaches the tap 1.8 µs after the write and is
   one or two samples wide, with no lost reads [box].
2. **Measuring the other antenna.** With the swap, tap B always carries the antenna not in use, so the radio reads
   it once per unit (a DMA block of 2016 reads, about two lines) to know its level.
3. **Deciding.** Before every video line the radio compares the two levels with a symmetric rule and 1.5 dB of
   hysteresis.
4. **Timing.** The host's tracker knows where every line's sync pulse is. Ten times a second it sends the radio
   the line timing, converted to the radio's clock by an offset it measures from the DMA unit stamps. The radio
   writes the swap bit so that the switch lands in the sync tip.

Measured on the box with the antenna forced to alternate at every unit (about 7300 switches a second, far more
than AUTO makes): the switches landed 2.0 - 3.5 µs after the sync edge (median 2.7 µs), 3.8 % of them in the
picture, no dropped frames and no torn rows on the HDMI capture. Without the line timing, switches at random
places in the line show as a dotted line across the picture.

### Simulation: how often the picture is lost

A fading model (two independent Rayleigh-fading antennas with a Jakes spectrum at 5.8 GHz, mean C/N 14 dB each,
outage = time spent under 6 dB C/N), with the radio's measured switch delay and probe pattern:

<p align="center"><img src="images/chart-diversity-outage.png" width="680" alt="Outage against speed for one antenna, the standard path and two DMA designs"></p>

| Policy | outage at 3 / 10 / 30 m/s |
|---|---|
| one antenna | 14.0 / 14.6 / 14.3 % |
| standard path, per line (idealised: true level, one line late) | 2.1 / 2.0 / 2.7 % |
| DMA, first line-timed image (probe at unit start, decide at its end) | 2.6 / 3.3 / 6.1 % |
| DMA, decision before every line, 1.5 dB (current default) | 2.3 / 2.6 / 3.5 % |

At a mean of 10 dB per antenna the pattern is the same: one antenna about 33 %, the standard path 10 - 12 %, the
DMA designs 11 - 15 %. Selection diversity cuts the outage time by a factor of three to six in this model.

### Open

- The hand-cover test of mode 59 on the box (the test that showed the problem with mode 53) has not been run yet.
- The first live runs with the final image show a few dropped frames at some moments and need analysis.
- About 0.3 s after start and after a lock loss there is no line timing yet; switches then happen at unit
  boundaries.
- A one-second dip in the read rate about once a minute in these images is not explained.
- Range and flight tests of diversity against a standard diversity receiver.
