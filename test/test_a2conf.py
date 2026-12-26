"""Runs A2CONF.EXE in a CPU emulator against a simulated Audigy 2 ZS.

Usage: python test/test_a2conf.py A2CONF.EXE    (needs: pip install unicorn)
SPDX-License-Identifier: MIT

The simulated card starts in the state that SBEINIT leaves (FACTS.md, section 8).
The tests check the registers, the order of the steps, and the sound that the DSP
program produces.
"""
import struct
import sys

from unicorn import (UC_ARCH_X86, UC_HOOK_INSN, UC_HOOK_INTR, UC_HOOK_MEM_READ,
                     UC_MODE_16, Uc)
from unicorn.x86_const import *

NOP = (0x000CF0C0, 0x0F0C00C0)
SBEINIT_DSP = """
256 6 500 001 0C0 0C0  257 6 501 500 500 0C0  258 6 504 501 0C0 0C0
259 0 505 0C0 043 506  260 6 071 504 505 0C0  261 6 061 504 505 0C0
262 6 063 0C0 0C0 0C0  263 6 065 0C0 0C0 0C0  264 6 067 0C0 0C0 0C0
265 6 502 000 0C0 0C0  266 6 503 502 502 0C0  267 6 507 503 0C0 0C0
268 0 508 0C0 042 509  269 6 070 507 508 0C0  270 6 060 507 508 0C0
271 6 062 0C0 0C0 0C0  272 6 064 0C0 0C0 0C0  273 6 066 0C0 0C0 0C0
""".split()


class Card:
    """One PCI card with the EMU10K2 chip."""

    def __init__(self, revision=4, subsystem=0x2002, command=5, io=0xD800):
        self.io = io
        self.config = {0x04: command,       # I/O ports enabled
                       0x08: revision,
                       0x10: io | 1,        # base address
                       0x12: 0,
                       0x2C: 0x1102,        # subsystem vendor
                       0x2E: subsystem,
                       0x3C: 11}            # IRQ
        self.ports = {0x00: 0x00000000, 0x14: 0x00000001, 0x18: 0x4B00,
                      0x20: 0x00000000, 0x34: 0x00000000}
        self.chip = {0x53: 0x00000000, 0x54: 0x02108500, 0x55: 0x02108500,
                     0x56: 0x02108500, 0x5E: 0x0000F000, 0x76: 0x00000000}
        self.p16v = {0x16: 0x0000E4E4, 0x40: 0x00000000, 0x60: 0x00000010,
                     0x63: 0x30303030, 0x64: 0x30303030, 0x65: 0x30303030,
                     0x66: 0x30303030, 0x6D: 0x00000000, 0x6E: 0xFF000000,
                     0x6F: 0x000100FF, 0x70: 0x12030F00, 0x71: 0x0000E4E4}
        for slot in range(1024):
            self.chip[0x600 + 2 * slot], self.chip[0x601 + 2 * slot] = NOP
        for i in range(0, len(SBEINIT_DSP), 6):
            slot = int(SBEINIT_DSP[i])
            op, r, a, x, y = (int(v, 16) for v in SBEINIT_DSP[i + 1:i + 6])
            self.chip[0x600 + 2 * slot] = x << 12 | y
            self.chip[0x601 + 2 * slot] = op << 24 | r << 12 | a
        self.ac97 = {0x02: 0x8000, 0x0E: 0x8008, 0x10: 0x8808, 0x12: 0x8808,
                     0x18: 0x8808, 0x26: 0x000F}
        self.ac97_index = 0
        self.ac97_dead = False
        self.clock = 0          # counts 1/64 samples
        self.clock_step = 7     # 0: the clock stands still
        self.ac97_time = -1000  # clock at the last write to the codec
        self.writes = []    # every register write, in order
        self.started = []   # DSP contents at each start of the DSP
        self.stuck = {}     # registers that don't accept writes

    def read(self, offset, size):
        if offset == 0x04:
            return self.chip.get(self.ports[0x00] >> 16, 0)
        if offset == 0x24:
            return self.p16v.get(self.ports[0x20] >> 16, 0)
        if offset == 0x10:
            assert size == 4
            self.clock += self.clock_step
            return self.clock
        if offset == 0x1C:
            assert size == 2
            assert self.ac97_index in self.ac97, "read from unexpected codec register"
            return 0xFFFF if self.ac97_dead else self.ac97[self.ac97_index]
        assert offset in self.ports, f"read from unexpected port {offset:#x}"
        assert size == (2 if offset == 0x18 else 4)
        return self.ports[offset]

    def write(self, offset, size, value, interrupts_on):
        assert size == {0x18: 2, 0x1C: 2, 0x1E: 1}.get(offset, 4), "wrong port width"
        if offset in (0x00, 0x04, 0x20, 0x24, 0x1C, 0x1E):
            assert not interrupts_on, "index/data access can be interrupted"
        if offset in (0x00, 0x20):
            assert value & 0xFFFF == 0, "channel must be 0"
            self.ports[offset] = value
            return
        if offset == 0x1E:
            self.ac97_index = value
        elif offset == 0x1C:
            assert self.ac97_index in self.ac97, "write to unexpected codec register"
            # The codec gets one register per sample, faster writes are lost.
            if self.clock - self.ac97_time >= 2 * 64 or not self.clock_step:
                self.ac97[self.ac97_index] = value
            self.ac97_time = self.clock
            self.writes.append(("ac97", self.ac97_index, value))
        elif offset == 0x04:
            reg = self.ports[0x00] >> 16
            if reg >= 0x400:
                assert self.chip[0x53] == 0x20000, "DSP changed while it runs"
            if reg >= 0x600 and reg % 2:
                assert self.writes[-1][1] == reg - 1, "low register must come first"
            self.chip[reg] = self.stuck.get(reg, value)
            self.writes.append(("chip", reg, value))
            if reg == 0x53 and value == 0:
                self.started.append(dict(self.chip))
        elif offset == 0x24:
            reg = self.ports[0x20] >> 16
            self.p16v[reg] = value
            self.writes.append(("p16v", reg, value))
        else:
            assert offset in (0x14, 0x18, 0x34), f"write to unexpected port {offset:#x}"
            self.ports[offset] = value
            self.writes.append(("port", offset, value))


