# Hardware fact sheet: Audigy 2 (ZS) outputs under DOS

This sheet lists the hardware facts that A2CONF is written from. It has no code in
it. Every fact has a source, so it can be checked. Hex numbers have a `0x` prefix,
except in the DSP listing in section 8.

## Sources

| Tag | Source |
|---|---|
| **L-reg** | Linux kernel, `include/sound/emu10k1.h` (register definitions and comments) |
| **L-uapi** | Linux kernel, `include/uapi/sound/emu10k1.h` (DSP opcodes, buses, constants) |
| **L-p16v** | Linux kernel, `sound/pci/emu10k1/p16v.h` (register comments) |
| **L-main** | Linux kernel, `sound/pci/emu10k1/emu10k1_main.c` (start-up order, card list) |
| **L-fx** | Linux kernel, `sound/pci/emu10k1/emufx.c` (DSP instruction format, S/PDIF bug) |
| **L-mix** | Linux kernel, `sound/pci/emu10k1/emumixer.c` (analog/digital jack switch) |
| **L-io** | Linux kernel, `sound/pci/emu10k1/io.c` (access to the AC97 codec, sample clock) |
| **L-ac97** | Linux kernel, `include/sound/ac97/regs.h` and `sound/pci/ac97/ac97_codec.c` (codec registers, volume steps) |
| **kX** | kX Audio Driver sources: `driver_hal.cpp`, `driver_p16v.cpp`, `driver_dsp.cpp`, `kxfxlib_da_epilog.cpp`, `8010x.h`, `p16v.h` |
| **PCI** | PCI BIOS Specification 2.1 and PCI Local Bus Specification 2.x |
| **BIOS** | IBM PC BIOS data area, documented in many places |
| **Dump** | Register dump from an SB0350 right after Creative's `SBEINIT` (section 8), 2026-12-21 |
| **Test** | Listening tests on the same SB0350, analog and TOSLINK, 2026-12-21 to 2026-12-25 |
| **Math** | Calculated, see the text next to it |

Only facts were taken from these sources: addresses, values, bit meanings and the
order of steps.

## 1. Finding the card

| Fact | Value | Source |
|---|---|---|
| PCI vendor / device of all EMU10K2 cards with CA0102 | 0x1102 / 0x0004 | L-main |
| PCI revision of the Audigy 2 family (with the CA0151 "P16V" chip) | 4 | L-main, Dump |
| PCI revision of the Audigy 1 | not 4; these cards have no P16V | L-main |
| Subsystem 0x2002 (vendor 0x1102) | Audigy 2 ZS, SB0350 | L-main, Dump |
| Subsystems 0x4001, 0x4002 | E-MU 1010 / 0404: same chip, but the GPIO pins go to an FPGA. Never touch them | L-main |
| Audigy 2 Value, Audigy 4 (non-Pro) and similar | device 0x0008, a different chip | L-main |
| PCI BIOS "find device" | INT 1Ah, AX=0xB102, CX=device, DX=vendor, SI=index; returns BH=bus, BL=device/function, AH=0 and carry flag clear if found | PCI |
| PCI BIOS "read config byte / word" | INT 1Ah, AX=0xB108 / 0xB109, BX as above, DI=offset; returns CL / CX, AH=0 and carry flag clear if ok | PCI |
| Config offsets | command 0x04 (bit 0 = I/O ports enabled), revision 0x08, first base address 0x10, subsystem vendor 0x2C, subsystem 0x2E, IRQ line 0x3C | PCI |
| I/O base address | base address register 0 without its two lowest bits | PCI |

## 2. Direct registers (offset from the I/O base)

| Offset | Size | Name | Meaning | Source |
|---|---|---|---|---|
| 0x00 | 32 | PTR | index for DATA: register number in bits 16-27, channel in bits 0-5 | L-reg |
| 0x04 | 32 | DATA | data of the register selected by PTR | L-reg |
| 0x10 | 32 | WC | clock: counts samples in bits 6-25 | L-reg |
| 0x14 | 32 | HCFG | hardware configuration, see below | L-reg |
| 0x18 | 16 | GPIO | low byte = outputs, high byte = inputs. 16 bits only: 0x1A is the timer | L-reg |
| 0x1C | 16 | AC97DATA | data of the codec register selected by AC97ADDRESS | L-reg, L-io |
| 0x1E | 8 | AC97ADDRESS | number of the codec register | L-reg, L-io |
| 0x20 | 32 | PTR2 | index for DATA2 (P16V registers), same layout as PTR | L-reg, kX |
| 0x24 | 32 | DATA2 | data of the register selected by PTR2 | L-reg, kX |
| 0x34 | 32 | HCFG2 | P16V configuration; bit 0 = P16V audio on | L-reg, kX |

