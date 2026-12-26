"""Runs MIDCATCH.EXE in a CPU emulator against a simulated Audigy 2 ZS and EMM386.

Usage: python test_midcatch.py MIDCATCH.EXE    (needs: pip install unicorn)
SPDX-License-Identifier: MIT

The emulator has no protected mode here. The handler for EMM386 is called in real mode
with the documented registers. Whether EMM386 and SBEINIT really work together with it
can only be tested on a real PC.
"""
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "test"))
import test_a2conf as a2
from unicorn.x86_const import *

OLD_NMI = (0xF000, 0xE2C3)
OLD_INT21 = (0x0300, 0x0123)
SIZE = 0xA00        # more than the resident part needs
RETURN = 0x500      # address of a HLT, handlers return here
ALL = [UC_X86_REG_EAX, UC_X86_REG_EBX, UC_X86_REG_ECX, UC_X86_REG_EDX, UC_X86_REG_ESI,
       UC_X86_REG_EDI, UC_X86_REG_EBP, UC_X86_REG_ESP, UC_X86_REG_DS, UC_X86_REG_ES,
       UC_X86_REG_SS, UC_X86_REG_CS, UC_X86_REG_EFLAGS, UC_X86_REG_EIP]


class CatchDos(a2.Dos):
    def __init__(self, path, arguments="", cards=None, emm=True, previous=None, vectors=()):
        self.emm, self.previous, self.table, self.kept = emm, previous, None, None
        self.vectors = dict(previous.vectors) if previous else {2: OLD_NMI}
        if not previous:
            for v in (0x21, 0x10, 0x16, 0x2F, 0x33, *range(8, 16), *range(0x70, 0x78)):
                self.vectors[v] = OLD_INT21
            self.vectors.update(vectors)
        super().__init__(path, arguments, cards if cards is not None else [a2.Card()])

    def interrupt(self, number, user):
        w = self.uc.reg_write
        ax = self.reg(UC_X86_REG_AX)
        if self.previous:   # the resident part of the call before is still in memory
            old, self.previous = self.previous, None
            self.segment = old.segment
            self.uc.mem_write(old.segment * 16, old.memory())
            self.table = old.table
        if number == 0x21 and ax >> 8 == 0x35:
            segment, offset = self.vectors.get(ax & 0xFF, (0, 0))
            w(UC_X86_REG_ES, segment)
            w(UC_X86_REG_BX, offset)
        elif number == 0x21 and ax >> 8 == 0x25:
            self.vectors[ax & 0xFF] = self.reg(UC_X86_REG_DS), self.reg(UC_X86_REG_DX)
        elif number == 0x21 and ax >> 8 == 0x52:
            self.uc.mem_write(0x700 + 0x24, struct.pack("<H", 0x3F00))  # first memory block
            w(UC_X86_REG_ES, 0x70)
            w(UC_X86_REG_BX, 0x26)
        elif number == 0x21 and ax >> 8 == 0x31:
            self.kept = self.reg(UC_X86_REG_DX)
            self.code = ax & 0xFF
            self.uc.emu_stop()
        elif number == 0x2F and ax == 0x4A15:
            self.trap()
        elif number == 0x15 and ax >> 8 == 0x87:
            self.block_move(self.reg(UC_X86_REG_CX))
        else:
            if number == 0x21 and ax >> 8 == 0x30:      # size of the program's memory
                self.uc.mem_write((self.PSP - 1) * 16 + 3, struct.pack("<H", 0x0800))
            super().interrupt(number, user)

    def trap(self):
        assert self.reg(UC_X86_REG_BX) == 0 and self.reg(UC_X86_REG_CX) == 2
        if not self.emm:
            return      # carry stays as it was, like an unknown function
        edx = self.reg(UC_X86_REG_EDX)
        self.segment = self.reg(UC_X86_REG_DS)
        self.size = self.reg(UC_X86_REG_DI)
        at = self.segment * 16 + self.reg(UC_X86_REG_SI)
        words = struct.unpack("<4H", self.uc.mem_read(at, 8))
        self.table = {words[0]: words[1], words[2]: words[3]}
        assert sorted(self.table) == [edx & 0xFFFF, edx >> 16]
        assert max(words[1::2]) < self.size < SIZE
        self.carry(False)

    def block_move(self, words):
        at = self.reg(UC_X86_REG_ES) * 16 + self.reg(UC_X86_REG_SI)
        d = self.uc.mem_read(at, 48)
        assert d[0x15] == d[0x1D] == 0x93
        source = int.from_bytes(d[0x12:0x15], "little") | d[0x17] << 24
        target = int.from_bytes(d[0x1A:0x1D], "little") | d[0x1F] << 24
        self.physical(target, words * 2, self.physical(source, words * 2))
        self.carry(False)
        self.uc.reg_write(UC_X86_REG_AX, 0)

    def physical(self, address, size, data=None):
        """Reads or writes memory, also above 1 MB."""
        for start, block in self.extended.items():
            if start <= address < start + len(block):
                at = address - start
                if data is not None:
                    self.extended[start] = block[:at] + data + block[at + size:]
                    self.written.append(address)
                return block[at:at + size]
        assert address < 0xA0000, hex(address)
        if data is not None:
            self.uc.mem_write(address, data)
        return bytes(self.uc.mem_read(address, size))

    extended = {}       # memory above 1 MB: address, contents
    written = []        # addresses above 1 MB

    def memory(self):
        return bytes(self.uc.mem_read(self.segment * 16, SIZE))

    def call(self, segment, offset, frame, registers):
        """Calls a handler, returns its registers. All others must be unchanged."""
        uc = self.uc
        saved = {r: uc.reg_read(r) for r in ALL}
        uc.mem_write(RETURN, b"\xF4")
        uc.mem_write(0x3000 * 16 + 0x800 - len(frame), frame)
        uc.reg_write(UC_X86_REG_SS, 0x3000)
        uc.reg_write(UC_X86_REG_ESP, 0x800 - len(frame))
        start = {UC_X86_REG_EAX: 0x11112222, UC_X86_REG_EBX: 0x33334444,
                 UC_X86_REG_ECX: 0x55550000, UC_X86_REG_EDX: 0x66667777,
                 UC_X86_REG_ESI: 0x88889999, UC_X86_REG_EDI: 0xAAAABBBB,
                 UC_X86_REG_EBP: 0xCCCCDDDD}
        start.update(registers)
        for r, value in start.items():
            uc.reg_write(r, value)
        uc.reg_write(UC_X86_REG_CS, segment)
        uc.emu_start(segment * 16 + offset, RETURN, timeout=2_000_000)
        if self.error:
            raise self.error
        result = {r: uc.reg_read(r) for r in ALL}
        changed = [r for r, v in start.items() if r != UC_X86_REG_EAX and result[r] != v]
        assert not changed, changed
        for r, value in saved.items():
            uc.reg_write(r, value)
        return result

    def access(self, port, value=None):
        """A game uses the port, EMM386 calls the handler."""
        direction = 0 if value is None else 4
        r = self.call(self.segment, self.table[port], struct.pack("<2H", RETURN, 0),
                      {UC_X86_REG_ECX: 0x00100000 | direction, UC_X86_REG_EDX: port,
                       UC_X86_REG_DS: self.segment, UC_X86_REG_EAX: value or 0x5500})
        assert not r[UC_X86_REG_EFLAGS] & 1 and r[UC_X86_REG_ESP] == 0x800
        return r[UC_X86_REG_EAX] & 0xFF

    def nmi(self, hcfg, al=0):
        """The card causes an NMI, it reaches the real-mode vector."""
        self.cards[0].ports[0x14] = hcfg
        self.uc.mem_write(OLD_NMI[0] * 16 + OLD_NMI[1], b"\xCF")    # IRET
        r = self.call(*self.vectors[2], struct.pack("<3H", RETURN, 0, 0x0202),
                      {UC_X86_REG_EAX: 0x99990000 | al})
        assert r[UC_X86_REG_EAX] == 0x99990000 | al and r[UC_X86_REG_ESP] == 0x800

    def pm_nmi(self, hcfg, al=0):
        """The card causes an NMI while a game runs in protected mode.

        The handler runs in real mode here, with segments instead of selectors."""
        self.cards[0].ports[0x14] = hcfg
        memory = self.memory()
        offset = memory.index(b"\x66\x9C\x1E\x66\x50\x66\x53\x66\x52")     # start of the handler
        at = self.segment * 16 + memory.index(b"PMC9") + 4
        old = bytes(self.uc.mem_read(at, 16))
        self.uc.mem_write(at, struct.pack("<IH", 0x1100, 0x0300))
        self.uc.mem_write(at + 14, struct.pack("<H", self.segment))     # pm_data
        self.uc.mem_write(0x4100, b"\x66\xA3\x00\x20\x66\xCF")   # stores EAX, IRETD
        self.uc.mem_write(0x3000 + 0x2000, bytes(4))
        r = self.call(self.segment, offset, struct.pack("<3I", RETURN, 0, 0x0246),
                      {UC_X86_REG_EAX: 0x99990000 | al, UC_X86_REG_DS: 0x0300})
        assert r[UC_X86_REG_EAX] == 0x99990000 | al and r[UC_X86_REG_ESP] == 0x800
        assert r[UC_X86_REG_EFLAGS] & 0xFFF == 0x246
        # SBEINIT's handler got the same registers
        assert self.uc.mem_read(0x5000, 4) == struct.pack("<I", 0x99990000 | al)
        self.uc.mem_write(at, old)

    def dos_calls(self, count=8):
        """A game calls DOS, its extender passes the calls on to real mode."""
        self.uc.mem_write(OLD_INT21[0] * 16 + OLD_INT21[1], b"\xCF")    # IRET
        for _ in range(count):
            r = self.call(*self.vectors[0x21], struct.pack("<3H", RETURN, 0, 0x0202),
                          {UC_X86_REG_EAX: 0x77774000, UC_X86_REG_DS: 0x1111,
                           UC_X86_REG_ES: 0x2222})
            assert r[UC_X86_REG_EAX] == 0x77774000 and r[UC_X86_REG_ESP] == 0x800

    def put_table(self, at, gates=256, nmi=None, selector=0x70, kind=0x8E00):
        """Writes an interrupt table of a DOS extender to memory."""
        for i in range(gates):
            offset = nmi if nmi and i == 2 else 0x00124261 + 6 * i
            self.uc.mem_write(at + 8 * i, struct.pack("<4H", offset & 0xFFFF, selector, kind,
                                                      offset >> 16))

    def port_in(self, port, size, user):
        if port in (0x300, 0x301, 0x330, 0x331):
            return 0xBF     # not caught: the answer of SBEINIT
        return super().port_in(port, size, user)


