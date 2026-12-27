"""Runs A2MIDI.EXE in a CPU emulator against a simulated Audigy 2 ZS with voices.

Usage: python test_a2midi.py A2MIDI.EXE    (needs: pip install unicorn)
SPDX-License-Identifier: MIT

The real loader runs in a simulated DOS. Then the 32 bit engine runs as the loader has left
it in extended memory, and plays with the simulated voices of test_midvoice.py. The way from
a game to the engine (call_engine in catch.asm) needs protected mode, which isn't simulated
here.
"""
import ctypes
import functools
import math
import os
import random
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_midcatch as mc
import test_midvoice as mv
from test_midvoice import ALL, ONE_SHOT, SAMPLE, SILENT, XMS, near, soundfont
from unicorn import UC_ARCH_X86, UC_HOOK_INSN, UC_MODE_32, UC_PROT_ALL, Uc, UcError
from unicorn.x86_const import *

FIRST = 4096 * 2048 + 128       # address of the first sample of the file for the card
STOP = 0x7F000000


class Card(mv.VoiceCard):
    """Also knows what happens when a voice is released or changed."""

    def __init__(self, **options):
        super().__init__(**options)
        self.fading, self.changes, self.accesses = {}, [], 0
        self.access_time = 0                        # in samples
        self.restless = False                       # voices go on after a stop
        self.stops = 0                              # so many stops have no effect

    def volume(self, voice):
        if voice in self.fading:
            start, value, level = self.fading[voice]
            fall = (self.time - start) / 48000 / mv.seconds("decay", value) * 100
            return int(level * 10 ** (-fall / 20)) if fall < 96 else 0
        return super().volume(voice)

    def read(self, offset, size):
        self.accesses += 1
        self.time += self.access_time
        if offset == 0x10:
            self.time -= 5                          # a program that waits is faster there
        return super().read(offset, size)

    def write(self, offset, size, value, interrupts_on):
        self.accesses += 1
        self.time += self.access_time
        reg, voice = self.ports[0] >> 16, self.ports[0] & 0x3F
        assert offset == 0 or reg in self.shared or 16 <= voice < 62, "a voice of SBEINIT"
        if self.restless and offset == 4 and reg in (0, 1) and value == 0:
            return
        if self.stops and offset == 4 and reg == 0 and value == 0 and self.voices[voice][0]:
            self.stops -= 1
            return
        if offset == 4 and reg == 0x12 and value & 0x8080 == 0x8080:
            self.fading[voice] = self.time, value & 0x7F, self.volume(voice)
        elif offset == 4 and reg == 0x12:
            self.fading.pop(voice, None)
        elif offset == 4 and voice in self.running and reg not in (0, 1, 2, 3, 0x0C, 0x0D):
            self.changes.append((voice, reg, value))
        elif offset == 4 and voice in self.running and reg == 1 and value >> 16:
            self.changes.append((voice, reg, value))
        super().write(offset, size, value, interrupts_on)

    def playing(self):
        """Voices that aren't released."""
        return sorted(v for v in self.running if v not in self.fading)


class Engine:
    """The 32 bit engine in the simulated extended memory."""

    def __init__(self, card):
        self.card, self.error = card, None
        uc = self.uc = Uc(UC_ARCH_X86, UC_MODE_32)
        size = mv.XMS_KB * 1024
        self.buffer = (ctypes.c_char * size).from_buffer(card.pool)
        uc.mem_map_ptr(0, size, UC_PROT_ALL, ctypes.addressof(self.buffer))
        uc.mem_map(STOP & ~0xFFF, 0x1000)
        for function, insn in ((self.port_in, UC_X86_INS_IN), (self.port_out, UC_X86_INS_OUT)):
            uc.hook_add(UC_HOOK_INSN, function, None, 1, 0, insn)

    def port_in(self, uc, port, size, _):
        return self.access(lambda: self.card.read(port - self.card.io, size))

    def port_out(self, uc, port, size, value, _):
        self.access(lambda: self.card.write(port - self.card.io, size, value, False))

    def access(self, function):
        try:
            return function() & 0xFFFFFFFF if function else 0
        except TypeError:       # a write has no result
            return 0
        except Exception as e:
            self.error = self.error or e
            self.uc.emu_stop()
            return 0

    def header(self):
        names = ("signature entry size presets zones preset_count io unused_page first_voice "
                 "end_voice samples_start samples_end samples page_count most bytes notes voices "
                 "stolen loud held missing longest lost foreign0 foreign1 first0 first1 restless "
                 "position").split()
        return dict(zip(names, unpack_header(self.card.pool)))

    def event(self, number):
        h = self.header()
        self.uc.mem_write(h["size"] - 8, struct.pack("<2I", STOP, 0))   # return address
        self.uc.reg_write(UC_X86_REG_ESP, h["size"] - 8)
        self.uc.reg_write(UC_X86_REG_EAX, number)
        self.uc.reg_write(UC_X86_REG_EFLAGS, 2)
        index = self.card.ports[0]
        # The entry ends with a far return. Its near call is run instead.
        entry = h["entry"]
        assert self.card.pool[entry] == 0xE8 and self.card.pool[entry + 5] == 0xCB
        target = entry + 5 + struct.unpack_from("<i", self.card.pool, entry + 1)[0]
        self.uc.emu_start(target, STOP, timeout=5_000_000)
        if self.error:
            raise self.error
        assert self.uc.reg_read(UC_X86_REG_EIP) == STOP, "the engine doesn't return"
        assert self.uc.reg_read(UC_X86_REG_ESP) == h["size"] - 4
        assert self.card.ports[0] == index, "the index port has changed"

    def send(self, *data):
        for byte in data:
            self.event(byte)


def unpack_header(pool):
    return (bytes(pool[0:8]), *struct.unpack_from("<4I2HI2H4IH15I", pool, 8))