An index/data access is two steps, so it must not be interrupted by code that uses
the same pair (L-main uses a lock with interrupts off). SBEINIT stays resident, so
the same applies in DOS.

HCFG bits used:

| Bit | Meaning | Source |
|---|---|---|
| 0x00000001 | audio on. SBEINIT sets exactly this bit | L-reg, Dump |
| 0x00000010, 0x20, 0x40 | sample rate converters of the digital inputs on | L-reg, L-main, kX |
| 0x00000200 | set by both reference drivers for this chip (Linux: joystick) | L-main, kX |

Together: 0x00000271. This is the value Linux writes for revision 4 (L-main). The
other bits stay as SBEINIT left them.

GPIO output bits used:

| Bit | Meaning on the Audigy 2 | Source |
|---|---|---|
| 0x0040 (GPO6) | 1 = analog outputs on, 0 = analog muted / shared jack digital | L-main, L-mix, kX |
| 0x0004 (GPO2) | second half of the analog/digital switch; 0 in both modes | L-main, L-mix |

- GPO6 must be set last, after the P16V outputs run above 48 kHz (L-main, kX).
- The S/PDIF signal on the internal SPDIF_IO header works with GPO6=1 and with GPO6=0 (Test).

## 3. Indexed registers of the EMU10K2 (PTR/DATA, channel 0)

| Register | Name | Value to set | Meaning | Source |
|---|---|---|---|---|
| 0x53 | A_DBG | 0x00020000, later 0 | bit 17 stops the DSP, 0 lets it run | L-uapi, L-fx |
| 0x54-0x56 | SPCS0-2 | 0x02109204 | S/PDIF channel status, see below | L-reg, L-main, kX |
| 0x5E | SPBYPASS | 0x00000F00 | bits 0-3 = 0: S/PDIF comes from the DSP. Bits 8-11: 24-bit format | L-reg, L-main, kX |
| 0x76 | A_EHC | bits 5-7 = 0, bits 9-11 = 2 | see below | L-reg, L-main, kX |
| 0x400-0x5FF | GPRs | | 512 DSP registers | L-uapi |
| 0x600-0xDFF | microcode | | 1024 DSP instructions, two registers each | L-reg, L-fx |

SPCS value 0x02109204 (L-main, L-reg, kX):

| Bits | Meaning |
|---|---|
| 0x02000000 | 48 kHz |
| 0x00100000 | channel number "left" |
| 0x00008000 + 0x00001200 | original recording, category "digital signal mixer" |
| 0x00000004 | copying allowed |
| bits 0 and 1 = 0 | consumer format, PCM audio (not AC-3) |

A_EHC fields (L-reg, kX):

| Bits | Field | Value | Meaning |
|---|---|---|---|
| 0x000000E0 | S/PDIF output rate | 0 | 48 kHz |
| 0x00000E00 | I2S rate, feeds the analog converters | 0x00000400 | 96 kHz |

All other bits stay unchanged.

## 4. Registers of the P16V chip (PTR2/DATA2, channel 0)

The digital signal goes from the DSP through the P16V chip to the S/PDIF outputs and
the analog converters. In "bypass" the P16V passes the DSP signal through and mixes
nothing of its own.

| Register | Name | Value to set | Meaning | Source |
|---|---|---|---|---|
| 0x60 | SRCSel | 0x00000014 | bit 2 and bit 4: S/PDIF and I2S outputs come from the "SRCMulti" converters | L-p16v, L-main, kX |
| 0x63, 0x64 | volume, S/PDIF | 0x30303030 | 0x30 per channel = 0 dB | kX, Dump |
| 0x65, 0x66 | volume, I2S | 0x30303030 | the same | kX, Dump |
| 0x6E | SRCMulti enable | 0xFF00FF00 | DSP channels on for both outputs, P16V's own channels off ("Bypass P16V") | L-p16v |
| 0x6F | audio output enable | 0x000100FF | S/PDIF, I2S and AC97 outputs on, input directly from the DSP | L-p16v, kX, Dump |

L-p16v and kX disagree about which of bits 2 and 4 in SRCSel means S/PDIF and which
means I2S. It makes no difference here because both are set.

SBEINIT leaves HCFG2 = 0, so the P16V is off (Dump). Linux and kX set bit 0 of HCFG2
(L-main, kX), and so does A2CONF. It isn't proven that S/PDIF needs this bit: SBEZS 1.0a,
another DOS tool, claims S/PDIF support but doesn't set it (seen in the simulator).
SBEINIT also leaves 0x0000F000 in SPBYPASS, and that alone silences S/PDIF (Test).

Tried one by one with a tone from the DSP, with all other settings as listed here (Test):