def install(**options):
    dos = CatchDos(sys.argv[1], **options)
    dos.segment = dos.vectors[2][0]
    return dos


def again(dos, arguments=""):
    return CatchDos(sys.argv[1], arguments, dos.cards, previous=dos)


def test_install():
    dos = install()
    assert dos.code == 0 and dos.kept == 0x0800, dos.text
    assert "previous handler was f000:e2c3" in dos.text.lower(), dos.text
    assert "EMM386: passes on" in dos.text and "Resident." in dos.text
    assert dos.memory()[:8] == b"MIDCATC9" and not dos.cards[0].writes


def test_midi_through_emm386():
    dos = install()
    assert dos.access(0x331) == 0x80            # nothing to read
    dos.access(0x331, 0x3F)
    assert dos.access(0x331) == 0x00 and dos.access(0x330) == 0xFE
    assert dos.access(0x331) == 0x80            # the reply was read
    for value in (0x90, 60, 100):
        dos.access(0x330, value)
    second = again(dos)
    assert second.code == 0 and second.kept is None
    assert "Through EMM386: 4 reads, 4 writes" in second.text, second.text
    assert "00 00 90 3C 64\r" in second.text and "NMI: 0 in total" in second.text
    third = again(second)
    assert "Through EMM386: 0 reads, 0 writes" in third.text, third.text