COPYRIGHT = "(c) 2026 Alexander Schmidt <alex-286@web.de>"


class Dos:
    """Just enough of a PC to run a small real mode EXE."""
    PSP, ENV = 0x1000, 0x0F00

    def __init__(self, path, arguments, cards, no_pci_bios_ah=None):
        self.no_pci_bios_ah = no_pci_bios_ah    # AH that a BIOS without PCI returns
        self.cards, self.output, self.code, self.ticks = cards, b"", None, 0
        self.error = None
        uc = self.uc = Uc(UC_ARCH_X86, UC_MODE_16)
        uc.mem_map(0, 0x110000)
        exe = open(path, "rb").read()
        h = struct.unpack("<2s13H", exe[:28])
        last, pages, relocs, header, ss, sp, ip, cs, table = (
            h[1], h[2], h[3], h[4], h[7], h[8], h[10], h[11], h[12])
        size = pages * 512 - (512 - last if last else 0)
        image = bytearray(exe[header * 16:size])
        base = self.PSP + 0x10
        for i in range(relocs):
            off, seg = struct.unpack_from("<2H", exe, table + 4 * i)
            at = seg * 16 + off
            struct.pack_into("<H", image, at,
                             (struct.unpack_from("<H", image, at)[0] + base) & 0xFFFF)
        uc.mem_write(base * 16, bytes(image))
        uc.mem_write(self.ENV * 16, b"PATH=C:\\\0\0\x01\0C:\\TEST.EXE\0")
        tail = (" " + arguments if arguments else "").encode()
        psp = bytearray(256)
        psp[0:2] = b"\xCD\x20"
        struct.pack_into("<H", psp, 2, 0x9FFF)
        struct.pack_into("<H", psp, 0x2C, self.ENV)
        psp[0x80:0x82 + len(tail)] = bytes([len(tail)]) + tail + b"\r"
        uc.mem_write(self.PSP * 16, bytes(psp))
        for reg, value in ((UC_X86_REG_CS, base + cs), (UC_X86_REG_SS, base + ss),
                           (UC_X86_REG_DS, self.PSP), (UC_X86_REG_ES, self.PSP),
                           (UC_X86_REG_SP, sp), (UC_X86_REG_AX, 0)):
            uc.reg_write(reg, value)
        uc.reg_write(UC_X86_REG_EFLAGS, 0x202)
        uc.hook_add(UC_HOOK_INTR, self.guard(self.interrupt))
        uc.hook_add(UC_HOOK_INSN, self.guard(self.port_in), None, 1, 0, UC_X86_INS_IN)
        uc.hook_add(UC_HOOK_INSN, self.guard(self.port_out), None, 1, 0, UC_X86_INS_OUT)
        uc.hook_add(UC_HOOK_MEM_READ, self.guard(self.tick), None, 0x46C, 0x46C)
        uc.emu_start((base + cs) * 16 + ip, 0xFFFFF, timeout=20_000_000)
        if self.error:
            raise self.error
        assert self.code is not None, "program didn't exit"
        self.text = self.output.decode("ascii")
        assert self.text.split("\r\n")[1] == COPYRIGHT, self.text      # below the title

    def guard(self, function):
        def call(uc, *args):
            try:
                return function(*args)
            except Exception as e:  # must not get lost inside the emulator
                self.error = self.error or e
                uc.emu_stop()
                return 0
        return call

    def reg(self, r):
        return self.uc.reg_read(r)

    def tick(self, *_):
        self.ticks += 1
        self.uc.mem_write(0x46C, struct.pack("<I", self.ticks))

    def find(self, port):
        for card in self.cards:
            if card.io <= port < card.io + 0x40:
                return card
        raise AssertionError(f"access to foreign port {port:#x}")

    def port_in(self, port, size, _):
        return self.find(port).read(port & 0x3F, size)

    def port_out(self, port, size, value, _):
        on = bool(self.reg(UC_X86_REG_EFLAGS) & 0x200)
        self.find(port).write(port & 0x3F, size, value & (1 << 8 * size) - 1, on)

    def interrupt(self, number, _):
        ax, bx, cx, dx = (self.reg(r) for r in (UC_X86_REG_AX, UC_X86_REG_BX,
                                                UC_X86_REG_CX, UC_X86_REG_DX))
        ah, w = ax >> 8, self.uc.reg_write
        if number == 0x1A and ah == 0xB1:
            self.pci(ax & 0xFF, bx, cx, dx)
        elif number != 0x21:
            raise AssertionError(f"unexpected INT {number:#x} AX={ax:#x}")
        elif ah == 0x4C:
            self.code = ax & 0xFF
            self.uc.emu_stop()
        elif ah == 0x40:
            data = self.uc.mem_read(self.reg(UC_X86_REG_DS) * 16 + dx, cx)
            self.output += bytes(data)
            self.carry(False)
            w(UC_X86_REG_AX, cx)
        elif ah == 0x44:  # every handle is the console
            self.carry(False)
            w(UC_X86_REG_DX, 0x80D3)
        elif ah == 0x30:
            w(UC_X86_REG_AX, 0x0006)
            w(UC_X86_REG_BX, 0)
        elif ah == 0x35:
            w(UC_X86_REG_ES, 0)
            w(UC_X86_REG_BX, 0)
        elif ah == 0x63:  # no double-byte characters
            self.carry(True)
            w(UC_X86_REG_AX, 0x63FF)
        elif ah in (0x25, 0x33, 0x4A, 0x3E):
            self.carry(False)
        else:
            raise AssertionError(f"unexpected INT 21h AX={ax:#x}")

    def pci(self, function, bx, cx, dx):
        w = self.uc.reg_write
        if self.no_pci_bios_ah is not None:
            w(UC_X86_REG_AX, self.no_pci_bios_ah << 8 | function)
            self.carry(True)
            return
        self.carry(False)
        w(UC_X86_REG_AX, function)  # AH = 0: success
        if function == 0x02:
            assert (cx, dx) == (0x0004, 0x1102)
            index = self.reg(UC_X86_REG_SI)
            if index < len(self.cards):
                w(UC_X86_REG_BX, 0x0050 + 8 * index)
                return
        elif function in (0x08, 0x09):
            config = self.cards[(bx - 0x50) // 8].config
            w(UC_X86_REG_CX, config[self.reg(UC_X86_REG_DI)])
            return
        w(UC_X86_REG_AX, 0x8600 | function)
        self.carry(True)

    def carry(self, on):
        flags = self.reg(UC_X86_REG_EFLAGS)
        self.uc.reg_write(UC_X86_REG_EFLAGS, flags | 1 if on else flags & ~1)


# --- DSP simulation --------------------------------------------------------

def signed(v):
    v &= 0xFFFFFFFF
    return v - (1 << 32) if v >> 31 else v


def saturate(v):
    return max(-1 << 31, min((1 << 31) - 1, v))


def play(chip, inputs, samples):
    """Runs the DSP program. Returns {output address: [samples]}."""
    program = []
    for slot in range(1024):
        lo, hi = chip[0x600 + 2 * slot], chip[0x601 + 2 * slot]
        if (lo, hi) != NOP:
            program.append((hi >> 24 & 15, hi >> 12 & 0x7FF, hi & 0x7FF,
                            lo >> 12 & 0x7FF, lo & 0x7FF))
    gpr = {r: signed(v) for r, v in chip.items() if 0x400 <= r < 0x600}
    out = {}
    for n in range(samples):
        def get(address):
            if address == 0x0C0:
                return 0
            if address < 0x60:
                return inputs.get(address, lambda n: 0)(n)
            return gpr[address]
        for op, r, a, x, y in program:
            if op == 6:
                value = get(a) + get(x) + get(y)
            else:
                assert op in (0, 1), f"opcode {op} isn't simulated"
                product = get(x) * get(y)
                value = get(a) + ((product if op == 0 else -product) >> 31)
            if 0x60 <= r < 0x80:
                out.setdefault(r, []).append(saturate(value))
            else:
                assert 0x400 <= r < 0x600
                gpr[r] = saturate(value)
    return out


# --- Tests -----------------------------------------------------------------

LEFT_OUTPUTS = (0x68, 0x6E, 0x64, 0x66, 0x60)
SETUP = {
    ("chip", 0x5E): 0x00000F00,
    ("chip", 0x54): 0x02109204,
    ("chip", 0x55): 0x02109204,
    ("chip", 0x56): 0x02109204,
    ("chip", 0x76): 0x00000400,
    ("p16v", 0x60): 0x00000014,
    ("p16v", 0x63): 0x30303030,
    ("p16v", 0x64): 0x30303030,
    ("p16v", 0x65): 0x30303030,
    ("p16v", 0x66): 0x30303030,
    ("p16v", 0x6E): 0xFF00FF00,
    ("p16v", 0x6F): 0x000100FF,
    ("port", 0x34): 0x00000001,
    ("port", 0x14): 0x00000271,
    ("port", 0x18): 0x4B40,
}


def run(arguments="", *cards, exe=None):
    cards = cards or (Card(),)
    dos = Dos(exe or sys.argv[1], arguments, cards)
    return dos, cards[-1]


def check_setup(card, gpio=0x4B40):
    expected = dict(SETUP)
    expected["port", 0x18] = gpio
    done = {(kind, reg): v for kind, reg, v in card.writes
            if not (kind == "ac97" or kind == "chip" and (reg >= 0x400 or reg == 0x53))}
    assert done == expected, done
    order = [(kind, reg) for kind, reg, _ in card.writes if (kind, reg) in expected]
    assert order[-3:] == [("port", 0x34), ("port", 0x14), ("port", 0x18)], order


def check_mix(card, boost=2, align=True, volume=100, cd=100, analog=False):
    pcm = [lambda n: 1000 * n, lambda n: -7000 * n]
    inputs = {bus: lambda n: 10 ** 6 for bus in range(0x60)}  # must not be heard
    inputs.update({0x00: pcm[0], 0x01: pcm[1], 0x04: lambda n: 3, 0x05: lambda n: 5,
                   0x42: lambda n: 70, 0x43: lambda n: 90,
                   0x4A: lambda n: 2000 * n, 0x4B: lambda n: 300 * n})
    out = play(card.chip, inputs, 8)

    def mix(n, side):
        other = (3, 5)[side] + (analog and (2000, 300)[side] * n)
        return (boost * pcm[side](n) + other + (70, 90)[side] * cd / 100) * volume / 100

    left, right = ([mix(n, side) for n in range(8)] for side in (0, 1))
    if volume < 100 or cd < 100:    # each input may be rounded down
        for o in LEFT_OUTPUTS:
            out[o] = [e if e - 6 < v <= e else v for v, e in zip(out[o], left)]
            shift = [0] + right[:-1] if o == 0x60 and align else right
            out[o + 1] = [e if e - 6 < v <= e else v for v, e in zip(out[o + 1], shift)]
    assert set(out) == {o + s for o in LEFT_OUTPUTS for s in (0, 1)}
    for o in LEFT_OUTPUTS:
        assert out[o] == left, hex(o)
        late = o == 0x60 and align
        assert out[o + 1] == ([0] + right[:-1] if late else right), hex(o + 1)


def test_default():
    dos, card = run()
    assert dos.code == 0 and "analog on, game sound +6 dB" in dos.text, dos.text
    assert "Volume 100%, digital CD 100%, analog CD 0%, Line In 0%" in dos.text
    check_setup(card)
    check_mix(card)
    assert not [w for w in card.writes if w[0] == "ac97"]


def test_saturation():
    loud = {0x00: lambda n: 0x7FFFFFFF, 0x01: lambda n: -0x80000000}
    _, card = run()
    out = play(card.chip, loud, 3)
    assert out[0x68] == [0x7FFFFFFF] * 3 and out[0x69] == [-0x80000000] * 3
    _, card = run("/V:25")  # twice the sound at 25% is half of full scale
    out = play(card.chip, loud, 3)
    assert abs(out[0x68][2] - 0x40000000) < 2000 and abs(out[0x69][2] + 0x40000000) < 2000


def test_volumes():
    for arguments, volume, cd, analog, line_reg, cd_reg in (
            ("/VOLUME:50", 50, 100, False, 0x8808, 0x8808),
            ("/v:0", 0, 100, False, 0x8808, 0x8808),
            ("/V:100 /C:0 /L:0", 100, 0, False, 0x8808, 0x8808),
            ("/CD:100", 100, 100, True, 0x9F1F, 0x0808),
            ("/cd:50", 100, 50, True, 0x9F1F, 0x0C0C),
            ("/LINE:100", 100, 100, True, 0x0808, 0x9F1F),
            ("-l:75 -c:25 -v:10", 10, 25, True, 0x0A0A, 0x1010),
            ("/LINE:1 /CD:2 /V:99", 99, 2, True, 0x1F1F, 0x1F1F),
            ("/L:9 /L:71", 100, 100, True, 0x0A0A, 0x9F1F)):    # the last one counts
        dos, card = run(arguments)
        assert dos.code == 0, (arguments, dos.text)
        check_setup(card)
        check_mix(card, volume=volume, cd=cd, analog=analog)
        assert (card.ac97[0x10], card.ac97[0x12]) == (line_reg, cd_reg), arguments
        if analog:
            assert (card.ac97[0x02], card.ac97[0x18], card.ac97[0x26]) == (0, 0x8808, 0)
            assert card.ac97[0x0E] == 0x8008
        else:
            assert not [w for w in card.writes if w[0] == "ac97"], arguments
    dos, card = run("/L:80 /NOB /NOA /D")
    check_setup(card, gpio=0x4B00)
    check_mix(card, boost=1, align=False, analog=True)


def test_inputs_off_again():
    card = Card()
    run("/L:80 /C:30 /V:20", card)
    card.writes.clear()
    run("", card)
    check_setup(card)
    check_mix(card)


def test_bad_codec():
    card = Card()
    card.ac97_dead = True
    dos, _ = run("/LINE:50", card)
    assert dos.code == 1 and "AC97 codec" in dos.text
    check_mix(card, analog=True)    # the rest works anyway
    card = Card()
    card.clock_step = 0     # must not hang
    dos, _ = run("/LINE:50", card)
    assert dos.code == 0


def test_no_leftovers():
    card = Card()
    for reg in range(0x600, 0xE00):
        card.chip[reg] = 0x06061504
    run("", card)
    check_mix(card)


def test_switches():
    dos, card = run("/DIGITAL -nob /noalign")
    assert dos.code == 0 and "analog muted, game sound unchanged" in dos.text
    check_setup(card, gpio=0x4B00)
    check_mix(card, boost=1, align=False)


def test_other_bits_stay():
    card = Card()
    card.chip[0x76], card.ports[0x14], card.ports[0x34] = 0x80012EE1, 0x40001, 0x4200
    card.ports[0x18] = 0x4B25
    run("", card)
    assert card.chip[0x76] == 0x80012401 and card.ports[0x14] == 0x40271
    assert card.ports[0x34] == 0x4201 and card.ports[0x18] == 0x4B61


def test_status_changes_nothing():
    dos, card = run("/s")
    assert dos.code == 0 and not card.writes
    assert "Nothing was changed" in dos.text and "18 instructions in use" in dos.text
    assert " 261: 6 061 504 505 0C0" in dos.text and "P16V 6E  FF000000" in dos.text
    assert "GPIO     00004B00" in dos.text and "AC97 10  00008808" in dos.text
    lines = dos.text.replace("\r", "").split("\n")
    assert len(lines) <= 25 and max(map(len, lines)) < 80, dos.text


def test_status_after_setup():
    dos, card = run("/STATUS /D")
    check_setup(card, gpio=0x4B00)
    assert "Nothing was changed" not in dos.text and "HCFG2    00000001" in dos.text


def test_tones():
    dos, card = run("/TEST")
    assert dos.code == 0 and len(card.started) == 5 and dos.ticks >= 165
    check_setup(card)
    check_mix(card)  # the game sound must be back
    for program, on in zip(card.started[1:4], ((1, 0), (0, 1), (1, 1))):
        out = play(program, {0x00: lambda n: 12345, 0x01: lambda n: 12345}, 4800)
        for o in LEFT_OUTPUTS:
            for side in (0, 1):
                wave = out[o + side]
                if not on[side]:
                    assert not any(wave)
                    continue
                crossings = sum((a < 0) != (b < 0) for a, b in zip(wave, wave[1:]))
                assert crossings in (87, 88, 89), crossings  # 440 Hz, 0.1 s
                assert 0x0FF00000 < max(wave) < 0x10100000


def test_tone_volume():
    _, card = run("/TEST /V:50 /L:50")
    out = play(card.started[1], {0x4A: lambda n: 12345}, 4800)
    assert 0x07F00000 < max(out[0x68]) < 0x08100000 and not any(out[0x69])
    check_mix(card, volume=50, analog=True)


def test_command_line_errors():
    for arguments in ("/X", "/NO", "/", "D", "/STATUSX", "/V", "/V:", "/V:101", "/V:-1",
                      "/V:5x", "/V50", "/V:99999999", "/LINE", "/CD:", "/S:5", "/S:", "/:5",
                      "/VOLUMEX:5", "/V:5:5"):
        dos, card = run(arguments)
        assert dos.code == 2 and not card.writes, arguments
    for arguments in ("/?", "/h", "/HELP /S"):
        dos, card = run(arguments)
        assert dos.code == 0 and not card.writes and "Usage" in dos.text
    for arguments in ("/?", "/X"):
        lines = run(arguments)[0].text.replace("\r", "").split("\n")
        assert len(lines) <= 25 and max(map(len, lines)) < 80, lines


def test_card_detection():
    dos = Dos(sys.argv[1], "", [])
    assert dos.code == 1 and "no Audigy 2 found" in dos.text
    for other in (Card(revision=3, subsystem=0x0051), Card(subsystem=0x4001),
                  Card(subsystem=0x4002)):
        dos, card = run("", other)
        assert dos.code == 1 and "isn't an Audigy 2" in dos.text and not card.writes
    dos, card = run("", Card(command=4))
    assert dos.code == 1 and "I/O ports" in dos.text and not card.writes
    other = Card(subsystem=0x4001, io=0xC000)
    dos, card = run("", other, Card())  # the second card is the right one
    assert dos.code == 0 and not other.writes
    check_setup(card)


def test_no_pci_bios():
    for ah in (0xB1, 0x86, 0x00):
        dos = Dos(sys.argv[1], "", [], no_pci_bios_ah=ah)
        assert dos.code == 1 and "no Audigy 2 found" in dos.text


def test_bad_dsp_memory():
    card = Card()
    card.stuck[0x600 + 2 * 700] = 0
    dos, card = run("", card)
    assert dos.code == 1 and "read back" in dos.text


def test_warning_without_sbeinit():
    card = Card()
    card.ports[0x14] = 0
    dos, _ = run("", card)
    assert dos.code == 0 and "Run SBEINIT first" in dos.text


if __name__ == "__main__":
    failed = 0
    for name, test in list(globals().items()):
        if name.startswith("test_"):
            try:
                test()
                print("ok    ", name)
            except Exception as e:
                failed += 1
                print("FAILED", name, type(e).__name__, str(e)[:1500])
    sys.exit(1 if failed else 0)
