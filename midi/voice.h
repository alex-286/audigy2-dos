/**
 * The 64 hardware voices of the card.
 *
 * Each voice plays a 16 bit sample from the memory of the PC, with its own pitch,
 * filter, two envelopes and two oscillators (LFO). The addresses are in samples. The
 * card translates them with a page table, see pages.h.
 *
 * Section numbers in comments refer to VOICES.md.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      voice.h
 */

#ifndef VOICE_H
#define VOICE_H

#include "../src/card.h"
#include "../src/common.h"

#define VOICES          64
#define FIRST_VOICE     16      /* for us: SBEINIT uses lower ones, */
#define END_VOICE       62      /* and 62 and 63 for the sound effects of games */
#define PAGES           8192    /* of the sample memory */
#define PAGE_SAMPLES    2048    /* 4 KB */

/** Everything that a voice needs to play a sample, in the units of the card (section 3). */
struct voice_setup
{
    u32 start;              /* address of the first sample */
    u32 loop_start;
    u32 loop_end;           /* address after the last sample of the loop */
    u16 pitch;              /* 0xE000 is the original one, 0x1000 is an octave */
    u8  attenuation;        /* in steps of 0.375 dB */
    u8  cutoff;             /* of the filter, 0xFF is open */
    u8  resonance;          /* of the filter, 0 to 15 */
    u8  left;               /* levels of both sides */
    u8  right;
    u16 volume_delay;       /* volume envelope */
    u16 volume_attack;      /* hold time in the upper byte */
    u16 volume_decay;       /* sustain level in the upper byte */
    u8  volume_release;
    u16 mod_delay;          /* envelope for pitch and filter */
    u16 mod_attack;
    u16 mod_decay;
    u8  mod_release;
    u16 mod_depth;          /* its effect on the pitch (upper byte) and the filter */
    u16 lfo1_delay;
    u16 lfo1_depth;         /* its effect on the pitch (upper byte) and the filter */
    u16 lfo1_volume;        /* its effect on the volume (upper byte), and its frequency */
    u16 lfo2_delay;
    u16 lfo2_depth;         /* its effect on the pitch (upper byte), and its frequency */
};

/**
 * Prepares the access to the voices. Doesn't change anything on the card.
 *
 * @param [in] io           the I/O base address of the card
 * @param [in] unused_page  the entry of the page table for unused pages, with page number 0
 */
void voice_open(u16 io, u32 unused_page);

/**
 * Returns the address of the page table. voice_open() must have been called before.
 *
 * @return the physical address, 0 if there is no table
 */
u32 voice_page_table(void);

/**
 * Checks whether a voice is in use and plays samples from a part of the memory.
 *
 * @param [in] voice  the voice number
 * @param [in] start  the address of the first sample
 * @param [in] end    the address after the last sample
 * @return 1 if it does, otherwise 0
 */
int voice_reads(u16 voice, u32 start, u32 end);

/**
 * Checks whether nobody uses a voice.
 *
 * @param [in] voice  the voice number, 0 to 63
 * @return 1 if it is free, otherwise 0
 */
int voice_is_free(u16 voice);

/**
 * Starts a sample.
 *
 * @param [in] voice  the voice number
 * @param [in] setup  what to play
 */
void voice_start(u16 voice, const struct voice_setup *setup);

/**
 * Lets a voice fade out, like releasing a key.
 *
 * @param [in] voice  the voice number
 * @param [in] setup  what it plays
 */
void voice_release(u16 voice, const struct voice_setup *setup);

/**
 * Stops a voice at once.
 *
 * @param [in] voice  the voice number
 */
void voice_stop(u16 voice);

/**
 * Returns the volume that the voice has now.
 *
 * @param [in] voice  the voice number
 * @return the volume, linear, 0xFFFF is the maximum
 */
u16 voice_volume(u16 voice);

/**
 * Returns the address that the voice reads now.
 *
 * @param [in] voice  the voice number
 * @return the address in samples
 */
u32 voice_address(u16 voice);

#ifdef __386__

/* These functions are only for the engine of the driver. */

/**
 * Must be called before all others when the engine starts to work. The engine can
 * interrupt a program between its accesses to the index port and the data port.
 *
 * @return the register that the other program has selected
 */
u32 voice_begin(void);

/**
 * Must be called when the engine has finished.
 *
 * @param [in] index  the result of voice_begin()
 */
void voice_end(u32 index);

/**
 * Returns the time of the card.
 *
 * @return the time in samples, starts again at 0x100000
 */
u32 voice_clock(void);

/**
 * Returns the address where a voice plays or has played, also for 8 bit samples of others.
 *
 * @param [in] voice  the voice number
 * @return the address in samples
 */
u32 voice_position(u16 voice);

/**
 * Returns which voices cause interrupts. SBEINIT needs that for sound effects.
 *
 * @param [in] half  0 for interrupts at the end of the loop, 1 for those in the middle
 * @param [in] high  0 for voices 0 to 31, 1 for the others
 * @return one bit for each voice
 */
u32 voice_interrupts(int half, int high);

/**
 * Changes the pitch while a voice plays.
 *
 * @param [in] voice  the voice number
 * @param [in] pitch  the new value, as in #voice_setup
 */
void voice_set_pitch(u16 voice, u16 pitch);

/**
 * Changes the volume while a voice plays.
 *
 * @param [in] voice        the voice number
 * @param [in] cutoff       the value of the filter, as before
 * @param [in] attenuation  the new value, as in #voice_setup
 */
void voice_set_attenuation(u16 voice, u8 cutoff, u8 attenuation);

/**
 * Changes the levels of both sides while a voice plays.
 *
 * @param [in] voice  the voice number
 * @param [in] left   the new level, as in #voice_setup
 * @param [in] right  the same for the right side
 */
void voice_set_levels(u16 voice, u8 left, u8 right);

/**
 * Changes the vibrato while a voice plays.
 *
 * @param [in] voice       the voice number
 * @param [in] lfo2_depth  the new value, as in #voice_setup
 */
void voice_set_vibrato(u16 voice, u16 lfo2_depth);

#endif

#endif
