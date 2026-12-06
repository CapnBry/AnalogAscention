# The radio: what AnalogAscention uses inside the AR8030

The Caddx Ascent VRX Pro pairs a Rockchip RK3568 host (four Cortex-A55 cores, Linux / fpvOS) with an Artosyn AR8030
radio on an internal USB link. The AR8030 is built for an OFDM digital video link. It has no analog video receiver
and no documented raw-sample interface. This page summarises what the project has measured and reverse-engineered
about the radio, as far as the analog receiver depends on it.

How to read the labels:

- **[measured]**: seen on the box (the development unit), with the radio running one of this project's images.
- **[source]**: read in the Open8030 source or in the radio's own code.
- **[inferred]**: our reasoning from the above, not checked directly.
- **[open]**: not known.

Register offsets below are relative to the baseband register block ("BB", 4 KiB at 0x0a110000 in the radio's
address space). They are given so that the code in `firmware/` and `engine/` can be followed; they are the
project's own findings and are not vendor documentation.

## 1. The chip as used

| Item | What we know |
|---|---|
| CPU | one 32-bit RISC-V core (T-Head E9xx class), 400 MHz [measured: cycle counter against the timer] |
| RAM | 1 MiB at 0x00200000; the radio image (code, data and the sample buffer) is loaded at 0x204000 [measured] |
| Firmware | [Open8030](https://github.com/gehee/Open8030) (Zephyr-based, MIT) plus this project's patch (`firmware/`) |
| Loading | the host uploads the image into RAM over USB at every radio start. The radio's own flash is not used (the board boots it from USB), so nothing is ever written to it [measured] |
| USB | USB 2.0 device. On the host, the RK3568's EHCI controller limits the link to about 44.6 MB/s [measured]. The standard path uses about 17 MB/s, the DMA path about 33 MB/s |
| Host requests | small vendor requests over USB: stream on/off and mode, filter, gain, masked register writes, line timing, register reads. Replies are avoided during streaming, because each reply costs the stream about three video lines [measured] |

## 2. The receive chain

```mermaid
flowchart LR
    A[Antenna A] --> FA[LNA, mixer, ADC<br/>chain A]
    B[Antenna B] --> FB[LNA, mixer, ADC<br/>chain B]
    LO[Synthesizer<br/>shared LO] -.-> FA
    LO -.-> FB
    FA --> SW{{antenna swap<br/>BB+0x208 bit 2}}
    FB --> SW
    SW --> NA[DC notch] --> CA[channel filter<br/>code 3 or 4] --> RA[FIR + resampler] --> TA[(tap A<br/>BB+0xe78)]
    SW --> NB[DC notch] --> CB[channel filter] --> RB[FIR + resampler] --> TB[(tap B<br/>BB+0xe74 high half)]
```

- **Two independent receive chains** [measured, plus teardown]. Each antenna port has its own front-end parts and
  its own receive chain; there is no shared RF switch. Chain A is fed by the box's right antenna port. Both chains
  share one synthesizer and one sample clock: the two taps are coherent (correlation 0.96 - 0.99, no frequency
  offset, relative delay 0 ± 25 ns) [measured].
- **Tuning** [measured, source]. A 5-byte PLL word per receive user: VCO = (N + frac / 2^24) x 40 MHz, LO = VCO /
  2^(k+1). The analog receiver places the LO a little below the channel (3 MHz in the wide filter, 1 MHz in the
  narrow one) so the carrier stays off the DC notch, and the host's AFC keeps the received sync tip at a fixed
  offset above the LO. The menu covers 4900 - 6000 MHz; the PLL itself tunes far wider. The front end's response
  across the band has not been characterised [open].
- **Gain** [measured]. One gain "hint" byte for the analog receive step (about 1.05 dB per count, saturating at 97);
  the hardware applies it at each restart of the receive step, and a status register shows each chain's resulting
  LNA state and attenuation. The host runs the gain loop.
- **DC notch** [measured]. A narrow notch (about -20 to -30 dB, a few hundred kHz wide) at the LO, before the
  channel filter. No control for it was found. This is why the LO sits below the channel.
- **Channel filter** [measured]. Selected by a 3-bit bandwidth code in the analog step's receive word
  (BB+0x9f8 bits 10..8). Measured -6 dB edges on the sample stream:

  | Code | Edge | Native rate at the tap | Used as |
  |---|---|---|---|
  | 0, 1 | ±1.5 MHz | 11.2 MS/s | - |
  | 2 | ±2.75 MHz | 11.2 MS/s | - |
  | 3 | ±5.0 - 5.1 MHz, flat to ±4.9 MHz | 11.2 MS/s | **narrow** filter |
  | 4 | ±8.85 MHz | 22.4 MS/s | **wide** filter (default) |
  | 5 | wider than ±16 MHz | 44.8 MS/s | - |

  Earlier documents gave the narrow edge as ±4.3 MHz; that figure was an artefact of the folded CPU-read stream.
  The wide filter passes both colour sidebands (the NTSC subcarrier is at 3.58 MHz, PAL at 4.43 MHz) and keeps
  the colour; the narrow filter, with the LO offset it needs, passes only one sideband, so the narrow picture is
  shown in black and white.
- **After the filter** [measured]. A programmable symmetric FIR and a resampler (shared by both chains) bring the
  stream to the native tap rate in the table. The FIR is real and symmetric, so it cannot shape the two sides of
  the spectrum differently.
- **Sample format** [measured]. Complex baseband, 8-bit I in the low byte and 8-bit Q in the high byte of a 16-bit
  word, with a small fixed DC offset per chain. The radio does no demodulation of its own in this mode. The spectrum
  is inverted against RF. One unit showed I 3.6 % larger than Q and 4.2 degrees off quadrature.

## 3. The sample taps

The radio has no capture RAM, debug bus or DMA request that carries I/Q samples [measured: searched]. The only way
to get samples is to read the chains' tap registers, which hold the newest sample:

| Tap | Where | Note |
|---|---|---|
| chain A | BB+0xe78, low 16 bits | |
| chain B | BB+0xe74, high 16 bits | needs a 32-bit read. A 16-bit read at 0xe76 returns chain A, which is why every image before 2026-12-02 received on one antenna only |

The two taps are not latched together, so the two chains cannot be sampled at the same instant [measured].

## 4. Reading the taps: two paths

### Standard path: the radio CPU reads in a loop

Shipped in every release (`firmware/open8030-analog.patch`).

- The radio's CPU reads the tap in a tight loop: about 46 cycles per read for chain A, 48 when chain B or both
  chains are read, so **about 8.6 - 8.7 million reads a second** [measured]. On the wide filter's 22.4 MS/s
  stream the reads are two or three native samples apart; the host resolves which from the stamps.
- Every 15 reads the loop writes a cycle-counter stamp, so the host knows the exact time of every read.
- The loop has to pause now and then to flush its buffer and hand USB frames over. The host sends the radio the
  video's line timing, and the radio places every pause (about 2.6 µs) inside a line's horizontal blanking, on a
  fixed lattice, so no picture content is lost. One USB frame carries six video lines.
- The receive step restarts once per field, leaving a hole of about one line; the host keeps that hole inside the
  vertical blanking interval.
- Diversity: in each pause the loop reads the other chain twice, compares levels and continues on the stronger
  chain (see [DIVERSITY.md](DIVERSITY.md)).

### DMA path: the radio's DMA controller reads

The default sample path on `main` (`firmware/open8030-analog-dmadiv.patch`, stream mode 59 with antenna
diversity; `open8030-analog-dmawide.patch`, mode 43; `open8030-analog-dmastream.patch`, the first, narrow-only
version in 0.1.0-beta4; see [ROADMAP.md](ROADMAP.md)).

- The radio has a general-purpose AHB DMA controller. Run memory-to-memory from the fixed tap address into a ring
  in RAM, it reads **a tap every ~24.7 cycles: about 16.2 million reads a second** (16.4 with 16-bit items), about
  twice the CPU loop. The limit is the bus bridge to the baseband registers [measured].
- At codes 0 - 3 that is faster than the 11.2 MS/s native rate, so every native sample is seen (about 31 % read
  twice; the host removes the repeats). At code 4 the DMA sees about 73 % of the 22.4 MS/s native samples, at
  known positions [measured].
- No pauses are needed: a ring of linked blocks runs without end (20 minutes of chain A: no gap, no lost sample).
  Block changes cost about 96 cycles. The radio CPU only services the ring and USB: with the DMA writing straight
  into USB frame buffers that is about 17 - 36 % of its time, depending on the image [measured].
- The tap gives no DMA request, so the DMA cannot be paced by the sample clock. A later image paces it with a
  borrowed peripheral handshake to get bursts on an exact 24-cycle grid (about 14.8 M reads/s), which makes the
  read times predictable from the clock alone [measured].
- Two DMA channels share the same total rate, alternating in runs of 16 items, so both chains still cannot be read
  at the same instant [measured]. Chain B at full rate would need 32-bit items, about 66 MB/s, more than the USB
  link carries.
- Time stamps: each block carries its sample index and a stamp from a 100 MHz counter locked to the radio clock;
  the host rebuilds the native sample index of every read from them (`docs/DECODER_INTERFACE.md` on the development
  branch describes the guarantees).

## 5. Switching antennas

- **The swap bit** [measured, 2026-12-06]. BB+0x208 bit 2 swaps the two chains at the taps: with it set, tap A
  carries antenna B and tap B carries antenna A. It is set and cleared with one masked register write.
- **Timing** [measured]. The change reaches the tap 1.8 µs after the write in the wide filter (3.9 µs in the narrow
  one, because the swap acts before the channel filter). The edge is one or two samples wide, with no bad samples
  and no lost DMA reads. The only visible artefact is one carrier-phase jump, a one-sample spike after FM
  demodulation.
- **Placing it in the picture** [measured]. The host sends the radio its line timing ten times a second, corrected
  for the measured offset between the host's time axis and the radio clock. The radio then writes the swap bit so
  that the step lands in the sync tip, where the picture carries no content: in a test that forced a switch every
  unit, the steps landed 2.0 - 3.5 µs after the sync edge and the capture card showed no torn rows; without the
  line timing a dotted line runs across the picture.
- **Measuring the other antenna**. With the swap, tap B always shows the antenna that is not selected, so two
  register reads now and then give its level without leaving the selected antenna.
- **No combining** [measured]. The radio has no time-domain combiner and the taps are not latched together, so
  the analog receiver can only select one antenna at a time. (The HD mode combines antennas per OFDM subcarrier,
  after the FFT, which does not apply to an FM video signal.)

## 6. Why there is no sound

The FM sound subcarrier sits 6.0 or 6.5 MHz from the video carrier. On the standard path the irregular 8.7 M
reads a second leave about 4.3 MHz of usable baseband, and the subcarrier folds into the picture; no tone could be
recovered [measured]. The DMA path's wider stream has not been evaluated for sound [open].

## 7. What is still unknown

- The receive step sometimes stops restarting, which freezes gain and tuning until the host restarts it. The
  engine detects this and recovers; the trigger is unknown.
- The ADC itself (resolution, rate) is undocumented.
- Absolute level calibration (dBm) of the tap and of the radio's energy register.
- The narrow filter's stop band 5 - 9 MHz off centre, and possible synthesizer spurs in narrow mode.
- Whether the radio's boot-time I/Q and LO calibrations are valid for the analog receive step.
- Which connector feeds chain B (very probably the left one).
- A one-second read-rate dip seen about once a minute in the newest DMA images.

## 8. Notes for anyone experimenting

- Some reads crash the radio: a 32-bit read at BB+0xe76, reads of a UART receive register, and wide reads across
  the DMA controller's register block. A crashed radio needs a radio restart (leaving analog mode does that).
- The images are loaded into RAM only; a bad image is gone at the next radio start.
- The vendor's radio configuration files and firmware are not part of this repository and must not be added to it
  ([THIRD_PARTY.md](THIRD_PARTY.md)). The analog radio config is generated on the box from the box's own HD config.