def test_byte_ring():
    dos = install()
    for value in range(1, 21):
        dos.access(0x330, value)
        dos.nmi(0x00A00271, value + 0x40)
    text = again(dos).text
    assert "bytes: 05 06 07 08 09 0A 0B 0C 0D 0E 0F 10 11 12 13 14\r" in text, text
    assert "bytes: 45 46 47 48 49 4A 4B 4C 4D 4E 4F 50 51 52 53 54\r" in text, text


def test_nmi():
    dos = install()
    dos.nmi(0x00A00271, 0x90)       # MIDI data written
    dos.nmi(0x01A00271, 0x3F)       # MIDI command written
    dos.nmi(0x01200271, 0x11)       # MIDI status read
    dos.nmi(0x4CA00271, 0x10)       # Sound Blaster
    dos.nmi(0x60A00271)             # AdLib
    dos.nmi(0xA0A00271)             # DMA
    dos.nmi(0xE0A00271)
    dos.nmi(0x00000271)             # something else
    text = again(dos).text
    assert "Through NMI: 8 in total, last HCFG 00000271" in text, text
    assert "MIDI 3, SB 1, AdLib 1, DMA 2, PIC 0, other 1" in text, text
    assert " 00 00 90\r" in text


def test_other_port():
    class Blaster(CatchDos):
        def interrupt(self, number, user):
            self.uc.mem_write(self.ENV * 16, b"BLASTER=A220 I5 D1 P300 T6\0\0\x01\0C:\\X.EXE\0")
            super().interrupt(number, user)
    dos = Blaster(sys.argv[1])
    assert sorted(dos.table) == [0x300, 0x301]