class DriverDos(mv.VoiceDos):
    """DOS with EMM386. The MIDI port leads to the engine."""

    def __init__(self, path, arguments="", card=None, files=None, emm=True, previous=None,
                 trap_works=True, full=False, fails=False, **options):
        self.full, self.fails = full, fails
        self.emm, self.previous, self.trap_works = emm, previous, trap_works
        self.kept, self.freed, self.sent, self.engine = None, [], [], None
        self.silenced = 0
        self.vectors = dict(previous.vectors) if previous else {2: mc.OLD_NMI}
        if not previous:
            for v in (0x21, 0x10, 0x16, 0x2F, 0x33, 0x23, *range(8, 16), *range(0x70, 0x78)):
                self.vectors[v] = mc.OLD_INT21
        else:
            self.engine, self.segment, self.table = (previous.engine, previous.segment,
                                                     previous.table)
        files = {"C:\\TEST.EXE": open(path, "rb").read(), **(files or {})}
        super().__init__(path, arguments, card or Card(), files, **options)

    def interrupt(self, number, user):
        w = self.uc.reg_write
        ax = self.reg(UC_X86_REG_AX)
        if self.previous:
            old, self.previous = self.previous, None
            self.uc.mem_write(old.segment * 16, bytes(old.uc.mem_read(old.segment * 16, 0x2100)))
            self.blocks = old.blocks
        if number == 0x21 and ax >> 8 == 0x35:
            segment, offset = self.vectors.get(ax & 0xFF, (0, 0))
            w(UC_X86_REG_ES, segment)
            w(UC_X86_REG_BX, offset)
        elif number == 0x21 and ax >> 8 == 0x25:
            self.vectors[ax & 0xFF] = self.reg(UC_X86_REG_DS), self.reg(UC_X86_REG_DX)
        elif number == 0x21 and ax >> 8 == 0x52:
            self.uc.mem_write(0x700 + 0x24, struct.pack("<H", 0x3F00))
            w(UC_X86_REG_ES, 0x70)
            w(UC_X86_REG_BX, 0x26)
        elif number == 0x21 and ax >> 8 == 0x49:
            self.freed.append(self.reg(UC_X86_REG_ES))
            self.carry(False)
        elif number == 0x21 and ax >> 8 == 0x31:
            self.kept, self.code = self.reg(UC_X86_REG_DX), ax & 0xFF
            self.uc.emu_stop()
        elif number == 0x2F and ax == 0x4A15:
            if self.emm:
                self.segment = self.reg(UC_X86_REG_DS)
                at = self.segment * 16 + self.reg(UC_X86_REG_SI)
                self.table = struct.unpack("<4H", self.uc.mem_read(at, 8))
                self.carry(False)
        else:
            super().interrupt(number, user)

    def xms_call(self, function, dx):
        if function == 0x0A:        # the pages may still be mapped to 0 before
            assert all(e == SILENT << 1 | i for i, e in enumerate(self.cards[0].page_table))
            self.engine = None
        super().xms_call(function, dx)
        if function == 0x09 and self.full:
            self.blocks.clear()
            self.uc.reg_write(UC_X86_REG_AX, 0)

    def flags(self):
        """Where the flags of the resident part are, and the flags: ready, both, silence."""
        at = self.segment * 16 + link(self)[0]
        return at, struct.unpack("<3H", self.uc.mem_read(at, 6))

    def port_out(self, port, size, value, user):
        if port == 0x330:
            assert size == 1 and self.kept is None and self.flags()[1][0] == 1
            self.sent.append(value & 0xFF)
            if self.trap_works:
                self.engine = self.engine or Engine(self.cards[0])
                self.engine.event(value & 0xFF)
        elif port == 0x331:                         # only used like end_notes in catch.asm
            at, (ready, _, silence) = self.flags()
            assert (size, value & 0xFF, ready, silence) == (1, 0xFF, 1, 1)
            self.uc.mem_write(at + 4, bytes(2))
            self.silenced += 1
            if self.fails:                          # an exception in the engine
                self.uc.mem_write(at, bytes(2))
                self.uc.mem_write(at + 16, struct.pack("<H", 14))
            else:
                self.engine.event(0x100)
        else:
            super().port_out(port, size, value, user)


class LaterDos(DriverDos):
    """A further call. The program isn't at the address of the resident part."""
    PSP = 0x2000


PIANO = (mv.noise(3000, 5), 500, 2900, 48000, 60, 0, 1)
FONT = soundfont(
    [("Piano", 0, 0, [[(41, 0)]]),
     ("Strings", 48, 0, [[(41, 1)]]),
     ("Variation", 48, 8, [[(41, 0), (43, ALL)]]),
     ("Kit", 0, 128, [[(41, 2)]]),
     ("Two", 5, 0, [[(41, 0), (17, -300)], [(41, 0), (17, 300)]])],
    [("piano", [[(54, 1), (53, 0)]]),
     ("strings", [[(54, 1), (38, 1200), (43, 0x3F00), (53, 1)],
                  [(54, 1), (38, 1200), (43, 0x7F40), (44, 0x4000), (53, 0)],
                  [(54, 1), (38, 1200), (43, 0x7F40), (44, 0x7F41), (53, 1)]]),
     ("kit", [[(43, 0x2424), (53, 2)], [(43, 0x2A2A), (57, 1), (53, 2)],
              [(43, 0x2E2E), (57, 1), (54, 1), (53, 1)]])],
    [PIANO, SAMPLE, ONE_SHOT])
FILES = {"GM.SF2": FONT}


def load(arguments="GM.SF2", card=None, files=FILES, **options):
    kind = LaterDos if options.get("previous") else DriverDos
    dos = kind(sys.argv[1], arguments, card, files, **options)
    lines = dos.text.replace("\r", "").split("\n")
    assert len(lines) <= 25 and max(map(len, lines)) < 80, dos.text
    return dos


def start(**options):
    dos = load(**options)
    assert dos.code == 0 and "The driver is ready" in dos.text, dos.text
    return dos.engine, dos.cards[0]


# --- Loader --------------------------------------------------------------------------

