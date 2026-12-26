"""Runs MIDVOICE.EXE in a CPU emulator against a simulated Audigy 2 ZS with voices.

Usage: python test_midvoice.py MIDVOICE.EXE    (needs: pip install unicorn)
SPDX-License-Identifier: MIT

The simulated voices follow VOICES.md. The tests calculate the expected register values
themselves, with floating point numbers. Whether the real chip behaves like that can only
be tested on a real card.
"""
import math
import mmap
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "test"))
import test_a2conf as a2
from unicorn.x86_const import *

TABLE, SILENT = 0x00308000, 0x00311000
XMS = 0x01500400            # above 16 MB, doesn't start at a page
XMS_KB = 20000
TICK = 48000 / 18.2         # samples


def seconds(kind, value):
    """Time of an envelope, from its register value (VOICES.md, section 4)."""
    first = 10.9 if kind == "attack" else 41.5
    return first / value if value < 16 else first / 16 * 2 ** ((16 - value) / 16)


class VoiceCard(a2.Card):
    def __init__(self, busy=(8, 9), large=False, table=TABLE, **options):
        super().__init__(**options)
        self.ports[0x14] = 0x00040001 if large else 0x00000001
        self.time, self.table_address, self.starts, self.running = 0.0, table, [], {}
        self.voices = [{r: 0 for r in (*range(0x20), 0x7C, 0x7D, 0x7E)} for _ in range(64)]
        self.shared = {r: 0xFFFFFFFF for r in (0x58, 0x59, 0x5C, 0x5D, 0x66, 0x67)}
        for v in busy:
            self.voices[v].update({0: 0x1D665555, 1: 0x1D66FF00, 2: 0xFFFFFFFF, 3: 0xFFFFFFFF,
                                   6: 0x100, 7: 0x300, 8: 0x180})
        self.busy, self.touched = busy, set()
        self.page_table = [SILENT << 1 | i for i in range(8192)]
        self.pool = mmap.mmap(-1, XMS_KB * 1024)    # its address starts at a page

    def volume(self, voice):
        t0, regs, release = self.running[voice]
        t = self.time - t0
        full = 65535 * 10 ** (-0.375 * (regs[0x19] & 0xFF) / 20)
        attack, decay = regs[0x11] & 0x7F, regs[0x12] & 0x7F
        rise = seconds("attack", attack) * 48000
        if attack == 0x7F:
            rise = 1
        if t < rise:
            return int(full * t / rise)
        level = (127 - (regs[0x12] >> 8 & 0x7F)) * 0.75
        fall = min(level, (t - rise) / 48000 / seconds("decay", decay) * 100)
        return int(full * 10 ** (-fall / 20))

    def read(self, offset, size):
        if offset == 0x10:
            self.time += 5
            return (int(self.time) & 0xFFFFF) << 6 | 17
        if offset == 0x04:
            reg, voice = self.ports[0] >> 16, self.ports[0] & 0x3F
            if reg == 0x40:
                return self.table_address
            if reg in self.shared:
                return self.shared[reg]
            if voice in self.running and reg == 0x02:
                return self.volume(voice) << 16 | 0xFFFF
            if voice in self.running and reg == 0x08:
                t0, regs, _ = self.running[voice]
                start, end = regs[6] & 0xFFFFFF, regs[7] & 0xFFFFFF
                at = (regs[8] & 0xFFFFFF) + int((self.time - t0) * (regs[1] >> 16) / 0x4000)
                if at >= end:
                    at = start + (at - start) % (end - start)
                return regs[8] & 0xFF000000 | at
            return self.voices[voice][reg]
        return super().read(offset, size)

    def write(self, offset, size, value, interrupts_on):
        assert offset in (0, 4) and size == 4 and not interrupts_on, hex(offset)
        if offset == 0:
            self.ports[0] = value
            return
        reg, voice = self.ports[0] >> 16, self.ports[0] & 0x3F
        if reg in self.shared:
            changed = self.shared[reg] ^ value      # only one bit, from 1 to 0
            assert voice == 0 and bin(changed).count("1") == 1 and not value & changed
            self.shared[reg] = value
            return
        assert voice not in self.busy, "this voice belongs to SBEINIT"
        assert reg in self.voices[voice] and reg not in (0x0E, 0x0F, 0x1E, 0x1F, 0x0B)
        self.touched.add(voice)
        regs = self.voices[voice]
        regs[reg] = value
        if reg == 0x12 and value & 0x80:
            if value & 0x8000:
                assert voice in self.running
                self.running[voice] = self.running[voice][:2] + (value & 0x7F,)
            else:
                self.running[voice] = self.time, dict(regs), None
                self.starts.append((voice, dict(regs), self.time))
                self.check_start(voice, regs)
        elif reg == 0x12:
            self.running.pop(voice, None)

    def check_start(self, voice, regs):
        assert regs[0] == regs[1] & 0xFFFF0000 and regs[9] == 64 << 25
        assert regs[4] == regs[5] == 0 and regs[0x0C] == regs[0x0D] == SILENT << 1 | 0x1FFF
        assert regs[0x7E] & 0xFFFF == 0x0504 and regs[0x7D] == 0
        assert regs[6] >> 24 == regs[7] >> 24 == 0          # nothing to buses C and D
        speed = 0x4000 * 2 ** ((regs[0x18] - 0xE000) / 4096)
        assert abs((regs[1] >> 16) - speed) <= 1 + speed * 0.0003      # half a cent
        rom = max(0, (regs[0x18] - 0xE000) >> 10)
        assert regs[8] >> 25 & 7 == rom and not regs[8] & 1 << 24
        for r in (0x58, 0x5C, 0x66):
            assert not self.shared[r + (voice >> 5)] >> (voice & 31) & 1

    def samples(self, address, count):
        """What the card finds at an address, through the page table."""
        out = []
        for i in range(address, address + count):
            entry = self.page_table[i >> 11]
            assert entry & 0x1FFF == i >> 11
            at = (entry & ~0x1FFF) >> 1 | (i & 0x7FF) << 1
            if at >> 12 == SILENT >> 12:
                out.append(0)
            else:
                out += struct.unpack_from("<h", self.pool, at - XMS)
        return out