| Change | S/PDIF |
|---|---|
| SPBYPASS 0x0000F000 instead of 0x00000F00 | silent |
| SPBYPASS 0 | has sound, so bits 12-15 are what silences it |
| SRCSel 0x04, 0x10 or 0 | has sound |
| SPCS0-2 as SBEINIT leaves them | has sound |

## 5. DSP

Instruction format (L-fx, L-reg). Instruction *n* uses two microcode registers:

| Register | Bits | Content |
|---|---|---|
| 0x600 + 2*n* (write this one first) | 12-22 | operand X |
| | 0-10 | operand Y |
| 0x600 + 2*n* + 1 | 24-27 | opcode |
| | 12-22 | result R |
| | 0-10 | operand A |

- The DSP runs all 1024 instructions for every sample, at 48 kHz.
- Every instruction that isn't needed must be overwritten. Leftovers of the previous
  program keep running (Dump, Test: slot 261 of SBEINIT silenced the right S/PDIF channel).
- Do nothing: opcode 0xF, R=0x0C0, A=0x0C0, X=0x0CF, Y=0x0C0 (L-fx).

Opcodes used (L-uapi):

| Opcode | Result |
|---|---|
| 0x0 | A + X·Y, fractional (X·Y / 2^31), saturating |
| 0x1 | A - X·Y, fractional, saturating |
| 0x6 | A + X + Y, saturating |

Addresses used:

| Address | Meaning | Source |
|---|---|---|
| 0x000 / 0x001 | PCM left / right. SBEINIT plays the game sound here | L-uapi, Dump |
| 0x004 / 0x005 | MIDI left / right. SBEINIT's program doesn't read them | L-uapi, Dump |
| 0x00C | MIDI reverb. SBEINIT's program doesn't read it, so A2CONF doesn't either | L-uapi, Dump |
| 0x042 / 0x043 | digital CD input left / right | L-uapi, Dump |
| 0x04A / 0x04B | analog inputs left / right, see section 9 | L-uapi, L-fx |
| 0x060 / 0x061 | S/PDIF front left / right | L-uapi, Dump, Test |
| 0x064 / 0x065 | headphone (Audigy Drive) left / right | L-uapi |
| 0x066 / 0x067 | digital rear left / right | L-uapi |
| 0x068 / 0x069 | analog front left / right | L-uapi, Test |
| 0x06E / 0x06F | analog rear left / right | L-uapi |
| 0x0C0 | constant 0 | L-uapi |
| 0x0CF | constant 0x7FFFFFFF | L-uapi |
| 0x400 + *n* | GPR *n* | L-uapi |

SBEINIT's own program uses GPRs 0x100-0x109 (Dump). A new program should use others.

## 6. Signal routing that is needed

| Step | Source |
|---|---|
| Analog front must be fed at 0x068/0x069. SBEINIT feeds only AC97 (0x070/0x071) and S/PDIF (0x060/0x061), so Audigy 2 cards have no analog sound with SBEINIT alone | Dump, L-uapi |
| Mix = CD + PCM × gain + MIDI, for each side. SBEINIT mixes CD and PCM, Linux also adds the MIDI buses | Dump, L-fx |
| Gain 2 (+6 dB) is what SBEINIT's own program does: it adds the PCM signal to itself | Dump |
| The same mix goes to front, rear and headphone. Linux can do the same with its stereo mix | L-fx |
| S/PDIF front right must be sent one sample later than left. The chip sends the pair misaligned by one sample ("spdif_bug", "SPDIF misalignment") on all Audigy 2 cards | L-main, L-fx, kX |

Test tone (Math): a sine and a cosine value in two GPRs, updated once per sample with
s ← s + k·c, then c ← c - k·s, where k = 2·sin(π·f/48000).

- For f = 440 Hz, k = 0x075F0A5C as a 31-bit fraction.
- Starting values s = 0 and c = 0x10000000 give a peak of 1/8 of full scale (-18 dB).
- A 20 second simulation in 32-bit integer math gave 440.0 Hz and a constant level.

Volume (Math): a sound is multiplied by a gain with opcode 0x0 and A = 0. The gain is
percent / 100 as a 31-bit fraction. At 100 percent there is no multiplication. The gain
is applied before mixing, so a lower volume also prevents distortion from a sum that is
too loud.

## 7. Order of the steps

| # | Step | Reason | Source |
|---|---|---|---|
| 0 | Only with analog inputs: set up the AC97 codec | the inputs are ready when the DSP starts | |
| 1 | Stop the DSP | the program must not run half-written | L-fx |
| 2 | Set the GPRs in use to their starting values | | L-fx |
| 3 | Write all 1024 instructions, low register first | no leftovers | L-reg, L-fx, Test |
| 4 | Start the DSP | | L-fx |
| 5 | SPBYPASS, SPCS0-2 | | L-main |
| 6 | A_EHC, SRCSel, volumes, SRCMulti enable, audio output enable, then HCFG2 | | L-main, kX |
| 7 | HCFG | | L-main |
| 8 | GPIO | must come last, see section 2 | L-main, kX |