def test_tables():
    dos = install(arguments="/WATCH")
    assert "INT 21: watched" in dos.text
    dos.put_table(0x45678)
    dos.dos_calls(7)                    # only every eighth call searches
    dos.dos_calls(1)
    dos.dos_calls(8)                    # the same table again: not listed twice
    dos.put_table(0x45678, nmi=0x00301234)
    dos.put_table(0x61238, kind=0xEF00)
    dos.dos_calls(8)
    text = again(dos).text
    assert ": 24 DOS calls, 3 interrupt tables found" in text, text
    assert ("45678 | 0 0070:00124261 8E00 | 1 0070:00124267 8E00 | 2 0070:0012426D 8E00\r"
            in text), text
    assert "| 2 0070:00301234 8E00\r" in text and "61238 | 0 0070:00124261 EF00" in text, text
    assert "Game" not in text and "Entry" not in text, text


TSS = [0x28, 0, 0, 0, 0, 0, 0, 0x00302000, 0x1234, 0x4002, 0, 0, 0, 0, 0x5678, 0, 0, 0,
       0x10, 0xB0, 0x18, 0x20, 0, 0, 0, 0]


def descriptor(base, limit, kind):
    return struct.pack("<HHBBBB", limit, base & 0xFFFF, base >> 16 & 0xFF, kind, 0, base >> 24)


def put_task(dos, switch=True, page=0x00301007, large=False, tss=TSS,
             entries=(2,), selector=0x00A8, kind=0x8500):
    """Writes the tables of a game with changed entries for the NMI or others.

    The descriptor table and the state of the task are above 1 MB."""
    write = dos.uc.mem_write
    dos.put_table(0x45670)
    for entry in entries:
        write(0x45670 + 8 * entry, struct.pack("<4H", 0x0123, selector, kind, 0))
    write(0x44001, struct.pack("<HI", 5, 0x45670))              # no IDTR, too small
    write(0x44101, struct.pack("<HI", 0x3FFF, 0x45678))         # too large
    write(0x50000, struct.pack("<HIHI", 0x3FFF, 0x00410010, 0x7FF, 0x45670))
    write(0x43333, struct.pack("<III", 0x54000, 0, 0x50006))    # not the table for the switch
    if switch:
        write(0x50011, struct.pack("<IIIHHIH", 0x54000, 0x50000, 0x50006, 0, 0x58, 0x1111, 8))
    pages = [i << 12 | 7 for i in range(1024)]
    pages[0x211] = page
    write(0x55000, struct.pack("<1024I", *pages))
    write(0x54000, struct.pack("<2I", 0x55007, 0x00800087 if large else 0x00402007))
    second = bytearray(0x1000)
    second[0x10 * 4:0x10 * 4 + 4] = struct.pack("<I", 0x00403007)
    gdt = bytearray(0x1000)
    gdt[0x10 + 0xA8:0x10 + 0xB8] = (descriptor(0x00211A40, 0x67, 0x89)
                                    + descriptor(0x12345678, 0x1FFF, 0x9A))
    gdt[0x10 + 0xC0:0x10 + 0xC8] = descriptor(0x00211B00, 0xF, 0x82)    # LDT
    state = bytearray(0x1000)
    state[0xA40:0xA40 + 104] = struct.pack("<26I", *tss)
    state[0xB08:0xB10] = descriptor(0x00ABCDEF, 0x2FFF, 0x9A)
    dos.extended = {0x00301000: bytes(state), 0x00402000: bytes(second),
                    0x00810000 if large else 0x00403000: bytes(gdt)}