class VoiceDos(a2.Dos):
    DRIVER = (0xE000, 0x0010)

    def __init__(self, path, arguments, card, files=None, xms=True, wrong_memory=False):
        self.files, self.open, self.xms = files or {}, {}, xms
        self.wrong_memory, self.blocks, self.moves, self.after = wrong_memory, {}, 0, None
        super().__init__(path, arguments, [card] if card else [])

    def tick(self, *_):
        card = self.cards[0]
        card.time += 37         # so waiting takes some time
        self.uc.mem_write(0x46C, struct.pack("<I", int(card.time / TICK)))

    def interrupt(self, number, user):
        ax, bx, cx, dx = (self.reg(r) for r in (UC_X86_REG_AX, UC_X86_REG_BX,
                                                UC_X86_REG_CX, UC_X86_REG_DX))
        w, mem = self.uc.reg_write, self.uc.mem_read
        ds = self.reg(UC_X86_REG_DS) * 16
        ah = ax >> 8
        if number == 0x2F and ax == 0x4300:
            if self.xms:
                w(UC_X86_REG_AX, 0x4380)
        elif number == 0x2F and ax == 0x4310:
            self.uc.mem_write(self.DRIVER[0] * 16 + self.DRIVER[1], b"\xCD\xF1\xCB")
            w(UC_X86_REG_ES, self.DRIVER[0])
            w(UC_X86_REG_BX, self.DRIVER[1])
        elif number == 0xF1:
            self.xms_call(ah, dx)
        elif number == 0x15 and ah == 0x87:
            self.block_move(cx * 2)
        elif number == 0x21 and ah == 0x3D:
            name = bytes(mem(ds + dx, 64)).split(b"\0")[0].decode().upper()
            self.carry(name not in self.files)
            handle = 5 + len(self.open)
            w(UC_X86_REG_AX, handle if name in self.files else 2)
            if name in self.files:
                self.open[handle] = [self.files[name], 0]
        elif number == 0x21 and ah == 0x3E:
            self.open.pop(bx, None)
            self.carry(False)
        elif number == 0x21 and ah == 0x42:
            data, at = self.open[bx]
            offset = struct.unpack("<i", struct.pack("<HH", dx, cx))[0]
            at = offset + (0, at, len(data))[ax & 0xFF]
            self.open[bx][1] = at
            w(UC_X86_REG_AX, at & 0xFFFF)
            w(UC_X86_REG_DX, at >> 16)
            self.carry(False)
        elif number == 0x21 and ah == 0x3F:
            data, at = self.open[bx]
            part = data[at:at + cx]
            self.uc.mem_write(ds + dx, part)
            self.open[bx][1] += len(part)
            w(UC_X86_REG_AX, len(part))
            self.carry(False)
        elif number == 0x21 and ah == 0x44 and bx in self.open:
            self.carry(False)
            w(UC_X86_REG_DX, 0x0002)    # a file
        elif number == 0x21 and ah == 0x43:
            self.carry(False)
            w(UC_X86_REG_CX, 0x20)
        else:
            super().interrupt(number, user)

    def xms_call(self, function, dx):
        w = self.uc.reg_write
        result, card = 1, self.cards[0]
        if function == 0x08:
            result = XMS_KB
            w(UC_X86_REG_DX, XMS_KB)
        elif function == 0x09:
            result = int(dx <= XMS_KB and not self.blocks)
            if result:
                self.blocks[0x77] = [dx * 1024, 0]
                w(UC_X86_REG_DX, 0x77)
        elif function == 0x0C:
            self.blocks[dx][1] += 1
            w(UC_X86_REG_DX, XMS >> 16)
            w(UC_X86_REG_BX, XMS & 0xFFFF)
        elif function == 0x0D:
            self.blocks[dx][1] -= 1
        elif function == 0x0A:
            assert self.blocks.pop(dx)[1] == 0 and not card.running
            assert all(e == SILENT << 1 | i for i, e in enumerate(card.page_table))
        elif function == 0x0B:
            at = self.reg(UC_X86_REG_DS) * 16 + self.reg(UC_X86_REG_SI)
            size, source, offset, segment, target, to = struct.unpack(
                "<IHHHHI", self.uc.mem_read(at, 16))
            assert source == 0 and size % 2 == 0 and to + size <= self.blocks[target][0]
            card.pool[to:to + size] = self.uc.mem_read(segment * 16 + offset, size)
        else:
            raise AssertionError(f"unexpected XMS function {function:#x}")
        w(UC_X86_REG_AX, result)

    def block_move(self, size):
        at = self.reg(UC_X86_REG_ES) * 16 + self.reg(UC_X86_REG_SI)
        d = bytes(self.uc.mem_read(at, 48))
        source, target = (d[i + 2] | d[i + 3] << 8 | d[i + 4] << 16 | d[i + 7] << 24
                          for i in (0x10, 0x18))
        card = self.cards[0]
        if TABLE <= source < TABLE + 0x8000:
            first = (source - TABLE) // 4
            data = struct.pack(f"<{size // 4}I", *card.page_table[first:first + size // 4])
            assert len(data) == size
        elif source >= XMS:
            assert source + size <= XMS + len(card.pool)
            data = bytes(card.pool[source - XMS:source - XMS + size])
            data = bytes(size) if self.wrong_memory else data
        else:
            assert source < 0xA0000
            data = bytes(self.uc.mem_read(source, size))
        if target < 0xA0000:
            self.uc.mem_write(target, data)
        else:
            assert TABLE <= target and target + size <= TABLE + 0x8000 and not card.running
            first = (target - TABLE) // 4
            card.page_table[first:first + size // 4] = struct.unpack(f"<{size // 4}I", data)
        self.uc.reg_write(UC_X86_REG_AX, 0)
        self.carry(False)


def run(arguments="", card=None, **options):
    card = card or VoiceCard()
    dos = VoiceDos(sys.argv[1], arguments, card, **options)
    lines = dos.text.replace("\r", "").split("\n")
    assert len(lines) <= 25 and max(map(len, lines)) < 80, dos.text
    assert not dos.blocks and not card.running, "memory or voices are still in use"
    assert all(e == SILENT << 1 | i for i, e in enumerate(card.page_table))
    assert all(card.voices[v][0] == 0 and card.voices[v][0x12] == 0 for v in card.touched)
    return dos, card


# --- Test tone -----------------------------------------------------------------------

def test_tone():
    class Card(VoiceCard):
        def check_start(self, voice, regs):
            super().check_start(voice, regs)
            address = (regs[8] & 0xFFFFFF) - 61
            assert address == regs[6] & 0xFFFFFF and (regs[7] & 0xFFFFFF) - address == 4800
            self.tone = self.samples(address - 3, 4800 + 100)
    dos, card = run(card=Card())
    assert dos.code == 0 and card.touched == {61}, dos.text
    for i, value in enumerate(card.tone[3:]):       # also after the end of the loop
        if i < 4800 + 90:
            assert abs(value - 12000 * math.sin(2 * math.pi * i / 96)) < 12, (i, value)
    assert card.tone[:3] == [0, 0, 0]
    levels = [regs[1] & 0xFFFF for _, regs, _ in card.starts]
    assert levels == [0xFF00, 0x00FF, 0xFFFF, 0xFFFF]
    words = dos.text.split()
    speed = dos.text.split("Speed: ")[1].split()
    assert abs(int(speed[0]) - int(speed[3])) <= 6 and int(speed[3]) >= 2400, dos.text
    volume = dos.text.split("Volume: ")[1].split()
    assert abs(int(volume[0], 16) - int(volume[4].strip(")"), 16)) < 120, dos.text
    attack = int(dos.text.split("Attack: ")[1].split()[0])
    decay = int(dos.text.split("36 dB: ")[1].split()[0])
    assert 850 < attack < 1100 and 1300 < decay < 1600, dos.text


def test_timeout():
    """The voice doesn't play at all. The program must end anyway."""
    class Dead(VoiceCard):
        def volume(self, voice):
            return 0
    dos, _ = run(card=Dead())
    assert "Attack: 0 ms" in dos.text and dos.code == 0, dos.text


# --- Soundfonts ----------------------------------------------------------------------

def noise(count, seed):
    return [((i * 7919 + seed * 104729) * 31 % 65521) - 32760 for i in range(count)]


def soundfont(presets, instruments, samples):
    """Builds a soundfont.

    presets: (name, program, bank, zones), zones: lists of (setting, value)
    instruments: (name, zones)
    samples: (data, loop start, loop end, rate, key, correction, type)"""
    def chunk(name, data):
        return name + struct.pack("<I", len(data)) + data + b"\0" * (len(data) & 1)

    def zones(owners):
        bags, settings, first = b"", b"", []
        for owner in owners:
            first.append(len(bags) // 4)
            for zone in owner:
                bags += struct.pack("<2H", len(settings) // 4, 0)
                for setting, value in zone:
                    settings += struct.pack("<2H", setting, value & 0xFFFF)
        first.append(len(bags) // 4)
        return first, bags + struct.pack("<2H", len(settings) // 4, 0), settings + bytes(4)

    first, pbag, pgen = zones([p[3] for p in presets])
    phdr = b"".join(struct.pack("<20s3H3I", n.encode(), program, bank, f, 0, 0, 0)
                    for (n, program, bank, _), f in zip(presets, first))
    phdr += struct.pack("<20s3H3I", b"EOP", 0, 0, first[-1], 0, 0, 0)
    first, ibag, igen = zones([i[1] for i in instruments])
    inst = b"".join(struct.pack("<20sH", n.encode(), f) for (n, _), f in zip(instruments, first))
    inst += struct.pack("<20sH", b"EOI", first[-1])
    data, shdr = [], b""
    for values, loop_start, loop_end, rate, key, correction, kind in samples:
        at = len(data)
        shdr += struct.pack("<20s5IBbHH", b"sample", at, at + len(values), at + loop_start,
                            at + loop_end, rate, key, correction, 0, kind)
        data += values + [0] * 46
    shdr += struct.pack("<20s5IBbHH", b"EOS", 0, 0, 0, 0, 0, 0, 0, 0, 0)
    pdta = b"".join(chunk(n, d) for n, d in (
        (b"phdr", phdr), (b"pbag", pbag), (b"pmod", bytes(10)), (b"pgen", pgen), (b"inst", inst),
        (b"ibag", ibag), (b"imod", bytes(10)), (b"igen", igen), (b"shdr", shdr)))
    info = chunk(b"ifil", struct.pack("<2H", 2, 1)) + chunk(b"INAM", b"odd")
    body = (b"sfbk" + chunk(b"LIST", b"INFO" + info)
            + chunk(b"LIST", b"sdta" + chunk(b"smpl", struct.pack(f"<{len(data)}h", *data)))
            + chunk(b"LIST", b"pdta" + pdta))
    return chunk(b"RIFF", body)


SAMPLE = (noise(5000, 1), 1000, 4900, 44100, 60, 0, 1)
ONE_SHOT = (noise(2500, 2), 0, 0, 22050, 62, -7, 1)
ALL = 0x7F00


def simple(zone=(), samples=(SAMPLE,), preset=(), program=0, bank=0):
    return soundfont([("Test piano", program, bank, [[*preset, (41, 0)]])],
                     [("inst", [[*zone, (53, 0)]])], list(samples))


def play(data, arguments="TEST.SF2", card=None, **options):
    dos, card = run(arguments, card, files={"TEST.SF2": data}, **options)
    assert dos.code == 0, dos.text
    return dos, card


def test_piano():
    class Card(VoiceCard):
        def check_start(self, voice, regs):
            super().check_start(voice, regs)
            address = (regs[8] & 0xFFFFFF) - 61
            assert self.samples(address - 3, 5067) == [0] * 3 + SAMPLE[0] + [0] * 64
            assert ((regs[6] & 0xFFFFFF) - address, (regs[7] & 0xFFFFFF) - address) == (1000, 4900)
    dos, card = play(simple([(54, 1)]), card=Card())
    assert "Test piano, 4 voices" in dos.text and len(card.starts) == 8, dos.text
    assert "4 of 4 voices have a sound" in dos.text, dos.text
    pitches = [regs[0x18] for _, regs, _ in card.starts]
    for pitch, key in zip(pitches, (60, 64, 67, 72) * 2):
        expected = 0xE000 + 4096 * math.log2(44100 / 48000) + 4096 * (key - 60) / 12
        assert abs(pitch - expected) <= 3, (pitch, expected)
    assert len({v for v, _, _ in card.starts}) == 4 and card.touched == {61, 60, 59, 58}


def test_one_shot():
    class Card(VoiceCard):
        def check_start(self, voice, regs):
            super().check_start(voice, regs)
            address = (regs[8] & 0xFFFFFF) - 61
            start, end = regs[6] & 0xFFFFFF, regs[7] & 0xFFFFFF
            assert self.samples(address, 2500) == ONE_SHOT[0]
            assert start >= address + 2500 and end - start >= 16
            assert self.samples(start - 8, end - start + 72) == [0] * (end - start + 72)
    _, card = play(simple(samples=[ONE_SHOT]), card=Card())
    expected = 0xE000 + 4096 * (math.log2(22050 / 48000) + (60 - 62) / 12 - 7 / 1200)
    assert abs(card.starts[0][1][0x18] - expected) <= 3


def cents(value):
    return 2 ** (value / 1200)


def near(got, expected, slack=1):
    assert abs(got - expected) <= slack, (got, expected)


def signed_byte(value):
    return value - 256 if value & 0x80 else value


def test_settings():
    """Every setting, compared with floating point numbers."""
    for variant in range(8):
        k = variant - 3
        value = {5: 100 * k, 6: -90 * k, 7: 200 * k, 8: 6000 + 900 * k, 9: 60 + 20 * k,
                 10: 500 * k, 11: 1500 * k, 13: 25 * k, 17: 120 * k, 21: -2000 + 900 * k,
                 22: -500 + 700 * k, 23: -4000 + 1000 * k, 24: -300 + 100 * k,
                 25: -3000 + 1100 * k, 26: -4000 + 1500 * k, 27: -2000 + 1000 * k,
                 28: -1000 + 1500 * k, 29: 400 + 100 * k, 30: -2000 + 1200 * k,
                 31: 10 * k, 32: -20 * k, 33: -5000 + 1300 * k, 34: -6000 + 1700 * k,
                 35: -1000 + 900 * k, 36: -500 + 1200 * k, 37: 300 + 100 * k,
                 38: -1000 + 1000 * k, 39: -15 * k, 40: 25 * k, 48: 100 + 30 * k, 51: k,
                 52: 9 * k, 56: 100 if k else 50, 58: 55 + k}
        _, card = play(simple(value.items()))
        for (_, r, _), key in zip(card.starts, (60, 64, 67, 72)):
            pitch = (key - value[58]) * value[56] + 100 * value[51] + value[52]
            expected = 0xE000 + 4096 * (math.log2(44100 / 48000) + pitch / 1200)
            near(r[0x18], min(expected, 65535), 3)
            near(r[0x19] >> 8, max(0, min(255, value[8] / 29.0 - 153)), 1.1)
            loudness = 40 * math.log10(127 / 100) + value[48] * 0.04
            near(r[0x19] & 0xFF, loudness / 0.375, 1.5)
            near(r[8] >> 28, min(15, value[9] / 15), 1)
            for got, part in ((r[1] >> 8 & 0xFF, 500 - value[17]), (r[1] & 0xFF, 500 + value[17])):
                near(got, 255 * (1 - (1 - part / 1000) ** 3), 1.5)
            for reg, setting in ((0x10, 33), (0x14, 25), (0x13, 21), (0x17, 23)):
                expected = max(0x8000 - cents(value[setting]) / 0.000666, 1)
                near(r[reg], expected, 2 + (0x8000 - expected) / 500)
            for reg, attack, hold, by_key in ((0x11, 34, 35, 39), (0x15, 26, 27, 31)):
                near(time_value("attack", cents(value[attack])), r[reg] & 0x7F, 1.2)
                hold_time = cents(value[hold] + (60 - key) * value[by_key])
                near(r[reg] >> 8, max(1, 127 - hold_time / 0.0882), 1.1)
            for reg, decay, sustain, by_key, level in ((0x12, 36, 37, 40, 127 - value[37] / 7.5),
                                                       (0x16, 28, 29, 32,
                                                        127 - value[29] * 0.127)):
                time = cents(value[decay] + (60 - key) * value[by_key])
                near(time_value("decay", time), r[reg] & 0x7F, 1.2)
                near(r[reg] >> 8, max(0, level), 1.1)
            for got, setting, full in ((r[0x1A] >> 8, 7, 1200), (r[0x1A] & 0xFF, 11, 7200),
                                       (r[0x1B] >> 8, 5, 1200), (r[0x1B] & 0xFF, 10, 3600),
                                       (r[0x1C] >> 8, 13, 120), (r[0x1D] >> 8, 6, 1200)):
                near(signed_byte(got), max(-128, min(127, value[setting] * 128 / full)))
            for got, setting in ((r[0x1C] & 0xFF, 22), (r[0x1D] & 0xFF, 24)):
                near(got, min(255, 8.176 * cents(value[setting]) / 0.039), 2)


def time_value(kind, time):
    """The register value for a time, as a fraction."""
    first = 10.9 if kind == "attack" else 41.5
    value = first / time
    if value > 16:
        value = 16 + 16 * math.log2(first / 16 / time)
    return max(1, min(127, value))


def test_extreme_settings():
    """Wrong values in a file must not cause wrong registers or a crash."""
    for extreme in (-32768, 32767):
        numbers = [n for n in range(5, 61) if n not in (12, 41, 43, 44, 45, 46, 47, 50, 53, 54, 57)]
        play(simple([(n, extreme) for n in numbers]))
        play(simple([(n, extreme) for n in numbers], preset=[(n, extreme) for n in numbers
                                                            if n != 58]))


def test_defaults():
    _, card = play(simple())
    r = card.starts[0][1]
    assert (r[0x10], r[0x14], r[0x13], r[0x17]) == (0x8000,) * 4
    assert r[0x11] == r[0x15] == 0x7F7F and r[0x12] == 0x7FFF and r[0x16] == 0x7F7F
    assert r[0x19] >> 8 == 0xFF and r[0x1A] == r[0x1B] == 0 and r[8] >> 28 == 0
    assert r[0x1C] in (0xD1, 0xD2) and r[0x1D] in (0xD1, 0xD2) and r[1] >> 8 & 0xFF == r[1] & 0xFF
    near(r[2] >> 16, 65535 * 10 ** (-0.375 * (r[0x19] & 0xFF) / 20), 120)   # at once


def test_zones():
    """Ranges, settings for all zones, and settings of presets."""
    data = soundfont(
        [("Other", 1, 0, [[(41, 0)]]),
         ("Zones", 5, 0, [[(48, 100), (17, 100)],                       # for all zones
                          [(43, 0x4000), (48, 200), (41, 0)],           # keys up to 64
                          [(43, 0x7F41), (44, 0x7F64), (41, 1)],        # keys from 65
                          [(44, 0x6300), (41, 0)],                      # velocity up to 99
                          [(17, 0)]]),                                  # no instrument
         ("Drums", 0, 128, [[(41, 1)]])],
        [("first", [[(48, 50), (17, -300), (52, 5)], [(43, 0x3C00), (53, 0)],
                    [(43, 0x7F3D), (17, -100), (53, 1)]]),
         ("second", [[(53, 1)], [(43, 0x4343), (53, 0)], [(43, 0x4343), (53, 2)]])],
        [SAMPLE, ONE_SHOT, (*SAMPLE[:6], 0x8001)])                      # the last one is in ROM
    dos, card = play(data, "TEST.SF2 6")
    assert "Zones, 5 voices" in dos.text, dos.text
    starts = [(r[0x19] & 0xFF, r[1] >> 8 & 0xFF, r[1] & 0xFF) for _, r, _ in card.starts[:5]]
    base = 40 * math.log10(1.27) / 0.375

    def level(part):
        return 255 * (1 - (1 - part / 1000) ** 3)
    # attenuation of instrument and preset, pan of instrument and preset
    expected = [(250, -200), (250, 0), (100, 100), (100, 100), (100, 100)]
    for (volume, left, right), (attenuation, pan) in zip(starts, expected):
        near(volume, base + attenuation * 0.04 / 0.375, 1.5)
        near(left, level(500 - pan), 1.5)
        near(right, level(500 + pan), 1.5)
    dos, card = play(data, "TEST.SF2 drums")
    assert "Drums, 4 voices" in dos.text, dos.text


def test_shared_samples():
    """Two zones with the same sample need its memory only once."""
    dos, _ = play(simple())
    one = soundfont([("Two", 0, 0, [[(41, 0)]])], [("i", [[(53, 0)], [(53, 0)]])], [SAMPLE])
    two, card = play(one)
    size = dos.text.split("voices, ")[1].split()[0]
    assert f"Two, 8 voices, {size} KB" in two.text and len(card.starts) == 16, two.text


def test_long_sample():
    """A sample of several MB, and one with address offsets."""
    count = 700000
    long = (noise(1000, 3) * (count // 1000), 100, count - 100, 48000, 60, 0, 1)

    class Card(VoiceCard):
        def check_start(self, voice, regs):
            super().check_start(voice, regs)
            if len(self.starts) == 1:
                address = (regs[8] & 0xFFFFFF) - 61
                self.data = self.samples(address, 40000), self.samples(address + 655000, 200)
                self.loop = (regs[6] & 0xFFFFFF) - address, (regs[7] & 0xFFFFFF) - address
    _, card = play(simple([(54, 1)], [long]), card=Card())
    assert card.data == (long[0][:40000], long[0][655000:655200])
    assert card.loop == (100, count - 100)
    offsets = [(0, -5), (4, 1), (1, -7), (2, 4), (45, 1), (3, -9), (50, -1), (54, 1)]
    _, card = play(simple(offsets, [long]), card=Card())
    assert card.data[0] == long[0][32763:72763]
    assert card.loop == (100 + 4 + 32768 - 32763, count - 100 - 9 - 32768 - 32763), card.loop


def test_wrong_loops():
    """Loops that aren't in the sample are ignored."""
    for start, end in ((0, 0), (100, 100), (400, 300), (100, 5001)):
        _, card = play(simple([(54, 1)], [(SAMPLE[0], start, end, 44100, 60, 0, 1)]))
        r = card.starts[0][1]
        assert (r[6] & 0xFFFFFF) - ((r[8] & 0xFFFFFF) - 61) >= 5000


def test_damaged_files():
    good = simple([(54, 1)])
    for data, message in ((b"", "isn't an SF2"), (b"RIFF\0\0\0\0WAVEfmt ", "isn't an SF2"),
                          (good[:-60], "incomplete"), (good[:60], "table is missing"),
                          (good[:good.index(b"pdta") + 4], "table is missing"),
                          (good.replace(b"smpl", b"abcd"), "samples are missing"),
                          (soundfont([("X", 0, 0, [[(41, 9)]])], [("i", [[(53, 0)]])], [SAMPLE]),
                           "damaged"),
                          (soundfont([("X", 0, 0, [[(41, 0)]])], [("i", [[(53, 9)]])], [SAMPLE]),
                           "damaged"),
                          (simple(samples=[(*SAMPLE[:6], 0x8001)]), "nothing to play"),
                          (simple(program=3), "no program 0 in bank 0")):
        dos, card = run("TEST.SF2", files={"TEST.SF2": data})
        assert dos.code == 1 and message in dos.text and not card.touched, (message, dos.text)
    dos, _ = run("NONE.SF2")
    assert dos.code == 1 and "can't open" in dos.text


def test_every_cut():
    """A file that ends too early never crashes the program."""
    good = simple([(54, 1)])
    for length in range(12, 200, 23):
        run("TEST.SF2", files={"TEST.SF2": good[:length]})
    for i in range(len(good) - 400, len(good), 37):
        run("TEST.SF2", files={"TEST.SF2": good[:i] + b"\xFF\xFF" + good[i + 2:]})


# --- Card and memory -----------------------------------------------------------------

def test_problems():
    for card, options, message in (
            (VoiceCard(large=True), {}, "unknown format"),
            (VoiceCard(table=0), {}, "run SBEINIT first"),
            (VoiceCard(), {"xms": False}, "not enough extended memory"),
            (VoiceCard(), {"wrong_memory": True}, "can't write the samples")):
        dos, card = run(card=card, **options)
        assert dos.code == 1 and message in dos.text and not card.starts, dos.text
    dos = VoiceDos(sys.argv[1], "", None)
    assert dos.code == 1 and "no usable Audigy" in dos.text


def test_busy_card():
    """Voices and pages that are in use stay untouched."""
    card = VoiceCard(busy=(8, 9, 60))
    dos, card = play(simple(), card=card)
    assert card.touched == {61, 59, 58, 57}
    dos, card = run(card=VoiceCard(busy=range(64)))
    assert dos.code == 1 and "no voice is free" in dos.text and not card.touched, dos.text
    for address, end in ((0x800000, 0x100), (0x7FFFF0, 0x800010)):
        card = VoiceCard()
        card.voices[8].update({7: end, 8: address})
        dos, card = run(card=card)
        assert dos.code == 1 and "is in use" in dos.text and not card.touched, dos.text
    card = VoiceCard()      # 8 bit samples: the same numbers are the lower half
    card.voices[8].update({7: 0x800100, 8: 0x01800000})
    assert run(card=card)[0].code == 0
    card = VoiceCard()
    card.page_table[4098] = 0x00400000 << 1 | 4098
    dos = VoiceDos(sys.argv[1], "", card)
    assert dos.code == 1 and "is in use" in dos.text and not card.touched, dos.text


def test_usage():
    for arguments in ("/?", "-h", "A.SF2 0", "A.SF2 129", "A.SF2 X", "A.SF2 1 2"):
        dos, card = run(arguments)
        assert dos.code == 2 and "Usage" in dos.text and not card.touched, arguments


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
