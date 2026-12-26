/**
 * Reads SF2 soundfonts.
 *
 * A soundfont has presets (the MIDI programs), which consist of instruments, which consist
 * of samples. Both levels have zones: ranges of keys and velocities with their own
 * settings. The names of the settings are from the SoundFont 2.04 specification.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      sf2.h
 */

#ifndef SF2_H
#define SF2_H

#include "../src/common.h"
#include <stdio.h>

/** Signed integers with a fixed size, for the settings. */
typedef signed char  s8;
typedef signed short s16;

/** Numbers of the settings ("generators"), given by the specification. */
enum sf2_setting
{
    SF2_START_OFFSET        = 0,
    SF2_END_OFFSET          = 1,
    SF2_LOOP_START_OFFSET   = 2,
    SF2_LOOP_END_OFFSET     = 3,
    SF2_START_COARSE        = 4,    /* in steps of 32768 samples, like the other three */
    SF2_LFO1_TO_PITCH       = 5,
    SF2_LFO2_TO_PITCH       = 6,
    SF2_MOD_TO_PITCH        = 7,
    SF2_CUTOFF              = 8,
    SF2_RESONANCE           = 9,
    SF2_LFO1_TO_FILTER      = 10,
    SF2_MOD_TO_FILTER       = 11,
    SF2_END_COARSE          = 12,
    SF2_LFO1_TO_VOLUME      = 13,
    SF2_PAN                 = 17,
    SF2_LFO1_DELAY          = 21,
    SF2_LFO1_FREQUENCY      = 22,
    SF2_LFO2_DELAY          = 23,
    SF2_LFO2_FREQUENCY      = 24,
    SF2_MOD_DELAY           = 25,
    SF2_MOD_ATTACK          = 26,
    SF2_MOD_HOLD            = 27,
    SF2_MOD_DECAY           = 28,
    SF2_MOD_SUSTAIN         = 29,
    SF2_MOD_RELEASE         = 30,
    SF2_MOD_HOLD_KEY        = 31,
    SF2_MOD_DECAY_KEY       = 32,
    SF2_VOLUME_DELAY        = 33,
    SF2_VOLUME_ATTACK       = 34,
    SF2_VOLUME_HOLD         = 35,
    SF2_VOLUME_DECAY        = 36,
    SF2_VOLUME_SUSTAIN      = 37,
    SF2_VOLUME_RELEASE      = 38,
    SF2_VOLUME_HOLD_KEY     = 39,
    SF2_VOLUME_DECAY_KEY    = 40,
    SF2_INSTRUMENT          = 41,
    SF2_KEY_RANGE           = 43,
    SF2_VELOCITY_RANGE      = 44,
    SF2_LOOP_START_COARSE   = 45,
    SF2_KEY                 = 46,
    SF2_VELOCITY            = 47,
    SF2_ATTENUATION         = 48,
    SF2_LOOP_END_COARSE     = 50,
    SF2_COARSE_TUNE         = 51,
    SF2_FINE_TUNE           = 52,
    SF2_SAMPLE              = 53,
    SF2_SAMPLE_MODE         = 54,   /* bit 0: with a loop */
    SF2_SCALE_TUNING        = 56,
    SF2_EXCLUSIVE           = 57,
    SF2_ROOT_KEY            = 58,
    SF2_SETTINGS            = 61
};

/**
 * One sound of a preset. Addresses count samples in the file. The 32 bit engine of the
 * driver uses it, too, so there must be no gaps.
 */
#pragma pack(push, 1)
struct sf2_zone
{
    s16 value[SF2_SETTINGS];
    u32 start;
    u32 end;                /* after the last sample */
    u32 loop_start;
    u32 loop_end;
    u32 rate;               /* in Hz */
    u8  root_key;           /* the key that plays the sample at its original pitch */
    s8  correction;         /* in cents */
};
#pragma pack(pop)

/** Tables of the file, in the order of #sf2_names in sf2.c */
enum sf2_table
{
    SF2_PRESETS,
    SF2_PRESET_ZONES,
    SF2_PRESET_SETTINGS,
    SF2_INSTRUMENTS,
    SF2_INSTRUMENT_ZONES,
    SF2_INSTRUMENT_SETTINGS,
    SF2_SAMPLES,
    SF2_TABLES
};

/** An open soundfont. */
struct sf2_file
{
    FILE *file;
    u32   data;                     /* position of the first sample in the file */
    u32   data_size;                /* number of samples */
    u32   position[SF2_TABLES];
    u16   count[SF2_TABLES];        /* of records, including the last one, which is empty */
};

/**
 * Opens a soundfont.
 *
 * @param [out] sf2   the soundfont, only valid if it worked
 * @param [in]  name  the file name
 * @return NULL, or what is wrong
 */
const char *sf2_open(struct sf2_file *sf2, const char *name);

/**
 * Closes a soundfont.
 *
 * @param [in] sf2  the soundfont
 */
void sf2_close(struct sf2_file *sf2);

/**
 * Finds the preset for a MIDI program.
 *
 * @param [in]  sf2      the soundfont
 * @param [in]  bank     the bank, 128 for drums
 * @param [in]  program  the program, 0 to 127
 * @param [out] name     gets its name, 21 bytes
 * @return the number of the preset, or -1 if there is none
 */
int sf2_find_preset(struct sf2_file *sf2, u16 bank, u16 program, char *name);

/**
 * Returns which MIDI program a preset is for.
 *
 * @param [in]  sf2      the soundfont
 * @param [in]  preset   the number of the preset
 * @param [out] bank     the bank, 128 for drums
 * @param [out] program  the program, 0 to 127
 * @return 1 if it worked, 0 if there are no more presets or the file is damaged
 */
int sf2_read_preset(struct sf2_file *sf2, int preset, u16 *bank, u16 *program);

/**
 * Lists all sounds of a preset. SF2_KEY_RANGE and SF2_VELOCITY_RANGE tell when to play them.
 *
 * @param [in] sf2     the soundfont
 * @param [in] preset  the number of the preset
 * @param [in] found   is called for each sound, returns 0 to stop, otherwise 1
 * @return 1 if it worked, 0 if #found has stopped it, or -1 if the file is damaged
 */
int sf2_list_zones(struct sf2_file *sf2, int preset, int (*found)(const struct sf2_zone *zone));

/**
 * Checks whether a key or velocity is in a range.
 *
 * @param [in] range  the lowest value in the lower byte, the highest one in the upper byte
 * @param [in] value  the key or velocity
 * @return 1 if it is, otherwise 0
 */
#define SF2_IN_RANGE(range, value) \
    ((value) >= (u8)(range) && (value) <= (u8)((u16)(range) >> 8))

/**
 * Finds the sounds for a key.
 *
 * @param [in]  sf2       the soundfont
 * @param [in]  preset    the number of the preset
 * @param [in]  key       the MIDI key, 0 to 127
 * @param [in]  velocity  how hard it was pressed, 1 to 127
 * @param [out] zones     the sounds
 * @param [in]  size      how many fit into #zones, others are left out
 * @return the number of sounds, or -1 if the file is damaged
 */
int sf2_find_zones(struct sf2_file *sf2, int preset, u8 key, u8 velocity,
                   struct sf2_zone *zones, int size);

/**
 * Reads 16 bit samples.
 *
 * @param [in]  sf2     the soundfont
 * @param [in]  start   the first sample
 * @param [in]  count   the number of samples
 * @param [out] buffer  the samples
 * @return 1 if it worked, otherwise 0
 */
int sf2_read_samples(struct sf2_file *sf2, u32 start, u16 count, s16 *buffer);

#endif