def test_task_gate():
    for large, entries in ((False, (2,)), (True, (2,)), (False, (1, 2)), (False, (0, 1, 2))):
        dos = install(arguments="/WATCH")
        put_task(dos, large=large, entries=entries)
        dos.dos_calls()
        text = again(dos).text
        assert "45670 | 0 " in text and "| 2 00A8:00000123 8500\r" in text, text
        assert "Game: CR3 00054000, GDT 00410010 limit 3FFF" in text, text
        for entry in entries:
            assert ("Entry %d: task 00A8 at 00211A40, descriptor 00008921 1A400067, physical "
                    "00301A40\r" % entry in text), text
        assert text.count("Entry") == len(entries), text
        assert ("link 0028 CR3 00302000 EFL 00004002 LDT 0000 DS 0020 SS 0018:00005678"
                in text), text
        assert "CS 00B0:00001234, segment 12345678, descriptor 12009A34 56781FFF" in text, text


def test_task_with_local_table():
    dos = install(arguments="/WATCH")
    state = list(TSS)
    state[19], state[24] = 0x0C, 0xC0
    put_task(dos, tss=state)
    dos.dos_calls()
    text = again(dos).text
    assert "LDT 00C0" in text and "CS 000C:00001234, segment 00ABCDEF" in text, text


def test_other_code():
    """The entry isn't a task gate, but leads to another code segment."""
    dos = install(arguments="/WATCH")
    put_task(dos, selector=0x00C8, kind=0xEE00)
    gdt = bytearray(dos.extended[0x00403000])
    gdt[0x10 + 0xC8:0x10 + 0xD0] = descriptor(0x00211000, 0x1FFF, 0x9A)
    dos.extended[0x00403000] = bytes(gdt)
    dos.dos_calls()
    text = again(dos).text
    assert "Entry 2: code 00C8 at 00211000, descriptor 00009A21 10001FFF" in text, text
    assert "physical 00301123\r" in text and "link" not in text, text


def test_start_seen_before():
    """The start of the table is only known because it was found before the change."""
    dos = install(arguments="/WATCH")
    dos.put_table(0x45670, selector=0x18)
    dos.dos_calls()
    dos.put_table(0x45670)
    dos.uc.mem_write(0x45670 + 8, bytes(range(1, 17)))
    dos.uc.mem_write(0x50000, struct.pack("<HI", 0x7FF, 0x45678))   # looks like an IDTR
    dos.dos_calls()
    text = again(dos).text
    assert ("45670 | 0 0070:00124261 8E00 | 1 0403:08070201 0605 | 2 0C0B:100F0A09 0E0D"
            in text), text
    assert "tables were not found" in text and "Entry 1: code 0403" in text, text


SBEINIT = struct.pack("<4H", 0x0123, 0x00C8, 0x8E1E, 0)


def nmi_entry(dos):
    return bytes(dos.uc.mem_read(0x45670 + 16, 8))


def memory_blocks(dos, owner=0x4100):
    """Two small blocks, one with the tables of the game, and the rest."""
    for segment, kind, block_owner, size in ((0x3F00, b"M", 8, 0x0F), (0x3F10, b"M", 0, 0xEF),
                                             (0x4000, b"M", owner, 0x0FFF),
                                             (0x5000 + 0x700, b"Z", 0, 0x1000)):
        dos.uc.mem_write(segment * 16, kind + struct.pack("<HH", block_owner, size))


def game(arguments, free=0x20):
    """A game runs, SBEINIT has changed its entries 1 and 2."""
    dos = install(arguments=arguments)
    put_game(dos, free)
    return dos


