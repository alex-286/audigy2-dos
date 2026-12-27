/**
 * The engine of A2MIDI: plays MIDI data with the hardware voices of the card.
 *
 * It is a 32 bit program without DOS. It lies in extended memory, together with the
 * tables and the samples of the soundfont. The resident part in conventional memory calls it
 * for each MIDI byte, see call_engine in catch.asm.
 *
 * This file is for the 32 bit engine and for the 16 bit loader. All addresses in the
 * header count from the start of the engine.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      engine.h
 */

#ifndef ENGINE_H
#define ENGINE_H

#include "../src/common.h"

#define ENGINE_SIGNATURE    "A2ENGIN1"

/* What the resident part can ask for. Numbers up to 0xFF are MIDI bytes. Must match catch.asm. */
#define ENGINE_SILENCE      0x100   /* stop all sounds */

#define ENGINE_DRUM_BANK    128

#pragma pack(push, 1)

/** A MIDI program of the soundfont and its sounds. */
struct engine_preset
{
    u16 bank;               /* 128 for drums */
    u16 program;
    u16 first;              /* number of its first sound */
    u16 count;
};

/** The start of the engine. engstart.asm contains it. */
struct engine_header
{
    char signature[8];
    u32  entry;             /* the function that the resident part calls */
    u32  size;              /* of the engine with all its variables and its stack */

    /* The loader sets these: */
    u32  presets;           /* address of the table of struct engine_preset */
    u32  zones;             /* address of the table of struct sf2_zone, with card addresses */
    u16  preset_count;
    u16  io;                /* I/O base address of the card */
    u32  unused_page;       /* see voice_open() */
    u16  first_voice;       /* the engine uses the voices from here */
    u16  end_voice;         /* to the one before this */
    u32  samples_start;     /* card addresses of our samples, to recognize our voices */
    u32  samples_end;
    u32  samples;           /* where the samples are, and how many pages of the card */
    u32  page_count;

    /* Counters: */
    u16  most;              /* voices that were in use at the same time */
    u32  bytes;             /* MIDI bytes */
    u32  notes;             /* keys that were pressed */
    u32  voices;            /* voices that were started */
    u32  stolen;            /* voices that had to stop for a new note */
    u32  stolen_loud;       /* those that could still be heard */
    u32  stolen_held;       /* those whose key was still pressed */
    u32  missing;           /* notes without a sound in the soundfont */
    u32  longest;           /* the longest call, in samples */
    u32  lost;              /* voices that SBEINIT has taken while we used them */
    u32  foreign[2];        /* the voices that we must not use, one bit for each */
    u32  foreign_first[2];  /* the same at the start */
    u32  restless;          /* free voices that were still running after we had stopped them */
    u32  position;          /* where the last voice was that SBEINIT has used later */

    u16  is_later;          /* set by the loader: 1 if #foreign is from an earlier engine */
};

#pragma pack(pop)

#endif
