Audigy 2 tools for DOS
======================

A2CONF 1.1 and A2MIDI 1.1
Copyright (c) 2026 Alexander Schmidt, alex-286@web.de

There is no official DOS driver for the Sound Blaster Audigy 2. Creative's
driver for the Audigy 1 provides the Sound Blaster emulation on these
cards, but it doesn't set up their outputs. These two add-ons make it work:

  A2CONF  switches on the analog and S/PDIF (TOSLINK, coaxial) outputs
  A2MIDI  plays the General MIDI music of games with your own SF2
          soundfont, on the hardware voices of the card

Files in this package:

  A2CONF.EXE    setup of the outputs
  A2MIDI.EXE    MIDI driver
  A2README.TXT  this text
  LICENSE.TXT   MIT license


WHAT YOU NEED
-------------

- An Audigy 2, Audigy 2 ZS or Audigy 4 Pro (PCI ID 1102:0004, revision 4).
  So far, only the Audigy 2 ZS (SB0350) has been tested. Both programs
  leave all other cards alone.
- Creative's DOS driver for the Audigy 1 (SBEINIT). It isn't part of this
  package. If you don't have the CD of the Audigy 1, you can find it here:

    https://www.vogonsdrivers.com/getfile.php?fileid=1383
      Use the folder AUDIGY DOS DRIVER. Ignore the folder AUDIGY12 PATCH,
      A2CONF replaces it.

    https://archive.org/details/CL_SoundBlaster-Audigy
      Use the folder DosDrv\English on the CD.

  These downloads aren't offered by Creative.
- For A2MIDI: an SF2 soundfont with General MIDI sounds and up to 16 MB of
  samples, and a little more free extended memory than its size.


INSTALLATION
------------

All programs run in pure DOS. Only the setup program in step 1 needs
Windows.

1. Install Creative's DOS driver, if you don't have it yet. Run its
   SETUP.EXE in Windows 98. Creative's VxD driver for the card must already
   be installed there.

2. Check CONFIG.SYS. It must load both of these files. The folder can be a
   different one on your PC:

     DEVICE=C:\WINDOWS\HIMEM.SYS
     DEVICE=C:\WINDOWS\EMM386.EXE

3. Check AUTOEXEC.BAT. Creative's setup adds these lines. If T6 is missing,
   add it:

     SET CTSYN=C:\WINDOWS
     SET BLASTER=A220 I5 D1 H5 P330 T6
     C:\PROGRA~1\CREATIVE\DOSDRV\SBEINIT.COM

   CTSYN is the folder with the file CTSYN.INI, usually the Windows folder.
   The DOS driver package doesn't contain this file.

   If you start DOS from a boot menu in CONFIG.SYS, the lines of steps 2 to
   4 must be in the parts for your DOS entry.

4. Copy A2CONF.EXE, A2MIDI.EXE and your soundfont to a folder, for example
   C:\A2. Add these lines to AUTOEXEC.BAT, below SBEINIT.COM:

     C:\A2\A2CONF
     C:\A2\A2MIDI C:\A2\YOURFONT.SF2

   Replace YOURFONT.SF2 with the name of your soundfont, e.g. CT8MGM.SF2.
   Leave out the second line if you don't want to use one.
   Don't load A2MIDI with LH, it doesn't work in upper memory.

5. Restart the PC in DOS, for example with your boot menu. Without one,
   press F8 while Windows 98 is starting, and choose "Command prompt only".
   The programs haven't been tested in a DOS window of Windows.

6. Test the sound. The first command plays a test tone, the second one some
   notes:

     C:\A2\A2CONF /TEST
     C:\A2\A2MIDI /TEST

7. Set up your games with the values from the BLASTER line:

     Sound effects:  Sound Blaster 16, port 220, IRQ 5, DMA 1, 16-bit DMA 5
     Music:          General MIDI, port 330


OPTIONS OF A2CONF
-----------------

  /VOLUME:n  volume of everything, 0 to 100, normally 100
  /CD:n      volume of CD audio, 0 to 100. Without this option, digital CD
             audio is at 100 and the analog CD input is off
  /LINE:n    volume of Line In, 0 to 100. Without this option, it is off
  /STATUS    show the registers of the card
  /TEST      play a test tone: left, right, both
  /DIGITAL   switch the shared jack of the card to digital and mute the
             analog outputs. Not needed for the internal SPDIF_IO header
  /NOBOOST   leave out the +6 dB for the game sound
  /NOALIGN   don't delay the right S/PDIF channel by one sample. The delay
             corrects a fault of the chip
  /HELP      show the options

Each run sets everything again, so always give all the options you want:

  A2CONF /CD:50 /LINE:100

/VOLUME, /CD and /LINE have only been tested against a simulated card.


OPTIONS OF A2MIDI
-----------------

  /TEST      play some notes
  /STATUS    show everything that the driver has counted, to find errors
  /BOTH      let SBEINIT play the music of protected-mode games, too. Only
             for comparison
  /HELP      show the options

A2MIDI stays resident and uses 8 KB of conventional memory. Once it is
loaded, A2MIDI without a soundfont shows whether it works. To remove it,
restart the PC.

You can change the soundfont at any time, without a restart:

  C:\A2\A2MIDI C:\A2\OTHER.SF2

If the new file is missing or damaged, the old soundfont stays. If there
isn't enough memory for the new one, SBEINIT plays the music until you load
a soundfont again. Changing the soundfont has only been tested against a
simulated card.

These don't work: compressed soundfonts (SF3), and games that need the
intelligent mode of the MPU-401, mostly older ones for the Roland MT-32.


IF SOMETHING DOESN'T WORK
-------------------------

SBEINIT doesn't start:
  Check that HIMEM.SYS and EMM386.EXE are loaded, and that CTSYN.INI is in
  the folder that CTSYN names.

The test tone plays, but games are silent:
  Run SBECFG in the folder of Creative's driver. It shows the port, IRQ and
  DMA that the games need. If it shows no Sound Blaster emulation, that is
  switched off. In DOS it follows the setting in Windows.

A2MIDI reports that EMM386 doesn't pass on the MIDI port:
  Load EMM386.EXE in CONFIG.SYS.


LICENSE
-------

MIT, see LICENSE.TXT. The programs come without any warranty.

This project isn't connected with Creative. Sound Blaster and Audigy are
brands of Creative.