def put_game(dos, free=0x20):
    put_task(dos, selector=0x00C8, kind=0x8E1E, entries=(1, 2))
    memory_blocks(dos)
    second = bytearray(dos.extended[0x00402000])
    second[0x13 * 4:0x14 * 4 + 4] = struct.pack("<2I", 0x00404007, 0x00405007)
    dos.extended[0x00402000] = bytes(second)
    third = bytearray(b"\x55" * 0x1000)
    third[0xE00:0xE00 + free] = bytes(free)     # free entries
    dos.extended[0x00404000] = bytes(third)
    dos.extended[0x00405000] = b"\x55" * 0x1000
    dos.written = []


def switch_target(dos):
    """Where the game goes on after the next switch: EIP, CS. Also checks the rest."""
    table = struct.unpack("<IIIHHIH", dos.uc.mem_read(0x50011, 22))
    assert (table[0],) + table[2:5] == (0x54000, 0x50006, 0, 0x58), table
    if table[5:] in ((0x1111, 8), (0x2222, 8)):
        assert table[1] == 0x50000, hex(table[1])
    else:       # leads to a copy of the GDTR with our selectors
        assert dos.segment * 16 < table[1] < dos.segment * 16 + SIZE, hex(table[1])
        assert dos.uc.mem_read(table[1], 6) == struct.pack("<HI", 0x3FFF, 0x00410010)
    return table[5:]


def reset_switch(dos):
    """Our code in protected mode does this if the game changes its GDT."""
    dos.uc.mem_write(0x50011 + 4, struct.pack("<I", 0x50000))
    dos.uc.mem_write(0x50011 + 16, struct.pack("<IH", 0x1111, 8))


def test_catch():
    dos = game("/CATCH")
    assert "catching the NMI of games" in dos.text
    dos.dos_calls(8 * 4)
    assert switch_target(dos) == (0x1111, 8) and not dos.written    # waits until it is stable
    dos.dos_calls(8)
    offset, selector = switch_target(dos)
    # the three descriptors are in the last free place
    assert selector == 0x413E08 - 0x410010 and dos.written == [0x00404E08], dos.written
    base = dos.segment * 16
    assert dos.physical(dos.written[0], 24) == (descriptor(base, 0xFFFF, 0x9B)
                                                + descriptor(base, 0xFFFF, 0x93)
                                                + bytes.fromhex("FFFF00000093CF00"))
    code = dos.memory()[offset:offset + 10]
    assert code[:2] == b"\x2E\x8E" and code[5:7] == b"\x2E\x8E", code.hex()   # loads DS and ES
    assert nmi_entry(dos) == SBEINIT            # only changed in protected mode

    for vector in (0x21, 0x08, 0x0F, 0x10, 0x33, 0x73, 0x77):   # every way prepares a switch
        reset_switch(dos)
        interrupt(dos, vector)
        assert switch_target(dos) == (offset, selector), hex(vector)
    interrupt(dos, 0x08)                        # already done
    dos.dos_calls(8 * 10)
    assert len(dos.written) == 1 and switch_target(dos) == (offset, selector)

    dos.pm_nmi(0x01A00271, 0x3F)                # MIDI command
    for value in range(20):
        dos.pm_nmi(0x00A00271, 0x90 + value)    # MIDI data
    dos.pm_nmi(0x01200271)                      # MIDI status read
    dos.pm_nmi(0x4CA00271, 0x10)                # Sound Blaster
    dos.pm_nmi(0x00000271)                      # something else
    text = again(dos).text
    assert ("Our handler: selector %04X, prepared 1, redirected 8\r" % selector
            in text), text
    assert "Switches 0, with another GDT 0, renewed 0" in text, text
    assert ("NMIs 24: MIDI 22, SB 1, AdLib 0, DMA 0, PIC 0, other 1\r"
            in text), text
    assert "First MIDI bytes: 90 91 92 93 94 95 96 97 98 99 9A 9B 9C 9D 9E 9F\r" in text, text
    assert "Last MIDI bytes: 94 95 96 97 98 99 9A 9B 9C 9D 9E 9F A0 A1 A2 A3\r" in text, text


