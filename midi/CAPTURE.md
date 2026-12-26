# How A2MIDI gets the music of a game

The facts that `catch.asm`, `pmscan.c` and `a2midi.c` are written from. Tags such as L-reg are
explained in [FACTS.md](../FACTS.md). In this sheet, **Test** means: seen on an Audigy 2 ZS (SB0350)
with DOS 7.10, Microsoft EMM386 4.95, `SBEINIT` and A2CONF. `SBEINIT` was only observed from outside.

## 1. Port capture of the card

| Fact | Source |
|---|---|
| The card can capture accesses to the ports of Sound Blaster, MIDI, AdLib, DMA and PIC. Register INTE (port offset 0x0C) selects them | L-reg |
| `SBEINIT` switches this on for Sound Blaster, MIDI, AdLib and DMA (INTE = 0x3CE80700) | Test |
| HCFG then holds the last captured access: device, port, read or write. Bit 21 says that there was one | L-reg, Test |
| The card reports each captured access with an NMI | Test |

## 2. Real-mode games

- EMM386 passes accesses to the MIDI port on to a handler that was installed with INT 2Fh,
  AX=4A15h. `SBEINIT` doesn't see these accesses then (Test).
- So the handler has to act as a MIDI port itself, including the status port.
- Without EMM386, the music of real-mode games can't be caught this way.

## 3. Protected-mode games

| Fact | Source |
|---|---|
| The accesses of these games don't reach the handler of EMM386, and the NMIs don't reach the real-mode vector | Test |
| `SBEINIT` puts its own handlers into entries 1 (debug exception) and 2 (NMI) of the game's interrupt table | Test |
| It puts them back when the game switches between the modes | Test |
| `SBEINIT` works with another handler in front of its own. A2MIDI passes on all registers and the interrupt flag of the game | Test |
| If `SBEINIT` gets FE (active sensing) instead of a MIDI byte, it plays no music. The sound effects go on | Test |
| If INT 67h is redirected while `SBEINIT` is loaded, the PC crashes when a program with DOS/4GW 1.97 starts. Without `SBEINIT` it doesn't. So the vector must stay as it is | Test |

A DOS extender switches to protected mode with VCPI function DE0Ch. It passes the address of a
table to it, which must be below 1 MB. The table has CR3, the addresses of GDTR and IDTR, LDTR, TR,
EIP and CS. A2MIDI uses it like this:

1. During DOS calls, it looks for the interrupt table of the game and for this table.
2. It adds its own segments to the GDT of the game, and lets the table lead to its own code.
3. After each switch, this code puts the NMI handler of A2MIDI in front of the one of `SBEINIT`.
   Then the game goes on where it wanted to.
4. If the game uses another GDT or ends, the changes are undone.

## 4. The way to the engine

    game in real mode -------> EMM386 (port trap) ---+
                                                     +--> resident part ---> engine ---> voices
    game in protected mode --> NMI from the card ----+    below 1 MB         in extended memory

- The engine is a 32 bit program without DOS. It lies in extended memory, together with the tables
  and samples of the soundfont.
- The page tables of a game don't contain this memory. So the resident part switches paging off,
  loads its own descriptor tables, calls the engine and restores everything.
- This needs a resident part with the same linear and physical address. That is why it doesn't
  work in upper memory.
- If the engine causes an exception, it is switched off. The game goes on, and `SBEINIT` plays
  the music. This was only tested in an emulator.

## 5. Measured on the real card

With real-mode and protected-mode games and CT8MGM.SF2 (Test):

- All MIDI messages were complete, and no call of the engine was refused.
- Music and sound effects sounded right.
- With up to 46 voices in use, new notes only took voices that were below -42 dB.
