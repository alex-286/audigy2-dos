"""Runs MIDPROBE.EXE in a CPU emulator against a simulated Audigy 2 ZS.

Usage: python test_midprobe.py MIDPROBE.EXE    (needs: pip install unicorn)
SPDX-License-Identifier: MIT

The simulated state of the card is invented, it only checks that MIDPROBE reads and
shows it correctly. What SBEINIT really does is what MIDPROBE is meant to find out.
"""
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "test"))
import test_a2conf as a2
from unicorn.x86_const import *

TABLE = 0x01234000      # above 1 MB and above 16 MB
SILENCE = 0x00200000


class ProbeCard(a2.Card):
    def __init__(self, large=False, **options):
        super().__init__(**options)
        self.config[0x06] = 0x4290
        self.config[0x04] = 0x0107
        self.ports[0x08], self.ports[0x0C] = 0x00000000, 0x30E02000
        self.ports[0x14] = 0x00040001 if large else 0x00000001
        self.voice = {}     # (register, voice): value
        self.pages = 4096 if large else 8192
        self.shift = 0 if large else 1
        self.used = {page: 0x00400000 + page * 4096 for page in range(16, 1040)}

    def entry(self, page):
        return self.used.get(page, SILENCE) << self.shift | page

    def read(self, offset, size):
        if offset == 0x04:
            index = self.ports[0x00]
            if index >> 16 == 0x40:
                return TABLE
            if index >> 16 in (0, 1, 2, 3, 6, 7, 8, 0x7C, 0x7D, 0x7E):
                return self.voice.get((index >> 16, index & 0x3F), 0)
        return super().read(offset, size)

    def write(self, offset, size, value, interrupts_on):
        if offset == 0:
            assert not interrupts_on and size == 4
            self.ports[0] = value
            return
        raise AssertionError(f"MIDPROBE must not write to the card ({offset:#x})")

    def start_voice(self, voice, address):
        for reg, value in ((0, 0x40000000), (1, 0x4000FF80), (2, 0x7FFFFFFF),
                           (3, 0x3FFF8000), (6, 0x20000000 | address),
                           (7, 0x10000000 | address + 0x1234), (8, 0x01000000 | address + 5),
                           (0x7C, 0x07060504), (0x7D, 0), (0x7E, 0x03020504)):
            self.voice[reg, voice] = value


class ProbeDos(a2.Dos):
    def __init__(self, path, arguments, card, blaster=b"BLASTER=A220 I5 D1 H5 P330 T6",
                 emm=True, busy=False, bios_error=False):
        self.blaster, self.emm, self.busy = blaster, emm, busy
        self.bios_error, self.midi, self.commands, self.ready = bios_error, [], [], False
        super().__init__(path, arguments, [card] if card else [])

    def prepare(self):
        self.ready = True
        self.uc.mem_write(self.ENV * 16, b"PATH=C:\\\0" + self.blaster
                          + b"\0\0\x01\0C:\\TEST.EXE\0")
        self.uc.mem_write(0xD0000 + 10, b"EMMXXXX0")

    def port_in(self, port, size, user):
        if port == 0x331:
            return 0xC0 if self.busy else 0x80
        if port == 0x61:
            return 0x30
        return super().port_in(port, size, user)

    def port_out(self, port, size, value, user):
        if port not in (0x330, 0x331):
            return super().port_out(port, size, value, user)
        assert not self.busy and size == 1
        if port == 0x331:
            self.commands.append(value & 0xFF)
            return
        self.midi.append(value & 0xFF)
        if self.midi[-3:] == [0x90, 72, 100]:
            self.cards[0].start_voice(7, 0x012300)
            self.cards[0].start_voice(63, 0x345600)

    def interrupt(self, number, user):
        if not self.ready:
            self.prepare()
        w = self.uc.reg_write
        ax, bx, cx, dx = (self.reg(r) for r in (UC_X86_REG_AX, UC_X86_REG_BX,
                                                UC_X86_REG_CX, UC_X86_REG_DX))
        if number == 0x15 and ax >> 8 == 0x87:
            self.block_move(cx)
        elif number == 0x67 and ax == 0xDE00:
            w(UC_X86_REG_AX, 0)
        elif number == 0x2F and ax == 0x1687:
            pass    # no DPMI host
        elif number == 0x21 and ax >> 8 == 0x35:
            vector = {0x67: (0xD000, 0x100) if self.emm else (0, 0), 2: (0xC123, 0x4567),
                      0x73: (0x0ABC, 0x0DEF)}.get(ax & 0xFF, (0, 0))
            w(UC_X86_REG_ES, vector[0])
            w(UC_X86_REG_BX, vector[1])
        elif number == 0x21 and ax >> 8 == 0x3D:
            self.carry(False)
            w(UC_X86_REG_AX, 9)
        elif number == 0x21 and ax == 0x4402 and bx == 9:
            at = self.reg(UC_X86_REG_DS) * 16 + dx
            assert self.uc.mem_read(at, 1)[0] == 2 and cx == 2
            self.uc.mem_write(at, b"\x04\x31")
            self.carry(False)
        else:
            super().interrupt(number, user)

    def block_move(self, words):
        table = self.reg(UC_X86_REG_ES) * 16 + self.reg(UC_X86_REG_SI)
        d = bytes(self.uc.mem_read(table, 48))
        source, target = (d[i + 2] | d[i + 3] << 8 | d[i + 4] << 16 | d[i + 7] << 24
                          for i in (0x10, 0x18))
        assert d[0x15] == d[0x1D] == 0x93 and words * 2 <= 0x10000 and target < 0xA0000
        if self.bios_error:
            self.uc.reg_write(UC_X86_REG_AX, 0x0200)
            self.carry(True)
            return
        card = self.cards[0]
        page, count = (source - TABLE) // 4, words // 2
        assert 0 <= page and page + count <= card.pages, (page, count)
        self.uc.mem_write(target, struct.pack(f"<{count}I",
                                              *(card.entry(page + i) for i in range(count))))
        self.uc.reg_write(UC_X86_REG_AX, 0)
        self.carry(False)