def test_load():
    dos = load()
    card, h = dos.cards[0], dos.engine.header()
    assert dos.code == 0 and "The driver is ready and uses 8 KB" in dos.text, dos.text
    assert "5 programs, 10 sounds" in dos.text and "Warning" not in dos.text, dos.text
    assert dos.kept * 16 < 8400 and dos.freed == [dos.ENV] and not dos.open
    assert dos.sent == [0xFE] and h["bytes"] == 1 and not card.touched
    assert h["io"] == 0xD800 and h["first_voice"] == 16 and h["unused_page"] == SILENT << 1
    data = [s for values, *_ in (PIANO, SAMPLE, ONE_SHOT) for s in values + [0] * 46]
    assert card.samples(FIRST - 128, len(data) + 256) == [0] * 128 + data + [0] * 128
    mapped = [i for i, e in enumerate(card.page_table) if e != SILENT << 1 | i]
    assert mapped == list(range(4096, 4096 + (len(data) + 256 + 2047) // 2048))
    presets = [struct.unpack_from("<4H", card.pool, h["presets"] + 8 * i) for i in range(5)]
    assert presets == [(0, 0, 0, 1), (0, 48, 1, 3), (8, 48, 4, 1), (128, 0, 5, 3),
                       (0, 5, 8, 2)], presets
    # everything that the resident part needs is in the memory that stays
    resident = dos.kept * 16 + dos.PSP * 16
    assert dos.vectors[2][0] == dos.vectors[0x21][0] == dos.segment
    assert dos.segment * 16 + 0xB00 < resident and dos.table[0] == 0x330 == dos.table[2] - 1
    for number, vector in dos.vectors.items():
        assert vector in (mc.OLD_NMI, mc.OLD_INT21) or vector[0] == dos.segment, hex(number)


def test_large_soundfont():
    """8 MB, 137 programs and 2055 sounds, like CT8MGM.SF2."""
    sample = (mv.noise(41000, 9), 500, 40000, 44100, 60, 0, 1)
    settings = [(n, 100) for n in range(5, 12)] + [(n, -3000) for n in range(33, 39)]
    zones = [[*settings, (43, k * 8 << 8 | (k * 8 - 7)), (54, k % 2)] for k in range(1, 16)]
    instruments = [("i", [[*z, (53, (i + k) % 100)] for k, z in enumerate(zones)])
                   for i in range(137)]
    presets = [("p", i % 128, i // 128 * 128, [[(41, i)]]) for i in range(137)]
    reads = []

    class Dos(DriverDos):
        def interrupt(self, number, user):
            if number == 0x21 and self.reg(UC_X86_REG_AX) >> 8 == 0x3F:
                reads.append(self.reg(UC_X86_REG_CX))
            super().interrupt(number, user)
    dos = Dos(sys.argv[1], "GM.SF2", None, {"GM.SF2": soundfont(presets, instruments,
                                                               [sample] * 100)})
    assert dos.code == 0 and "137 programs, 2055 sounds" in dos.text, dos.text
    assert "ready" in dos.text and "Warning" not in dos.text, dos.text
    assert len(reads) < 5000, len(reads)            # otherwise loading takes too long
    engine, card = dos.engine, dos.cards[0]
    engine.send(0xC5, 77, 0x95, 60, 100)
    address = card.starts[0][1][8] & 0xFFFFFF
    assert address == FIRST + 61 + (77 + 7) % 100 * 41046
    assert card.samples(address - 61, 200) == sample[0][:200]


@functools.lru_cache(None)
def link_offset():
    """Where struct engine_link is in the resident part, which is the start of the program."""
    exe = open(sys.argv[1], "rb").read()
    start = struct.unpack_from("<H", exe, 8)[0] * 16
    return exe.index(struct.pack("<H2I", 0xFFFF, 0, 0), start) - 16 - start


def link(dos):
    memory = bytes(dos.uc.mem_read(dos.segment * 16, 0x1000))
    at = link_offset()
    names = "ready both silence busy calls refused fault i0 i1 i2 i3 base entry sel stack".split()
    return at, dict(zip(names, struct.unpack_from("<4H2IH4I2IHI", memory, at)))


def test_descriptors():
    """The tables for the switch to the engine."""
    dos = load()
    h = dos.engine.header()
    at, values = link(dos)
    assert values["ready"] == 1 and values["base"] == XMS and values["sel"] == 8, values
    assert values["entry"] == h["entry"] and values["stack"] == h["size"]
    memory = bytes(dos.uc.mem_read(dos.segment * 16, 0x1000))
    at += struct.calcsize("<4H2IH4I2IHI")
    limit, gdt, idt_limit, idt = struct.unpack_from("<HIHI", memory, at)
    assert (limit, idt_limit) == (39, 159)
    base = dos.segment * 16
    for i, (where, kind, big) in enumerate(((XMS, 0x9A, 0xC0), (XMS, 0x92, 0xC0),
                                            (base, 0x9A, 0), (base, 0x92, 0))):
        d = memory[gdt - base + 8 * (i + 1):][:8]
        assert d[2] | d[3] << 8 | d[4] << 16 | d[7] << 24 == where and d[5] == kind
        size = (d[0] | d[1] << 8 | (d[6] & 15) << 16)
        assert d[6] & 0xF0 == big
        if big:
            assert h["presets"] + 40 <= (size + 1) * 4096 < 0x9000 + 4096
        else:
            assert size == 0xFFFF
    for i in range(20):
        low, selector, kind, high = struct.unpack_from("<4H", memory, idt - base + 8 * i)
        assert (selector, kind, high) == (0x18, 0x8E00, 0)
        assert memory[low:low + 2] == bytes((0x6A, i)), i          # PUSH number


def test_problems():
    for options, message in (
            ({"card": Card(large=True)}, "unknown format"),
            ({"card": Card(table=0)}, "run SBEINIT first"),
            ({"xms": False}, "not enough extended memory"),
            ({"emm": False}, "EMM386 doesn't pass on"),
            ({"wrong_memory": True}, "can't load the engine"),
            ({"files": {}}, "can't open the file"),
            ({"files": {"GM.SF2": FONT[:-60]}}, "incomplete"),
            ({"files": {"GM.SF2": FONT.replace(b"ifil\4\0\0\0\2", b"ifil\4\0\0\0\3")}}, "SF3"),
            ({"files": {"GM.SF2": soundfont([("X", 0, 0, [[(41, 0)]])],
                                             [("i", [[(53, 9)]])], [SAMPLE])}}, "damaged"),
            ({"files": {"C:\\TEST.EXE": b"MZ" + bytes(100), **FILES}}, "contain the engine")):
        dos = load(**options)
        assert dos.code == 1 and dos.kept is None and message in dos.text, (message, dos.text)
        assert not dos.blocks and not dos.cards[0].touched and dos.vectors[2] == mc.OLD_NMI
        assert all(e == SILENT << 1 | i for i, e in enumerate(dos.cards[0].page_table))
    for arguments, code in (("", 2), ("A.SF2 B.SF2", 2), ("A.SF2 /X", 2), ("/?", 0), ("/help", 0)):
        dos = load(arguments)
        assert dos.code == code and "Usage" in dos.text and dos.kept is None
    for arguments in ("/STATUS", "/TEST"):
        dos = load(arguments)
        assert dos.code == 1 and "isn't loaded" in dos.text and dos.kept is None
    dos = load(trap_works=False)
    assert dos.code == 1 and "test of the engine failed" in dos.text and "NMIs" in dos.text


def test_no_silence_after_a_sound():
    data = [("X", 0, 0, [[(41, 0)]])], [("i", [[(1, -200), (53, 0)]])], [ONE_SHOT]
    assert "Warning: 1 sounds don't end" in load(files={"GM.SF2": soundfont(*data)}).text


def test_summary():
    dos = load()
    assert "Choose General MIDI on port 330" in dos.text and "NMIs" not in dos.text
    second = load("", dos.cards[0], previous=dos)
    assert second.code == 0 and "ready for General MIDI on port 330.\r" in second.text, second.text
    assert "No music has arrived yet" in second.text and "NMIs" not in second.text
    dos.engine.send(0x90, 60, 100, 0xC3, 77, 0x93, 60, 100)
    text = load("", dos.cards[0], previous=dos).text
    assert "Notes so far: 2, without a sound: 1\r" in text and "No music" not in text, text
    dos.uc.mem_write(dos.segment * 16 + link(dos)[0], bytes(2))         # the engine is off
    text = load("", dos.cards[0], previous=dos).text
    assert "stopped after an error" in text and "is ready" not in text, text
    dos = load()                                    # stopped before the first note
    dos.uc.mem_write(dos.segment * 16 + link(dos)[0], bytes(2))
    text = load("", dos.cards[0], previous=dos).text
    assert "stopped after an error" in text and "No music" not in text, text


def test_other_version():
    """A resident driver of another version is recognized, and nothing is changed."""
    dos = load()
    at = dos.segment * 16 + bytes(dos.uc.mem_read(dos.segment * 16, 0x1000)).index(b"A2MIDI11")
    dos.uc.mem_write(at, b"A2MIDI10")
    for arguments in ("", "/STATUS", "GM.SF2"):
        second = load(arguments, dos.cards[0], previous=dos)
        assert second.code == 1 and second.kept is None and "another version" in second.text


def test_status():
    dos = load()
    dos.engine.send(0x90, 60, 100, 0x99, 36, 100, 0xC3, 77, 0x93, 60, 100)
    second = load("/status", dos.cards[0], previous=dos)
    assert second.code == 0 and second.kept is None
    assert "port 330, engine at 01500400, ready" in second.text, second.text
    assert "12 bytes, 3 notes, 1 without a sound" in second.text, second.text
    assert "2 started, 2 at the same time\r" in second.text, second.text
    assert "notes: 0, still" in second.text, second.text
    again = load("/BOTH", dos.cards[0], previous=dos)
    assert again.code == 1 and "/BOTH needs a soundfont" in again.text


# --- Another soundfont ---------------------------------------------------------------

OTHER = (mv.noise(9000, 77), 100, 8900, 44100, 60, 0, 1)
SMALL = soundfont([("Other", 0, 0, [[(41, 0)]])], [("i", [[(54, 1), (53, 0)]])], [OTHER])
BOTH_FILES = {"GM.SF2": FONT, "B.SF2": SMALL}


def handle(dos):
    at = link(dos)[0] + struct.calcsize("<4H2IH4I2IHI") + 12 + 5 * 8 + 20 * 8 + 8
    return struct.unpack("<H", dos.uc.mem_read(dos.segment * 16 + at, 2))[0]


def switch(dos, arguments="B.SF2", files=BOTH_FILES, **options):
    return load(arguments, dos.cards[0], files, previous=dos, **options)


def check_font(dos, sample, count):
    """The soundfont is complete, and its first sound is played for a note."""
    card, values, h = dos.cards[0], link(dos)[1], dos.engine.header()
    assert values["ready"] == 1 and values["base"] == XMS and values["fault"] == 0xFFFF, values
    assert values["entry"] == h["entry"] and values["stack"] == h["size"] and values["silence"] == 0
    assert handle(dos) == 0x77 and list(dos.blocks) == [0x77] and dos.blocks[0x77][1] == 1
    assert h["preset_count"] == count and card.samples(FIRST, len(sample)) == sample
    mapped = [i for i, e in enumerate(card.page_table) if e != SILENT << 1 | i]
    assert mapped == list(range(4096, 4096 + h["page_count"]))
    before = len(card.starts)
    dos.engine.send(0x90, 72, 100)
    assert len(card.starts) == before + 1
    assert card.starts[-1][1][8] & 0xFFFFFF == FIRST + 61


def test_switch():
    """Also while notes are playing, and as often as you like."""
    dos = first = load()
    vectors = dict(dos.vectors)
    for number in range(4):
        card = dos.cards[0]
        dos.engine.send(0x90, 60, 100, 0xB0, 64, 127, 0x90, 62, 100, 0x80, 62, 0, 0x91, 50, 90)
        dos.engine.send(0x81, 50, 0)
        assert len(card.running) >= 3
        other = number % 2 == 0
        dos = switch(dos, "B.SF2" if other else "GM.SF2")
        assert dos.code == 0 and "ready with the new soundfont" in dos.text, dos.text
        assert "Warning" not in dos.text and not dos.open
        assert dos.silenced == 1 and dos.sent == [0xFE] and dos.engine.header()["bytes"] == 1
        assert dos.kept is None and not dos.freed       # DOS frees the program, as usual
        assert dos.vectors == vectors and dos.segment == first.segment
        assert not card.running
        check_font(dos, (OTHER if other else PIANO)[0], 1 if other else 5)
    text = switch(dos, "").text
    assert "is ready for General MIDI" in text and "Notes so far: 1," in text, text


def test_switch_keeps_code():
    """Only the data changes in the resident part, and its tables are those of a first call."""
    dos = load("B.SF2", files=BOTH_FILES)
    later = switch(load())
    memory = [bytearray(d.uc.mem_read(d.segment * 16, dos.kept * 16 - 0x100))
              for d in (dos, later)]
    at = link(dos)[0]
    assert at == link(later)[0]
    end = at + struct.calcsize("<4H2IH4I2IHI") + 12 + 5 * 8 + 20 * 8 + 10
    assert memory[0][at:end] == memory[1][at:end]
    assert memory[0][end:end + 10] == bytes(10)     # the voices of SBEINIT
    assert memory[1][end:end + 10] == struct.pack("<H2I", 1, 0x300, 0)
    assert memory[0][end + 10:end + 0x800] == memory[1][end + 10:end + 0x800]


def test_switch_with_options():
    dos = load()
    assert link(dos)[1]["both"] == 0
    dos = switch(dos, "B.SF2 /BOTH /TEST")
    assert dos.code == 0 and link(dos)[1]["both"] == 1 and len(dos.sent) > 50
    dos = switch(dos, "GM.SF2 /STATUS")
    assert link(dos)[1]["both"] == 0 and "engine at 01500400, ready" in dos.text, dos.text


def test_switch_voices():
    """Voices of SBEINIT stay untouched, also those that are only known from before."""
    dos = load()
    card = dos.cards[0]
    dos.engine.send(0x90, 60, 100, 61, 100)
    take(card, 17)
    dos.engine.send(0xE0, 0, 9)
    assert dos.engine.header()["foreign0"] == 0x20300
    take(card, 17, running=False)
    dos = switch(dos)
    assert dos.code == 0, dos.text
    for key in range(30, 120):
        dos.engine.send(0x90, key, 100)
    h = dos.engine.header()
    assert h["foreign0"] == h["first0"] == 0x20300 and h["foreign1"] == 0, h
    assert len(card.running) == 45 and h["lost"] == 0
    dos = switch(switch(dos, full=True))            # also after a call that didn't work
    assert dos.code == 0 and dos.engine.header()["foreign0"] == 0x20300
    dos = load()                                    # taken after the last MIDI byte
    dos.engine.send(0x90, 60, 100, 61, 100)
    take(dos.cards[0], 17, running=False)
    dos = switch(dos)
    assert dos.code == 0 and dos.engine.header()["foreign0"] == 0x20300, dos.engine.header()
    card = Card()                                   # with interrupts for its voices
    card.shared.update({0x58: 1 << 20, 0x59: 0, 0x66: 0, 0x67: 1 << 8})
    h = switch(load(card=card)).engine.header()
    assert h["foreign0"] == 0x00100300 and h["foreign1"] == 1 << 8, h


def test_switch_in_upper_memory():
    """The BIOS copies from physical addresses, so a further call can't run there either."""
    class HighDos(LaterDos):
        PSP = 0xB000
    dos = load()
    dos.engine.send(0x90, 60, 100)
    for arguments in ("B.SF2", "", "/STATUS", "/TEST"):
        later = HighDos(sys.argv[1], arguments, dos.cards[0], BOTH_FILES, previous=dos)
        assert later.code == 1 and "Load it without LH" in later.text, later.text
        assert not later.silenced and not later.sent and len(later.cards[0].running) == 1
    check_font(later, PIANO[0], 5)


def test_switch_waits_for_voices():
    """The chip can show voices as running shortly after a stop."""
    dos = load()
    card = dos.cards[0]
    dos.engine.send(0x90, 60, 100, 61, 100, 62, 100)
    card.stops = 7
    dos = switch(dos)
    assert dos.code == 0 and card.stops == 0, dos.text
    check_font(dos, OTHER[0], 1)
    assert dos.engine.header()["foreign0"] == 0x300     # and they aren't lost
    dos = load()
    card = dos.cards[0]
    dos.engine.send(0x90, 60, 100)
    card.restless = True                            # never stops: nothing is changed
    later = switch(dos)
    assert later.code == 1 and "doesn't stop playing" in later.text, later.text
    assert "still uses the old soundfont" in later.text
    card.restless = False
    check_font(later, PIANO[0], 5)
    card.restless = True                            # an engine that has failed stays off
    later = switch(later, fails=True)
    assert later.code == 1 and "doesn't stop playing" in later.text, later.text
    assert "stopped after an error" in later.text and link(later)[1]["ready"] == 0
    card.restless = False
    later = switch(later)
    assert later.code == 0 and later.silenced == 0, later.text
    check_font(later, OTHER[0], 1)


def test_switch_problems():
    damaged = soundfont([("X", 0, 0, [[(41, 0)]])], [("i", [[(53, 9)]])], [SAMPLE])
    for files, message in (({}, "can't open the file"), ({"B.SF2": SMALL[:-60]}, "incomplete"),
                           ({"B.SF2": damaged}, "damaged")):
        dos = load()
        dos.engine.send(0x90, 60, 100)
        later = switch(dos, files=files)
        assert later.code == 1 and message in later.text, later.text
        assert later.silenced == 0 and len(later.cards[0].running) == 1     # it still plays
        check_font(later, PIANO[0], 5)
    dos = load()
    dos = switch(dos, full=True)
    assert dos.code == 1 and "not enough extended memory" in dos.text, dos.text
    assert "No soundfont is loaded, and SBEINIT plays" in dos.text, dos.text
    assert "still uses" not in dos.text
    for _ in range(2):
        values = link(dos)[1]
        assert (values["ready"], values["base"], handle(dos)) == (0, 0, 0) and not dos.blocks
        assert all(e == SILENT << 1 | i for i, e in enumerate(dos.cards[0].page_table))
        text = switch(dos, "").text
        assert "No soundfont is loaded, and SBEINIT plays" in text and "Notes" not in text, text
        text = switch(dos, "/STATUS").text
        assert "OFF" in text and "Engine: no soundfont" in text, text
        dos = switch(dos, full=True)                # again, now there is no old one
        assert dos.code == 1
    dos = switch(dos)
    assert dos.code == 0 and dos.silenced == 0, dos.text
    check_font(dos, OTHER[0], 1)


def test_switch_after_error():
    """Another soundfont also helps after an exception, or if loading was aborted."""
    dos = load()
    dos.engine.send(0x90, 60, 100)
    at = dos.segment * 16 + link(dos)[0]
    dos.uc.mem_write(at, bytes(2))
    dos.uc.mem_write(at + 16, struct.pack("<H", 13))
    assert "stopped after an error" in switch(dos, "").text
    dos = switch(dos)
    assert dos.code == 0 and dos.silenced == 0, dos.text
    check_font(dos, OTHER[0], 1)
    dos = load()
    card = dos.cards[0]
    card.page_table = [SILENT << 1 | i for i in range(8192)]
    card.pool[0:8] = bytes(8)
    dos.uc.mem_write(dos.segment * 16 + link(dos)[0], bytes(2))
    dos = switch(dos)
    assert dos.code == 0, dos.text
    check_font(dos, OTHER[0], 1)


def test_switch_after_damage():
    """A game has overwritten the engine. The card must not go on using memory that is free."""
    for ready, full in ((1, False), (0, True)):
        dos = load()
        card = dos.cards[0]
        dos.engine.send(0x90, 60, 100, 61, 100)
        card.pool[0:64] = bytes(64)
        dos.uc.mem_write(dos.segment * 16 + link(dos)[0], struct.pack("<H", ready))
        dos = switch(dos, full=full)
        assert dos.silenced == 0 and not card.running, dos.text
        if full:
            assert dos.code == 1 and "No soundfont is loaded," in dos.text, dos.text
            assert link(dos)[1]["ready"] == 0
            dos = switch(dos)
        assert dos.code == 0, dos.text
        check_font(dos, OTHER[0], 1)
    for key in range(30, 120):
        dos.engine.send(0x90, key, 100)
    assert len(card.running) == 46, len(card.running)               # no voice is lost
    dos = load()                                    # only the number of pages is wrong
    dos.engine.send(0x90, 60, 100)
    struct.pack_into("<I", dos.cards[0].pool, 48, 0x0001FFFF)
    assert dos.engine.header()["page_count"] == 0x0001FFFF
    dos = switch(dos)
    assert dos.code == 0 and dos.silenced == 0, dos.text
    check_font(dos, OTHER[0], 1)


def test_melody():
    """/TEST plays through the port, with the first call or later."""
    dos = load("GM.SF2 /TEST")
    card = dos.cards[0]
    assert dos.code == 0 and dos.kept and len(card.starts) == 12, len(card.starts)
    assert not card.playing()
    dos = load()
    second = load("/test", dos.cards[0], previous=dos)
    assert "Notes so far: 15, without a sound: 3" in second.text, second.text


# --- Resident part -------------------------------------------------------------------

class Resident(mc.CatchDos):
    """Uses the calls of handlers in test_midcatch.py for a loaded driver."""

    def __init__(self, dos):
        self.uc, self.cards = dos.uc, dos.cards
        self.segment, self.vectors = dos.segment, dos.vectors
        self.table = {dos.table[0]: dos.table[1], dos.table[2]: dos.table[3]}
        self.error, self.at = None, link(dos)[0]
        dos.block_move = lambda size: self.block_move(size // 2)

    def set(self, offset, value):
        self.uc.mem_write(self.segment * 16 + self.at + offset, struct.pack("<H", value))

    def get(self, offset, size=2):
        return int.from_bytes(self.uc.mem_read(self.segment * 16 + self.at + offset, size),
                              "little")

    def ready(self):
        """Whether a game is prepared, and how many games were."""
        at = self.segment * 16 + self.memory().index(b"PMC9") + 56
        return struct.unpack("<2H", self.uc.mem_read(at, 4))

    def pm_nmi(self, hcfg, al):
        """Like in test_midcatch.py, but returns what SBEINIT has got."""
        self.cards[0].ports[0x14] = hcfg
        memory = self.memory()
        offset = memory.index(b"\x66\x9C\x1E\x66\x50\x66\x53\x66\x52")
        at = self.segment * 16 + memory.index(b"PMC9") + 4
        self.uc.mem_write(at, struct.pack("<IH", 0x1100, 0x0300))
        self.uc.mem_write(at + 14, struct.pack("<H", self.segment))
        # stores EAX, EDX and the byte before the return address, then IRETD
        self.uc.mem_write(0x4100, bytes.fromhex("66A30020" "6689160420" "5589E5" "56501E"
                                                "8E5E06" "8B7602" "8A44FF" "1F" "A20820"
                                                "8B460AA30A20" "585E5D" "66CF"))
        r = self.call(self.segment, offset, struct.pack("<3I", mc.RETURN, 0, 0x0246),
                      {UC_X86_REG_EAX: 0x99990000 | al, UC_X86_REG_EDX: 0x330,
                       UC_X86_REG_DS: 0x0300})
        assert r[UC_X86_REG_EAX] == 0x99990000 | al and r[UC_X86_REG_ESP] == 0x800
        assert r[UC_X86_REG_EFLAGS] & 0xFFF == 0x246 and r[UC_X86_REG_DS] == 0x0300
        eax, edx, code, _, flags = struct.unpack("<2IBBH", self.uc.mem_read(0x5000, 12))
        assert eax >> 8 == 0x999900 and edx == 0x330
        assert flags & 0xFFF == 0x246, hex(flags)       # interrupts as in the game
        return eax & 0xFF, code


def test_sbeinit_is_silent():
    """The handler of SBEINIT gets FE instead of the notes, and only for them."""
    r = Resident(load())
    r.set(6, 1)                                     # busy: the engine isn't really called
    refused = r.get(12, 4)
    assert r.pm_nmi(0x00A00271, 0x90) == (0xFE, 0xEE)       # after an OUT instruction
    assert r.get(12, 4) == refused + 1
    assert r.pm_nmi(0x01A00271, 0x3F)[0] == 0x3F            # command
    assert r.get(12, 4) == refused + 1
    assert r.pm_nmi(0x01A00271, 0xFF)[0] == 0xFF            # reset: also for the engine
    assert r.get(12, 4) == refused + 2
    for hcfg in (0x01200271, 0x00200271, 0x4CA00271, 0x60A00271, 0x00000271):
        assert r.pm_nmi(hcfg, 0x90)[0] == 0x90
    assert r.get(12, 4) == refused + 2
    r.set(2, 1)                                     # /BOTH
    assert r.pm_nmi(0x00A00271, 0x90)[0] == 0x90
    r.set(2, 0)
    r.set(0, 0)                                     # the engine is off
    assert r.pm_nmi(0x00A00271, 0x90)[0] == 0x90


def test_pause_of_sound_blaster():
    """How many notes were played while no sound effect arrived."""
    dos = load()
    r = Resident(dos)
    r.set(6, 1)
    for count in (3, 5, 2):
        for _ in range(count):
            r.pm_nmi(0x00A00271, 0x40)
        r.pm_nmi(0x4CA00271, 0x40)
    r.pm_nmi(0x00A00271, 0x40)
    text = load("/STATUS", dos.cards[0], previous=dos).text
    assert "Longest pause of the Sound Blaster: 5 MIDI bytes, at the end 1\r" in text, text


def test_real_mode_port():
    r = Resident(load())
    r.set(6, 1)
    refused = r.get(12, 4)
    assert r.access(0x331) == 0x80
    r.access(0x331, 0x3F)
    assert r.access(0x331) == 0 and r.access(0x330) == 0xFE and r.access(0x331) == 0x80
    assert r.get(12, 4) == refused
    r.access(0x330, 0x90)
    assert r.get(12, 4) == refused + 1
    r.access(0x331, 0xFF)
    assert r.get(12, 4) == refused + 2 and r.access(0x331) == 0
    r.set(0, 0)     # the engine is off: SBEINIT gets everything
    result = r.call(r.segment, r.table[0x330], struct.pack("<2H", mc.RETURN, 0),
                    {UC_X86_REG_ECX: 4, UC_X86_REG_EDX: 0x330, UC_X86_REG_DS: r.segment})
    assert result[UC_X86_REG_EFLAGS] & 1


def test_many_games():
    """Each game is prepared, also after many others."""
    dos = load()
    r = Resident(dos)
    r.uc.mem_write(mc.OLD_INT21[0] * 16 + mc.OLD_INT21[1], b"\xCF")
    for number in range(7):
        mc.put_game(r)
        # the tables of the next game are at another place
        table = bytes(r.uc.mem_read(0x45670, 0x800))
        r.uc.mem_write(0x45670, bytes(0x800))
        r.uc.mem_write(0x45670 + 0x100 * number, table)
        r.uc.mem_write(0x50008, struct.pack("<I", 0x45670 + 0x100 * number))
        assert r.ready() == (0, number)
        r.dos_calls(8 * 8)
        assert r.ready() == (1, number + 1), number
        assert mc.switch_target(r) != (0x1111, 8)
        r.dos_calls(8 * 8)
        assert r.ready() == (1, number + 1)
        mc.interrupt(r, 0x21, (0x4C00, 0x4B00, 0x3100)[number % 3])
        assert mc.switch_target(r) == (0x1111, 8)
        r.uc.mem_write(0x45000, bytes(0x1000))
        r.uc.mem_write(0x46000, bytes(0x1000))
    assert dos.silenced == 5 and dos.error is None, dos.error       # at each end of a game


def test_no_search_without_engine():
    """It would only cost time, for example at each DOS call while a soundfont is loaded."""
    r = Resident(load())
    mc.put_game(r)
    r.set(0, 0)
    r.dos_calls(8 * 8)
    assert r.ready() == (0, 0)
    r.set(0, 1)
    r.dos_calls(8 * 8)
    assert r.ready() == (1, 1)


# --- Engine --------------------------------------------------------------------------

def db(value):
    """Attenuation of a MIDI volume in the steps of the card."""
    return 40 * math.log10(127 / value) / 0.375


def test_note():
    engine, card = start()
    engine.send(0x90, 72, 100)
    (voice, r, _), = card.starts
    assert voice == 16 and r[8] & 0xFFFFFF == FIRST + 61
    assert (r[6], r[7]) == (FIRST + 500, FIRST + 2900)
    near(r[0x18], 0xF000, 2)
    near(r[0x19] & 0xFF, db(100) * 2, 2)            # velocity and channel volume
    assert r[1] >> 8 & 0xFF == r[1] & 0xFF          # center
    assert card.playing() == [16]
    engine.send(0x80, 72, 0)
    assert not card.playing() and card.fading[16][1] == 0x7F
    engine.send(0x90, 60, 1, 60, 0)                 # running status, velocity 0
    assert len(card.starts) == 2 and not card.playing()


def test_programs():
    engine, card = start()

    def note(channel, key=60, velocity=100):
        before = len(card.starts)
        engine.send(0x90 | channel, key, velocity)
        return [(r[8] & 0xFFFFFF) - 61 - FIRST for _, r, _ in card.starts[before:]]
    second = 3046
    third = second + 5046
    assert note(0) == [0]
    engine.send(0xC0, 48)
    assert note(0) == [second] and note(0, 64, 64) == [0] and note(0, 64, 65) == [second]
    engine.send(0xB0, 0, 8)
    assert note(0) == [second]                      # not before the next program change
    engine.send(0xC0, 48)
    assert note(0) == [0]
    engine.send(0xB0, 0, 9, 0xC0, 48)               # unknown bank: the basic sound
    assert note(0) == [second]
    engine.send(0xC0, 5)
    assert note(0) == [0, 0]
    engine.send(0xC0, 99)
    assert note(0) == [] and engine.header()["missing"] == 1
    assert note(9, 36) == [third] and note(9, 60) == []
    engine.send(0xC9, 25, 0xB9, 0, 8)               # unknown drum kit: the basic one
    assert note(9, 36) == [third]
    assert note(1) == [0]                           # the other channels didn't change


def test_controllers():
    engine, card = start()
    engine.send(0x92, 60, 127)
    base = card.starts[0][1]

    def change(*data):
        card.changes.clear()
        engine.send(*data)
        return card.changes[:]
    (_, reg, value), = change(0xB2, 7, 50)
    assert reg == 0x19 and value >> 8 == base[0x19] >> 8
    near(value & 0xFF, db(50), 1.5)
    (_, reg, value), = change(0xB2, 11, 90)
    near(value & 0xFF, db(50) + db(90), 2)
    assert change(0xB2, 7, 0)[0][2] & 0xFF == 255
    change(0xB2, 7, 127, 11, 127)
    (_, reg, value), = change(0xE2, 0, 0)
    assert reg == 0x18
    near(value, 0xE000 - 4096 * 2 / 12, 3)
    near(change(0xE2, 0x7F, 0x7F)[0][2], 0xE000 + 4096 * 2 / 12, 3)
    near(change(0xB2, 101, 0, 100, 0, 6, 12)[0][2], 0xF000, 3)      # bend range
    assert change(0xE2, 0, 64)[0][2] == 0xE000
    near(change(0xB2, 101, 0, 100, 1, 6, 96)[0][2], 0xE000 + 4096 * 0.5 / 12, 3)   # fine tune
    change(6, 64)
    near(change(0xB2, 101, 0, 100, 2, 6, 61)[0][2], 0xE000 - 4096 * 3 / 12, 3)
    change(6, 64)
    assert change(0xB2, 99, 1, 98, 8, 6, 12) == []                  # not known
    for pan, left, right in ((0, 255, 0), (127, 0, 255), (64, None, None), (96, None, None)):
        (_, reg, value), = change(0xB2, 10, pan)
        part = 0.5 + ((pan or 1) - 64) / 126
        assert reg == 1 and value >> 16 == base[1] >> 16
        near(value >> 8 & 0xFF, 255 * (1 - part ** 3), 2)
        near(value & 0xFF, 255 * (1 - (1 - part) ** 3), 2)
        assert left is None or (value >> 8 & 0xFF, value & 0xFF) == (left, right)
    (_, reg, value), = change(0xB2, 1, 127)
    assert reg == 0x1D and value & 0xFF == base[0x1D] & 0xFF and value >> 8 == 5
    assert change(0xD2, 127)[0][2] >> 8 == 10
    result = dict((reg, value) for _, reg, value in change(0xB2, 121, 0))
    assert result[0x1D] == base[0x1D] and result[0x18] == 0xE000
    assert change(0xB3, 7, 5) == [] and change(0xB2, 91, 5) == []
    engine.send(0xB2, 7, 100, 10, 0, 1, 64, 0xE2, 0, 0, 0x92, 60, 127)      # for new notes
    r = card.starts[-1][1]
    assert r[1] & 0xFFFF == 0xFF00 and r[0x1D] >> 8 == 2 and r[0x18] < 0xE000
    near(r[0x19] & 0xFF, db(100), 1.5)


def test_sustain():
    engine, card = start()
    engine.send(0x90, 60, 100, 0xB0, 64, 127, 0x80, 60, 0, 0x90, 64, 100)
    assert card.playing() == [16, 17]
    engine.send(0x91, 64, 100, 0x81, 64, 0)         # another channel
    assert card.playing() == [16, 17]
    engine.send(0xB0, 64, 0)
    assert card.playing() == [17]                   # this key is still pressed
    engine.send(0xB0, 64, 127, 0x90, 64, 0, 0x90, 64, 90)
    assert len(card.playing()) == 1                 # the same key again
    engine.send(0xB0, 123, 0)
    assert len(card.playing()) == 1
    engine.send(0xB0, 121, 0)
    assert not card.playing()
    engine.send(0x90, 60, 100, 62, 100, 0xB0, 120, 0)
    assert not card.playing()


def test_groups():
    """An open hi-hat stops when the closed one starts."""
    engine, card = start()
    engine.send(0x99, 46, 100, 36, 100)
    assert len(card.playing()) == 2
    card.time += 100
    engine.send(42, 100)
    assert len(card.playing()) == 2 and card.fading[16][1] == 0x7F
    engine.send(0x90, 60, 100, 0x99, 42, 100)
    assert len(card.playing()) == 3


def test_end_of_sounds():
    """Voices are free again after the release and at the end of samples without a loop."""
    engine, card = start()
    for _ in range(46):
        engine.send(0x99, 36, 100)
        card.time += 10
    assert len(card.running) == 46 and engine.header()["stolen"] == 0
    card.time += 48000
    engine.send(0x99, 36, 100)
    assert list(card.running) == [16] and engine.header()["stolen"] == 0
    assert engine.header()["most"] == 46
    engine, card = start()
    for key in range(46):
        engine.send(0x90, key, 100, key, 0)
    card.time += 48000
    engine.send(0x90, 60, 100)
    assert list(card.running) == [16] and engine.header()["stolen"] == 0


def test_faded_sounds():
    """Voices are free as soon as nobody can hear them, also while a key is pressed."""
    engine, card = start()
    engine.send(0xC0, 48, 0x90, 60, 127, 60, 0)     # a slow release
    engine.send(0xC1, 48, 0x91, 60, 127)
    card.time += 1000
    engine.send(0x81, 60, 0)
    seconds = mv.seconds("decay", card.fading[17][1])
    card.time += 48000 * seconds * 0.5              # 50 dB less: still in use
    for key in range(30, 76):
        engine.send(0x92, key, 100)
    h = engine.header()
    assert (h["stolen"], h["loud"], h["held"], h["most"]) == (1, 0, 0, 46), h
    engine, card = start(files={"GM.SF2": soundfont(
        [("X", 0, 0, [[(41, 0)]])],
        [("i", [[(54, 1), (36, -2000), (37, 1000), (53, 0)]])], [PIANO])})
    engine.send(0x90, 60, 127, 0xB1, 7, 0, 0x91, 60, 127)
    card.volume = lambda voice: 0
    for key in range(61, 105):
        engine.send(0x90, key, 127)
    engine.send(0x90, 105, 127)                     # the first one has ended
    assert engine.header()["stolen"] == 0
    assert [voice for voice, _, _ in card.starts].count(16) > 1
    assert 17 in card.running                       # the silent channel can come back


def test_too_many_notes():
    """The quietest voices stop, best those that already fade out."""
    engine, card = start()
    for key in range(40, 86):
        engine.send(0x90, key, 127 if key % 2 else 60)
    assert len(card.playing()) == 46 and min(card.running) == 16
    card.time += 1000
    engine.send(0xC1, 48, 0x91, 50, 127)
    assert engine.header()["stolen"] == 1 and len(card.running) == 46
    voice = card.starts[-1][0]
    assert voice % 2 == 0                           # it was a quiet one
    card.time += 1000
    engine.send(0x81, 50, 0, 0x90, 100, 127)        # still loud, but released
    for key in range(101, 105):
        engine.send(0x90, key, 127)
    assert engine.header()["stolen"] == 6
    assert voice in [v for v, _, _ in card.starts[-5:]]
    engine.send(0xC2, 5)
    engine.send(0x92, 60, 100)                      # two voices, not the same one
    assert card.starts[-1][0] != card.starts[-2][0]


def test_busy_voices():
    """Voices that SBEINIT uses stay untouched, also if it starts them later."""
    card = Card(busy=(8, 9, 16, 40))
    engine, card = start(card=card)
    for key in range(30, 100):
        engine.send(0x90, key, 100)
    assert len(card.running) == 44 and not {8, 9, 16, 40} & card.touched
    engine, card = start(card=Card(busy=range(64)))
    engine.send(0x90, 60, 100, 0x80, 60, 0)
    assert not card.starts and engine.header()["missing"] == 1


def take(card, voice, running=True):
    """SBEINIT uses a voice for a sound effect. From then on, the engine must not touch it."""
    card.running.pop(voice, None)
    card.fading.pop(voice, None)
    speed = 0x1D660000 if running else 0
    card.voices[voice].update({0: speed, 1: speed, 2: 0xFFFFFFFF, 6: 0x100, 7: 0x300,
                               8: 0x01000180, 0x12: 0x80 if running else 0})
    card.busy = (*card.busy, voice)


def test_voice_is_taken():
    engine, card = start()
    engine.send(0x90, 60, 100, 61, 100, 62, 100, 63, 100)       # voices 16 to 19
    take(card, 17)
    engine.send(0xB0, 7, 50, 1, 9, 10, 9, 0xE0, 0, 9, 61, 0)
    engine.send(0xE0, 0, 9, 0x80, 61, 0)
    assert engine.header()["lost"] == 1 and engine.header()["foreign0"] == 0x20300
    take(card, 19)
    engine.send(0x90, 63, 100)                                  # the same key again
    take(card, 18)
    engine.send(0xB0, 120, 0)
    assert engine.header()["lost"] == 3
    take(card, 40, running=False)                               # paused: also not ours
    for key in range(30, 120):
        engine.send(0x90, key, 100)
    h = engine.header()
    assert len(card.running) == 42 and h["lost"] == 3, h
    assert h["foreign0"] == 0xE0300 and h["foreign1"] == 0x100, h
    assert h["first0"] == 0x300 and h["first1"] == 0 and h["position"] == 0xC0, h
    take(card, 50)
    for key in range(30, 60):                                   # when notes have to stop
        engine.send(0x90, key, 100)
    engine.event(0x100)
    assert engine.header()["lost"] == 4 and not card.playing()


def test_restless_voices():
    """The chip can show a voice as running after a stop. It is still ours."""
    engine, card = start()
    card.restless = True
    for _ in range(120):
        engine.send(0x99, 36, 100)
        card.time += 2000                           # longer than the sound
    h = engine.header()
    assert h["voices"] == 120 and h["missing"] == h["stolen"] == h["lost"] == 0
    assert h["foreign0"] == 0x300 and h["foreign1"] == 0 and h["restless"] > 70, h


def test_prepared_voices():
    """SBEINIT has switched on interrupts for a voice that doesn't play yet."""
    card = Card()
    card.shared.update({0x58: 1 << 20, 0x59: 0, 0x66: 0, 0x67: 1 << 8})
    engine, card = start(card=card)
    assert engine.header()["foreign0"] == 0x00100300 and engine.header()["foreign1"] == 1 << 8
    assert engine.header()["first0"] == 0x00100300 and engine.header()["first1"] == 1 << 8
    for key in range(30, 120):
        engine.send(0x90, key, 100)
    assert len(card.running) == 44 and not {8, 9, 20, 40} & card.touched
    assert card.shared[0x58] == 1 << 20 and card.shared[0x67] == 1 << 8


def test_changed_pages():
    dos = load()
    card = dos.cards[0]
    pages = dos.engine.header()["page_count"]
    assert f"Sample pages: {pages}, changed 0\r" in load("/STATUS", card, previous=dos).text
    card.page_table[4097] = 0x00400000 << 1 | 4097
    text = load("/STATUS", card, previous=dos).text
    assert f"Sample pages: {pages}, changed 1\r" in text, text
    assert "SBEINIT: 00000000 00000300, at the start 00000000 00000300\r" in text, text
    assert "Taken from us 0, last one at 000000, still running after a stop 0\r" in text, text


def test_messages():
    engine, card = start()
    engine.send(60, 100)                            # data without a status
    engine.send(0x90, 0xF8, 60, 0xFE, 0xFA, 100)    # clock inside of a message
    assert len(card.starts) == 1
    engine.send(0x80, 60, 0x90, 62, 100)            # a message that isn't complete
    assert len(card.starts) == 2 and len(card.playing()) == 2
    engine.send(0xF2, 1, 2, 60, 100, 0xF1, 5, 0xF6, 60, 100)    # no running status after them
    assert len(card.starts) == 2
    engine.send(0xA0, 60, 5, 0x90, 64, 100)
    assert len(card.starts) == 3


def test_system_messages():
    engine, card = start()
    engine.send(0xC0, 48, 0xB0, 7, 10, 0x90, 60, 127)
    card.changes.clear()
    engine.send(0xF0, 0x7F, 0x7F, 4, 1, 0, 64, 0xF7)            # volume of all channels
    near(card.changes[0][2] & 0xFF, min(255, db(10) + db(64)), 2)
    engine.send(0xF0, 0x7E, 0x7F, 9, 1, 0xF7)                   # reset
    assert not card.playing()
    engine.send(0x90, 60, 127)
    near(card.starts[-1][1][0x19] & 0xFF, db(100), 1.5)
    assert card.starts[-1][1][8] & 0xFFFFFF == FIRST + 61       # piano
    third = FIRST + 61 + 3046 + 5046
    for part, channel in ((0x10, 9), (0x11, 0), (0x19, 8), (0x1A, 10), (0x1F, 15)):
        for on in (0, 1):
            engine.send(0xF0, 0x41, 0x10, 0x42, 0x12, 0x40, part, 0x15, on, 0, 0xF7)
            before = len(card.starts)
            engine.send(0x90 | channel, 36, 100)
            assert (card.starts[before][1][8] & 0xFFFFFF == third) == bool(on), (part, on)
    engine.send(0xF0, 0x41, 0x10, 0x42, 0x12, 0x40, 0, 0x7F, 0, 0x41, 0xF7)
    engine.send(0x90, 36, 100)
    assert card.starts[-1][1][8] & 0xFFFFFF == FIRST + 61
    engine.send(0xF0, *range(100), *range(100), *range(100), 0xF7)      # a long one
    engine.send(0xF0, 1, 2, 0x90, 60, 100)                      # without an end
    assert card.playing()


def test_silence():
    """At the end of a game."""
    engine, card = start()
    engine.send(0xC0, 48, 0x90, 60, 100, 0xB0, 64, 127, 0x90, 70, 100, 0x80, 70, 0)
    engine.event(0x100)
    assert not card.playing() and all(f[1] == 0x7F for f in card.fading.values())
    engine.send(0x90, 60, 100)                      # the program stays
    assert card.starts[-1][1][8] & 0xFFFFFF == FIRST + 61 + 3046
    engine.send(0x80, 60, 0)                        # the pedal isn't pressed any more
    assert not card.playing()


def random_data(seed):
    """Whatever a game sends, the engine only does allowed things and doesn't hang."""
    engine, card = start()
    numbers = random.Random(seed)
    status = (0x80, 0x90, 0x90, 0x90, 0xB0, 0xB0, 0xC0, 0xD0, 0xE0, 0xF0)
    for _ in range(700):
        byte = numbers.randrange(256)
        if numbers.random() < 0.8:
            byte = byte & 0x7F if numbers.random() < 0.7 else (numbers.choice(status) | byte & 15)
        engine.event(byte)
        card.time += numbers.randrange(400)
    assert engine.header()["bytes"] == 701 and card.starts


for number in range(6):
    globals()[f"test_random_data_{number}"] = functools.partial(random_data, number)


def test_speed():
    """Each access to the card takes about half a microsecond, and the game waits."""
    engine, card = start()
    worst = card.accesses = 0
    card.access_time = 0.024                        # half a microsecond
    engine.send(0xC0, 5)                            # also looks at the voices of SBEINIT
    first = card.accesses
    assert first < 700, first
    for key in range(20, 110):
        for byte in (0x90, key, 100):
            card.accesses = 0
            engine.event(byte)
            worst = max(worst, card.accesses)
    assert worst < 700, worst
    worst = max(worst, first) * 0.024
    assert worst - 2 < engine.header()["longest"] < worst + 2, (worst, engine.header())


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
