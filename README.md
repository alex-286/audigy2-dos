# A2CONF

A2CONF switches on the analog and S/PDIF (TOSLINK, coaxial) outputs of Sound Blaster
Audigy 2 cards under DOS.

Creative's DOS driver `SBEINIT` was made for the Audigy 1. On an Audigy 2 it provides
the Sound Blaster emulation, but it doesn't set up the outputs. Run A2CONF after it.
You need your own copy of Creative's driver. It isn't part of this project.

## Use

Add A2CONF to `AUTOEXEC.BAT` in a line after `SBEINIT`, without options:

    A2CONF

A2CONF isn't resident, so it uses no memory after it has finished.

| Option | Effect |
|---|---|
| `/STATUS` | Shows the card's registers and DSP program. On its own, it changes nothing on the card |
| `/TEST` | Plays a test tone: left, right, both |
| `/DIGITAL` | Switches the card's shared jack to digital and mutes the analog outputs. Not needed for the internal SPDIF_IO header |
| `/NOBOOST` | Leaves out the +6 dB for the game sound. `SBEINIT` itself uses the same +6 dB |
| `/NOALIGN` | Doesn't delay the right S/PDIF channel by one sample. The delay corrects a fault of the chip |
| `/HELP` | Shows the options |

Options can be shortened as long as they stay unique, such as `/S` or `/NOB`.

Exit codes for batch files: 0 = ok, 1 = no usable card or the setup failed, 2 = wrong option.

## Supported cards

Audigy 2 cards with PCI ID 1102:0004, revision 4: Audigy 2, Audigy 2 ZS and Audigy 4 Pro.
So far, the settings have only been tested on an Audigy 2 ZS (SB0350).

A2CONF leaves all other cards alone. That includes the Audigy 1, the Audigy 2 Value and
E-MU cards.

## Build

You need [Open Watcom 2](https://github.com/open-watcom/open-watcom-v2). On Windows:

    C:\WATCOM\owsetenv.bat
    wmake

The finished program is `build/a2conf.exe`, all other built files are in `build` too.

`wmake test` runs it in a CPU emulator against a simulated card.
It needs Python 3 and `pip install unicorn`. `wmake clean` deletes the `build` folder.

## How it works

[FACTS.md](FACTS.md) lists every register, value and step, each with its source.

| File | Content |
|---|---|
| `src/main.c` | options, output setup, status, test tone |
| `src/dsp.c` | DSP program that mixes the sound and feeds the outputs |
| `src/card.c` | finds the card, reads and writes its registers |
| `src/common.h` | types and macros that all files use |
| `test/test_a2conf.py` | simulated card and tests |

The idea of a setup program that runs after `SBEINIT` comes from AUDIGY12 by PDSoft
(Attila Padar, 2003). A2CONF is a new program and contains none of its code.

## License

MIT, see [LICENSE](LICENSE).