def interrupt(dos, vector, ax=0x5678):
    """The extender passes an interrupt on to real mode. No register may change."""
    segment, offset = 0x0300, 0x0123
    dos.uc.mem_write(segment * 16 + offset, b"\xCF")
    r = dos.call(*dos.vectors[vector], struct.pack("<3H", RETURN, 0, 0x0202),
                 {UC_X86_REG_EAX: 0x12340000 | ax, UC_X86_REG_DS: 0x1111, UC_X86_REG_ES: 0x2222})
    assert r[UC_X86_REG_EAX] == 0x12340000 | ax and r[UC_X86_REG_ESP] == 0x800


def test_other_gdt():
    """The game goes back to its first GDT, which doesn't have our selectors."""
    dos = game("/CATCH")
    dos.dos_calls(8 * 5)
    assert switch_target(dos) != (0x1111, 8)
    dos.uc.mem_write(0x50000, struct.pack("<HI", 0x9F, 0x47000))
    interrupt(dos, 0x08)
    assert switch_target(dos) == (0x1111, 8)
    dos.dos_calls(8 * 10)
    assert switch_target(dos) == (0x1111, 8) and len(dos.written) == 1
    dos.uc.mem_write(0x50000, struct.pack("<HI", 0x3FFF, 0x00410010))
    interrupt(dos, 0x08)
    assert switch_target(dos) != (0x1111, 8)
    reset_switch(dos)       # it also switches from another place
    dos.uc.mem_write(0x50011 + 16, struct.pack("<IH", 0x2222, 8))
    interrupt(dos, 0x08)
    assert switch_target(dos) == (0x2222, 8)


def test_new_gdt():
    """The game moves to a larger GDT while the table is still changed for the first one."""
    dos = game("/CATCH")
    dos.dos_calls(8 * 5)
    first = switch_target(dos)
    dos.uc.mem_write(0x50000, struct.pack("<HI", 0x3FF7, 0x00410010))
    dos.dos_calls(8 * 10)
    table = struct.unpack("<IIIHHIH", dos.uc.mem_read(0x50011, 22))
    assert table[5:] == first and dos.written == [0x00404E08] * 2    # uses the same place
    assert dos.uc.mem_read(table[1], 6) == struct.pack("<HI", 0x3FF7, 0x00410010)
    assert "prepared 2, redirected 2" in again(dos).text


def test_program_ends():
    """The next game may have its tables at the same places, so everything starts again."""
    for function in (0x4C00, 0x3100, 0x0000):
        dos = game("/CATCH")
        dos.dos_calls(8 * 5)
        assert switch_target(dos) != (0x1111, 8)
        interrupt(dos, 0x21, function)
        assert switch_target(dos) == (0x1111, 8)
        dos.extended[0x00404000] = b"\0" * 0x1000        # a new GDT without our selectors
        interrupt(dos, 0x08)
        dos.dos_calls(8 * 3)
        assert switch_target(dos) == (0x1111, 8) and len(dos.written) == 1
        dos.dos_calls(8 * 2)
        assert switch_target(dos) != (0x1111, 8) and len(dos.written) == 2


def test_messages():
    """Finds MIDI messages with missing bytes."""
    for data, broken, left in (("903C40 3C00 F8 C005 06 B007F87F D010 E00040 FE", 0, 0),
                               ("F07E7F0901F7 903C40 F3 05 40", 0, 0),
                               ("90 3C 80 3C 40", 1, 0), ("903C40 3C 903C40", 1, 0),
                               ("C0 C005 D0 903C40 B0", 2, 2), ("903C40 B007", 0, 1),
                               ("40 40 40", 0, 0)):
        dos = install(arguments="/CATCH")
        at = dos.segment * 16 + dos.memory().index(b"PMC9") + 4 + 12
        dos.uc.mem_write(at, b"\x08")       # as if there was a game: code_selector
        for byte in bytes.fromhex(data):
            dos.pm_nmi(0x00A00271, byte)
        text = again(dos).text
        assert ("MIDI bytes %d, incomplete messages %d, missing at the end %d\r"
                % (len(bytes.fromhex(data)), broken, left) in text), (data, text)