SBEINIT must have run before. It provides the SB16 emulation and starts the voices.

Waiting (for the test tone): the BIOS counts 18.2 ticks per second in the 32-bit
value at 0040:006C (BIOS).

## 8. State of an SB0350 after SBEINIT (Dump)

I/O base 0xD800, IRQ 11, revision 4, subsystem 0x2002.

| Register | Value | Register | Value |
|---|---|---|---|
| HCFG | 0x00000001 | HCFG2 | 0x00000000 |
| GPIO | 0x4B00 | A_EHC | 0x00000000 |
| SPBYPASS | 0x0000F000 | SPCS0-2 | 0x02108500 |
| P16V 0x16 | 0x0000E4E4 | P16V 0x40 | 0x00000000 |
| P16V 0x60 | 0x00000010 | P16V 0x63-0x66 | 0x30303030 |
| P16V 0x6D | 0x00000000 | P16V 0x6E | 0xFF000000 |
| P16V 0x6F | 0x000100FF | P16V 0x70 | 0x12030F00 |
| P16V 0x71 | 0x0000E4E4 | | |

DSP program left by SBEINIT (slot: opcode R A X Y, hex except the slot). All other
slots hold the "do nothing" instruction.

| | | |
|---|---|---|
| 256: 6 500 001 0C0 0C0 | 257: 6 501 500 500 0C0 | 258: 6 504 501 0C0 0C0 |
| 259: 0 505 0C0 043 506 | 260: 6 071 504 505 0C0 | 261: 6 061 504 505 0C0 |
| 262: 6 063 0C0 0C0 0C0 | 263: 6 065 0C0 0C0 0C0 | 264: 6 067 0C0 0C0 0C0 |
| 265: 6 502 000 0C0 0C0 | 266: 6 503 502 502 0C0 | 267: 6 507 503 0C0 0C0 |
| 268: 0 508 0C0 042 509 | 269: 6 070 507 508 0C0 | 270: 6 060 507 508 0C0 |
| 271: 6 062 0C0 0C0 0C0 | 272: 6 064 0C0 0C0 0C0 | 273: 6 066 0C0 0C0 0C0 |

## 9. Analog inputs (AC97 codec)

Line In and the analog CD connector go to the AC97 codec. It mixes them, and on Audigy 2
cards its output goes through a separate converter (Philips 1361T) into the DSP at
0x04A/0x04B (L-mix, L-main, L-fx). The DSP then adds them to the other sounds, so they are
on the analog and the S/PDIF outputs.

| Register | Name | Value to set | Meaning | Source |
|---|---|---|---|---|
| 0x26 | power-down | 0 | everything on. The low bits read back as status | L-ac97 |
| 0x02 | master volume | 0 | 0 dB | L-mix |
| 0x18 | PCM volume | 0x8808 | muted: sound from the DSP must not come back in | L-ac97 |
| 0x10 | Line In volume | see below | | L-ac97 |
| 0x12 | CD volume | see below | | L-ac97 |

- Volume of 0x10 and 0x12: left in bits 8-12, right in bits 0-4, bit 15 = muted. 0 is
  +12 dB, 8 is 0 dB, 31 is -34.5 dB, so one step is 1.5 dB (L-ac97).
- A2CONF uses 0 dB for 100 percent and the step that comes nearest for other volumes. Below
  about 2 percent, it is always -34.5 dB. 0 percent is muted.
- The connection to the codec transfers one register per sample (AC'97 standard). A2CONF
  waits 3 samples after each write and reads the volumes of Line In and CD back.
- The converters of the digital inputs (HCFG bits 0x70, section 2) are always on.
- The other inputs of the codec (microphone, AUX and so on) stay as they are.

Without `/CD` and `/LINE`, A2CONF doesn't change the codec, and the DSP program doesn't
read 0x04A/0x04B.

## 10. Not tested on hardware

- Volume, analog CD and Line In (section 9 and the volume in section 6). It isn't known how
  loud Line In is compared to the game sound.
- Audigy 2 cards other than the SB0350. They have the same chips according to L-main.
- The +6 dB gain. It is the same calculation as in SBEINIT's program, but nobody has
  reported on how it sounds yet.
- Sound on the MIDI buses (0x004, 0x005, 0x00C). It isn't known whether SBEINIT ever
  sends anything there. Its own DSP program would not play it.
- S/PDIF at 96 kHz. It was silent in one test, but the S/PDIF cable was loose then.
- Headphone and rear outputs: fed, but nobody has reported on them.
