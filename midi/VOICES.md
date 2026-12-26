# Hardware voices of the Audigy 2 (ZS)

The facts that `voice.c` and `convert.c` are written from. Tags such as L-reg are explained in
[FACTS.md](../FACTS.md), and these are new:

| Tag | Source |
|---|---|
| **L-emux** | Linux kernel, `sound/pci/emu10k1/emu10k1_callback.c`, `memory.c`, `emupcm.c` and `sound/synth/emux/*` (order of the steps, page table, tables of times) |
| **awesfx** | awesfx by Takashi Iwai, `awelib/awe_parm.c` (units of the AWE32 chip, from Creative's developer information) |
| **SF2** | SoundFont Technical Specification 2.04 |
| **FS** | FluidSynth: E-mu's cards only use 40 percent of the initial attenuation |

Only facts were taken from these sources: addresses, values, units and the order of steps.
Section 6 lists what was measured on the real card. The other values weren't measured one by one.

## 1. Sample memory

| Fact | Source |
|---|---|
| Register 0x40 holds the physical address of the page table: 8192 entries of 4 bytes, one for each 4 KB | L-reg |
| Entry = physical address × 2 + number of the page. With HCFG bit 18, the table has 4096 entries and there is no × 2 | L-reg, L-emux |
| After `SBEINIT`, all entries point to the same 4 KB | seen with MIDPROBE |
| Addresses of voices count samples, so 16 bit samples can use all 32 MB with 24 bits | L-reg |
| Samples are signed with 16 bits | L-reg |
| Registers 0x0C and 0x0D remember the last pages of a voice. Set them to an unused page with the number 0x1FFF before a start and after a change of the table | L-reg, L-emux |

## 2. Starting a voice

The register number goes to bits 16-27 and the voice to bits 0-5 of the index port.

| Step | Registers | Source |
|---|---|---|
| 1. Stop it | 0x12 = 0, 0x03 and 0x02 = 0x0000FFFF, 0x01 = 0, 0x00 = 0 | L-emux |
| 2. Buses | 0x7E: A to D, 0x7C: E to H, one byte each. 0x7D: levels of E to H | L-reg |
| 3. Pitch, envelopes, LFOs, filter | 0x18, 0x10, 0x11, 0x13 to 0x17, 0x19 to 0x1D | L-emux |
| 4. Loop | 0x06: start and 0x07: end, with the levels of buses C and D in the upper byte | L-reg |
| 5. Filter memory | 0x04 = 0x05 = 0 | L-emux |
| 6. Address | 0x08: start + 64 - 3, because the voice reads 64 samples ahead and the interpolation needs 3 more. Bits 25-27 select the interpolation, bits 28-31 the resonance | L-reg, L-emux |
| 7. Empty the cache | 0x09 = 64 << 25 | L-emux |
| 8. Volume and filter | 0x03: target, 0x02: current value | L-emux |
| 9. Go | 0x01: speed and levels of buses A and B, 0x00: speed, then 0x12 with bit 7 | L-emux |

- Releasing a key: 0x16 and 0x12 with bit 15 and the release time (L-emux).
- Changes while a voice plays: attenuation 0x19, pitch 0x18, levels of both sides in the lower
  half of 0x01, vibrato 0x1D (L-emux).
- Registers 0x58, 0x5C and 0x66 (voices 32 to 63: one higher) have a bit for each voice:
  interrupt at the loop, stop at the loop, interrupt at the half. They must be 0 (L-reg).
- Interpolation: 0 up to a pitch of 0xE3FF, then one more for each 0x400 (L-emux).

## 3. Units

| Value | Unit | Source |
|---|---|---|
| Pitch (0x18) | 0xE000 = 48000 Hz, 0x1000 = one octave | L-reg |
| Speed (0x00, 0x01) | 0x4000 = 48000 Hz, linear | L-reg |
| Attenuation (0x19, lower byte) | 0.375 dB | L-reg |
| Filter (0x19, upper byte) | (cents + 15) / 29 - 153, where 0 cents are 8.176 Hz. 0xFF is open | awesfx |
| Resonance | 1.5 dB | awesfx |
| Sustain (upper byte of 0x12, 0x16) | 127 = full, one step is 0.75 dB | L-reg |
| Depth of the second envelope (0x1A) | ±128 = 1 octave of pitch, 6 octaves of the filter | L-reg |
| Depth of LFO 1 (0x1B, 0x1C) | ±128 = 1 octave of pitch, 3 octaves of the filter, 12 dB of volume | L-reg |
| Depth of LFO 2 (0x1D) | ±128 = 1 octave of pitch | L-reg |
| Frequency of the LFOs | 0.039 Hz | L-reg |
| Levels of the buses | not linear. For a part p of the sound: 255 × (1 - (1 - p)³) comes close to the table of Linux | L-emux |

## 4. Times

| Value | Unit | Source |
|---|---|---|
| Delay (0x10, 0x13, 0x14, 0x17) | 0x8000 - n: n × 0.666 ms | L-reg |
| Hold (upper byte of 0x11, 0x15) | 127 - n: n × 88.2 ms | L-reg |
| Attack (lower byte of 0x11, 0x15) | 1 = 10.9 s. Up to 16, the time is 10.9 s / n. After that it halves every 16 steps | L-reg, L-emux |
| Decay and release (lower byte of 0x12, 0x16) | the same with 41.5 s / n for 100 dB | L-reg, L-emux |

The tables of Linux are for the AWE32 with 44100 Hz. The times here are 44.1 / 48 of them, as
L-reg says for attack 1. The measured attack and decay fit this table (section 6).

## 5. Volume

- Velocity: 40 × log10(127 / velocity) dB (SF2, default modulator).
- Initial attenuation of a soundfont: 40 percent of the value (FS).
- MIDI volume and expression: the same curve as the velocity. Pan: up to ±50 percent, added to
  the one of the sound. Modulation wheel: up to 50 cents of vibrato (SF2, default modulators).
- Left and right sounds go to the MIDI buses 4 and 5, which A2CONF plays on all outputs.

## 6. Measured on the real card

With MIDVOICE on an SB0350 after `SBEINIT`:

| What | Register | Expected | Measured |
|---|---|---|---|
| Speed at pitch 0xE000 | 0x18 | 2400 samples in 2400 of the clock | 2400 |
| Volume with attenuation 24 and sustain 127 | 0x19, 0x12 | 5A82 | 52FC, which is 0.75 dB less |
| Attack 11, up to 15/16 of the volume | 0x11 | 929 ms | 946 ms |
| Decay 10, by 36 dB | 0x12 | 1498 ms, and 62 ms for the rest of the attack | 1534 ms |

- The pitch is exact, and both times are right within 3 percent.
- The volume is one step of the sustain level (0.75 dB) lower than calculated.

## 7. Voices that `SBEINIT` uses

Seen on the same card:

- It uses voices 62 and 63 for the sound effects of games, but only from the first effect on.
- It plays MIDI notes with voices 8 and 9.
- A2MIDI uses the voices 16 to 61. `SBEINIT` used none of them in the tests.
- The card can show a voice as running shortly after it was stopped. So A2MIDI recognizes its own
  voices by the address of their samples.
