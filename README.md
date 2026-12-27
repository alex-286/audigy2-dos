# Audigy 2 tools for DOS

There is no official DOS driver for the Sound Blaster Audigy 2. Creative's driver for the Audigy 1
provides the Sound Blaster emulation on these cards, but it doesn't set up their outputs. These two
add-ons make it work:

**A2CONF** switches on the outputs:

- analog and S/PDIF (TOSLINK, coaxial) at the same time
- corrects the one-sample shift between the left and right S/PDIF channels
- uses no memory after it has finished

**A2MIDI** plays the General MIDI music of games with your own SF2 soundfont:

- up to 46 voices at once, played by the sound chip and not by the CPU
- for real-mode and protected-mode games, together with the sound effects
- needs only 8 KB of conventional memory, the soundfont is in extended memory
- works with Microsoft's EMM386

See [Installation](#installation) for all the steps.

This project isn't connected with Creative. Sound Blaster and Audigy are brands of Creative.

## Installation

A2CONF, A2MIDI and `SBEINIT` run in pure DOS, Windows doesn't have to be started. Only the setup
program of Creative's driver in step 1 is made for Windows.

You need Creative's DOS driver for the Audigy 1. It isn't part of this project. If you don't have
the installation CD of the Audigy 1, you can find the driver here:

- [audigy2-dospack.rar](https://www.vogonsdrivers.com/getfile.php?fileid=1383) (1 MB) in the VOGONS
  driver library. You only need the folder `AUDIGY DOS DRIVER`. Ignore the folder `AUDIGY12 PATCH`,
  A2CONF replaces it.
- [CD of the Audigy Platinum from 2001](https://archive.org/details/CL_SoundBlaster-Audigy) (657 MB)
  in the Internet Archive. The driver is in the folder `DosDrv\English`.

Both contain the same version, 1.10.03. These downloads aren't offered by Creative. Steps 1 to 3
follow [Creative's manual](https://docs.rs-online.com/513e/0900766b800c836f.pdf), appendix B.

1. **Install Creative's DOS driver**, if you don't have it yet. Run its `SETUP.EXE` in Windows 98.
   Creative's VxD driver for the card must already be installed there.

2. **Check `CONFIG.SYS`.** `SBEINIT` and A2MIDI need both of these lines. Creative's setup adds
   them if they are missing. The folder can be a different one on your PC:

       DEVICE=C:\WINDOWS\HIMEM.SYS
       DEVICE=C:\WINDOWS\EMM386.EXE

3. **Check `AUTOEXEC.BAT`.** Creative's setup adds these lines. If `T6` is missing, add it:

       SET CTSYN=C:\WINDOWS
       SET BLASTER=A220 I5 D1 H5 P330 T6
       C:\PROGRA~1\CREATIVE\DOSDRV\SBEINIT.COM

   `CTSYN` is the folder with the file `CTSYN.INI`, usually the Windows folder. The DOS driver
   package doesn't contain this file.

   If you start DOS from a boot menu in `CONFIG.SYS`, the lines of steps 2 to 4 must be in the parts
   for your DOS entry.

4. **Add A2CONF and A2MIDI.** Copy `A2CONF.EXE`, `A2MIDI.EXE` (from the release ZIP, or see
   [Build](#build)) and your soundfont to a folder, for example `C:\A2`. Then add these lines to
   `AUTOEXEC.BAT`, below `SBEINIT.COM`:

       C:\A2\A2CONF
       C:\A2\A2MIDI C:\A2\YOURFONT.SF2

   Replace `YOURFONT.SF2` with the name of your soundfont, e.g. `CT8MGM.SF2`. Leave out the second
   line if you don't want to use one.

5. **Restart the PC in DOS**, for example with your boot menu. Without one, press F8 while
   Windows 98 is starting, and choose "Command prompt only". The programs haven't been tested in a
   DOS window of Windows.

6. **Test the sound.** The first command plays a test tone, the second one some notes:

       C:\A2\A2CONF /TEST
       C:\A2\A2MIDI /TEST

7. **Set up your games** with the values from the `BLASTER` line:

   | Setting | Choose |
   |---|---|
   | Sound effects | Sound Blaster 16, port 220, IRQ 5, DMA 1, 16-bit DMA 5 |
   | Music | General MIDI, port 330 |

If something doesn't work:

| Problem | Solution |
|---|---|
| `SBEINIT` doesn't start | Check that `HIMEM.SYS` and `EMM386.EXE` are loaded, and that `CTSYN.INI` is in the folder that `CTSYN` names |
| The test tone plays, but games are silent | Run `SBECFG` in the folder of Creative's driver. It shows the port, IRQ and DMA that the games need. If it shows no Sound Blaster emulation, that is switched off. In DOS it follows the setting in Windows |
| A2CONF finds no usable card | See [Supported cards](#supported-cards) |
| A2MIDI reports that EMM386 doesn't pass on the MIDI port | Load `EMM386.EXE` in `CONFIG.SYS` |

## A2CONF

Add A2CONF to `AUTOEXEC.BAT` in a line after `SBEINIT`, without options:

    A2CONF

A2CONF isn't resident, so it uses no memory after it has finished.

| Option | Effect |
|---|---|
| `/VOLUME:n` | Volume of everything from 0 to 100, normally 100. Also applies to the test tone |
| `/CD:n` | Volume of CD audio from 0 to 100, for the digital and the analog CD input. Without this option, digital CD audio is at 100 and the analog input is off |
| `/LINE:n` | Volume of Line In from 0 to 100. Without this option, Line In is off |
| `/STATUS` | Shows the card's registers and DSP program. On its own, it changes nothing on the card |
| `/TEST` | Plays a test tone: left, right, both |
| `/DIGITAL` | Switches the card's shared jack to digital and mutes the analog outputs. Not needed for the internal SPDIF_IO header |
| `/NOBOOST` | Leaves out the +6 dB for the game sound. `SBEINIT` itself uses the same +6 dB |
| `/NOALIGN` | Doesn't delay the right S/PDIF channel by one sample. The delay corrects a fault of the chip |
| `/HELP` | Shows the options |

Options can be shortened as long as they stay unique, such as `/V:70` or `/NOB`.

Each run sets everything again, so always give all the options you want. This example
plays CD audio at half volume and Line In at full volume:

    A2CONF /CD:50 /LINE:100

If your CD drive is connected with both the analog and the digital cable, `/CD` plays
it twice. Unplug one of the cables in that case.

Exit codes for batch files: 0 = ok, 1 = no usable card or the setup failed, 2 = wrong option.

## A2MIDI

`SBEINIT` can play MIDI music, too, but not with soundfonts of your choice. A2MIDI takes over
the music, and `SBEINIT` goes on playing the sound effects.

You need:

- `HIMEM.SYS` and `EMM386.EXE`, for example in `CONFIG.SYS`
- `SBEINIT` and A2CONF. A2CONF brings the music to the outputs
- an SF2 soundfont with General MIDI sounds, with up to 16 MB of samples
- as much free extended memory as the soundfont is large, and a little more

Add A2MIDI to `AUTOEXEC.BAT` in a line after A2CONF, with the path of your soundfont:

    A2CONF
    A2MIDI C:\A2\YOURFONT.SF2

Then choose General MIDI on the MIDI port of the card (usually 330) in the setup of your games.

A2MIDI stays resident and uses 8 KB of conventional memory. Don't load it with `LH`, it doesn't
work in upper memory. To remove it, restart the PC.

You can change the soundfont at any time, without a restart:

    A2MIDI C:\A2\OTHER.SF2

The new soundfont replaces the old one in extended memory. If its file is missing or damaged, the
old one stays. If something goes wrong later, for example because there isn't enough memory,
`SBEINIT` plays the music until you load a soundfont again. So far, changing the soundfont has only
been tested against a simulated card.

| Option | Effect |
|---|---|
| `/TEST` | Plays some notes |
| `/STATUS` | Shows everything that the driver has counted, to find errors |
| `/BOTH` | Lets `SBEINIT` play the music of protected-mode games, too. Only for comparison |
| `/HELP` | Shows the options |

Once it is loaded, `A2MIDI` without a soundfont shows whether the driver works. The exit codes are
the same as for A2CONF.

A2MIDI was tested with real-mode and protected-mode games on an Audigy 2 ZS (SB0350), with
EMM386 4.95 and CT8MGM.SF2.

These don't work:

- games that need the intelligent mode of the MPU-401, mostly older ones for the Roland MT-32
- compressed soundfonts (SF3)

Games for the MT-32 play the wrong instruments, because it isn't a General MIDI device.

## Supported cards

Audigy 2 cards with PCI ID 1102:0004, revision 4: Audigy 2, Audigy 2 ZS and Audigy 4 Pro.
So far, the settings have only been tested on an Audigy 2 ZS (SB0350). The options
`/VOLUME`, `/CD` and `/LINE` have only been tested against a simulated card.

Both programs leave all other cards alone. That includes the Audigy 1, the Audigy 2 Value and
E-MU cards.

## Build

You need [Open Watcom 2](https://github.com/open-watcom/open-watcom-v2). On Windows:

    C:\WATCOM\owsetenv.bat
    wmake

    cd midi
    wmake

The finished programs are `build/a2conf.exe` and `build/midi/a2midi.exe`, all other built files
are in `build` too.

`wmake test` in the same folders runs them in a CPU emulator against a simulated card.
It needs Python 3 and `pip install unicorn`.

In the main folder, `wmake release` packs both programs and
[a2readme.txt](release/a2readme.txt) into `build/a2dos11.zip`, and `wmake clean` deletes the
`build` folder.

## How it works

Registers and sources: [A2CONF](FACTS.md), [A2MIDI voices](midi/VOICES.md),
[MIDI capture](midi/CAPTURE.md). The idea for A2CONF comes from AUDIGY12 by PDSoft (Attila Padar,
2003), but it contains none of its code.

## License

MIT, see [LICENSE](LICENSE).