def test_vectors():
    """Without /CATCH, only the vectors for NMI and DOS change. Unused ones stay 0."""
    changed = {v for v, target in install(arguments="/WATCH").vectors.items() if target[0] != 0x300}
    assert changed == {2, 0x21}, changed
    dos = CatchDos(sys.argv[1], "/CATCH", vectors={0x33: (0, 0)})
    assert dos.vectors[0x33] == (0, 0) and dos.vectors[0x73][0] == dos.vectors[2][0]
    assert 0x67 not in dos.vectors


def test_game_has_ended():
    """The tables are still there, but their memory is free or the chain is broken."""
    for break_chain in (False, True):
        dos = game("/CATCH")
        if break_chain:
            dos.uc.mem_write(0x40000, b"X")
        else:
            memory_blocks(dos, owner=0)
        dos.dos_calls(8 * 10)
        assert switch_target(dos) == (0x1111, 8) and not dos.written


def test_watch_only_reads():
    dos = game("/WATCH")
    dos.dos_calls(8 * 10)
    assert switch_target(dos) == (0x1111, 8) and not dos.written
    assert "Our handler" not in again(dos).text


def test_no_catch():
    """Nothing is installed without SBEINIT, or if the descriptor table is full."""
    dos = install(arguments="/CATCH")
    put_task(dos, entries=())
    memory_blocks(dos)
    dos.written = []
    dos.dos_calls(8 * 10)
    assert not dos.written and "Our handler" not in again(dos).text
    dos = game("/CATCH", free=0)
    dos.extended[0x00403000] = dos.extended[0x00403000][:0xD8] + b"\x55" * (0x1000 - 0xD8)
    dos.dos_calls(8 * 10)
    assert switch_target(dos) == (0x1111, 8) and not dos.written


def test_unknown_task():
    dos = install(arguments="/WATCH")
    put_task(dos, switch=False)
    dos.dos_calls()
    assert "Game: its tables were not found" in again(dos).text
    dos = install(arguments="/WATCH")
    put_task(dos, page=0)
    dos.dos_calls()
    text = again(dos).text
    assert "task 00A8 at 00211A40" in text and "physical 00000000\r" in text, text


def test_no_tables():
    dos = install(arguments="/WATCH")
    dos.put_table(0x40000, gates=31)                # too short
    dos.put_table(0x42000, selector=0)
    dos.put_table(0x44000, kind=0x0E00)             # not present
    dos.put_table(0x46000, kind=0x9E00)             # not a system descriptor
    dos.put_table(0x48000, kind=0x8E01)
    dos.dos_calls()
    assert " 0 interrupt tables" in again(dos).text


def test_many_tables():
    dos = install(arguments="/WATCH")
    for i in range(6):
        dos.put_table(0x40000 + 0x1000 * i)
    dos.dos_calls()
    text = again(dos).text
    assert " 4 interrupt tables" in text and "43000 |" in text and "44000 |" not in text, text


def test_not_watched():
    dos = install()
    assert dos.vectors[0x21] == OLD_INT21 and "not watched" in again(dos).text


def test_problems():
    dos = install(emm=False)
    assert dos.code == 0 and "doesn't pass on" in dos.text and dos.kept
    assert "EMM386 caught 0, NMI 0, status BF" in dos.text
    dos = CatchDos(sys.argv[1], cards=[])
    assert dos.code == 1 and dos.kept is None and dos.vectors[2] == OLD_NMI
    dos = CatchDos(sys.argv[1], "/X")
    assert dos.code == 2 and dos.kept is None


def test_screen():
    dos = install(arguments="/WATCH")
    put_task(dos, entries=(0, 1, 2))
    dos.nmi(0x00A00271, 0x90)
    dos.access(0x330, 0x90)
    dos.dos_calls()
    for text in (dos.text, again(dos).text, CatchDos(sys.argv[1], "/X").text):
        lines = text.replace("\r", "").split("\n")
        assert max(map(len, lines)) < 80 and len(lines) < 24, text


if __name__ == "__main__":
    failed = 0
    for name, test in list(globals().items()):
        if name.startswith("test_") and callable(test):
            try:
                test()
                print("ok    ", name)
            except Exception as e:
                failed += 1
                print("FAILED", name, type(e).__name__, str(e)[:1500])
    sys.exit(1 if failed else 0)