def run(arguments="", card=None, **options):
    card = card or ProbeCard()
    return ProbeDos(sys.argv[1], arguments, card, **options), card


def check_screen(dos):
    lines = dos.text.replace("\r", "").split("\n")
    assert len(lines) <= 25 and max(map(len, lines)) < 80, dos.text


def test_reading():
    dos, card = run()
    check_screen(dos)
    assert dos.code == 0 and not dos.midi and not dos.commands
    for text in ("P330 T6", "EMMXXXX0 version 4.49", "VCPI yes, DPMI host no",
                 "SB 220 ON, MPU 330 ON, AdLib ON, DMA off, PIC off",
                 "PCI 0107/4290", "SERR# (NMI) ON, signaled yes",
                 "NMI vector C123:4567, IRQ 11 vector 0ABC:0DEF",
                 "table 01234000, 1024 of 8192 pages used (16-1039), 0 unclear",
                 "MIDI port 330: status 80", "0 voices are playing."):
        assert text.lower() in dos.text.lower(), (text, dos.text)


def test_large_addresses():
    dos, _ = run(card=ProbeCard(large=True))
    assert "1024 of 4096 pages used (16-1039), 0 unclear" in dos.text, dos.text


def test_one_page():
    card = ProbeCard()
    card.used = {}
    assert "all 8192 pages show the same 4 KB at 00200000, 0 unclear" in run(card=card)[0].text


def test_widest_output():
    card = ProbeCard()
    card.used = {page: 0x00400000 for page in range(8191)}
    card.entry = lambda page: (0x00800000 if page < 8191 else 0) + (page ^ 1)
    check_screen(run("/NOTE", card, blaster=b"BLASTER=" + b"A220 " * 20)[0])


def test_nothing_captured():
    card = ProbeCard()
    card.ports[0x0C], card.config[0x04] = 0x50002000, 0x0007
    dos, _ = run(card=card, emm=False, blaster=b"X=1")
    assert "SB 240 off, MPU 310 off, AdLib off" in dos.text and "(NMI) off" in dos.text
    assert "manager none, V86" in dos.text and "BLASTER=(not set)" in dos.text


def test_note():
    card = ProbeCard()
    card.start_voice(3, 0x000100)
    dos, _ = run("/note", card)
    check_screen(dos)
    assert dos.code == 0 and dos.commands == [0xFF, 0x3F, 0xFF]
    assert dos.midi == [0xC0, 48, 0x90, 72, 100, 0x80, 72, 64]
    assert "3 voices are playing" in dos.text and " 3 4000" in dos.text, dos.text
    assert (" 7*4000 3FFF 012305 012300-013534  8 04:FF 05:80 02:20 03:10 00000000 07060504"
            in dos.text), dos.text
    assert "63*4000" in dos.text


def test_many_voices():
    card = ProbeCard()
    for voice in range(64):
        card.start_voice(voice, 0x1000 * voice)
    dos, _ = run("/NOTE", card)
    check_screen(dos)
    assert "64 voices are playing, the first 8 are:" in dos.text


def test_errors():
    dos, _ = run("/NOTE", busy=True)
    assert dos.code == 1 and "doesn't accept data" in dos.text
    dos, _ = run(bios_error=True)
    assert dos.code == 0 and "can't be read" in dos.text
    dos, _ = run("/X")
    assert dos.code == 2 and "Usage" in dos.text
    dos = ProbeDos(sys.argv[1], "", None)
    assert dos.code == 1 and "no usable Audigy 2" in dos.text


if __name__ == "__main__":
    failed = 0
    for name, test in list(globals().items()):
        if name.startswith("test_") and callable(test):
            try:
                test()
                print("ok    ", name)
            except Exception as e:
                failed += 1
                print("FAILED", name, type(e).__name__, str(e)[:1800])
    if "-v" in sys.argv:
        print(run("/NOTE")[0].text)
    sys.exit(1 if failed else 0)
