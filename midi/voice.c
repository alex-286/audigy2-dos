/**
 * The 64 hardware voices of the card.
 *
 * Used by the 16 bit programs and by the 32 bit engine of the driver.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      voice.c
 */

#include "voice.h"
#include "convert.h"
#include <i86.h>

/* --- Registers (sections 1 and 2) ----------------------------------------- */

/* Each voice has its own */
#define PITCH_NOW           0x00    /* and the fraction of the address */
#define PITCH_TARGET        0x01    /* and the levels of buses A and B */
#define VOLUME_NOW          0x02    /* and the filter */
#define VOLUME_TARGET       0x03    /* and the filter */
#define FILTER_MEMORY_2     0x04
#define FILTER_MEMORY_1     0x05
#define LOOP_START          0x06    /* and the level of bus C */
#define LOOP_END            0x07    /* and the level of bus D */
#define ADDRESS             0x08    /* and resonance, interpolation, 8 bit */
#define CACHE               0x09
#define CACHE_PAGE_A        0x0C
#define CACHE_PAGE_B        0x0D
#define VOLUME_DELAY        0x10
#define VOLUME_ATTACK       0x11
#define VOLUME_DECAY        0x12
#define LFO1_DELAY          0x13
#define MOD_DELAY           0x14
#define MOD_ATTACK          0x15
#define MOD_DECAY           0x16
#define LFO2_DELAY          0x17
#define PITCH               0x18
#define FILTER_ATTENUATION  0x19
#define MOD_DEPTH           0x1A
#define LFO1_DEPTH          0x1B
#define LFO1_VOLUME         0x1C
#define LFO2_DEPTH          0x1D
#define BUSES_EH            0x7C
#define LEVELS_EH           0x7D
#define BUSES_AD            0x7E

/* One for all voices */
#define PAGE_TABLE          0x40

/* One bit for each voice, voices 32 to 63 in the register after it */
#define LOOP_INTERRUPT      0x58
#define STOP_AT_LOOP        0x5C
#define HALF_INTERRUPT      0x66

#define PORT_CLOCK          0x10            /* counts samples in bits 6 to 25 */

#define ADDRESS_MASK        0x00FFFFFFUL
#define ADDRESS_8BIT        0x01000000UL
#define FILTER_OPEN         0x0000FFFFUL
#define CACHE_EMPTY         0x80000000UL    /* all 64 samples have to be loaded */
#define ENVELOPE_ON         0x0080
#define ENVELOPE_RELEASE    0x8000
#define AT_ONCE             0x7F            /* the shortest attack */
#define NO_DELAY            0x8000

#define MIDI_BUSES          0x0D0C0504UL    /* A left, B right, C and D aren't used */
#define OTHER_BUSES         0x07060504UL    /* E to H, all with level 0 */

/* A voice reads this far ahead: 64 samples of cache, and 3 for the interpolation */
#define READS_AHEAD         (64 - 3)

#define PAGE_MASK           (PAGES - 1UL)

/** I/O base address of the card, set by voice_open(). */
static u16 io_base;

/** Entry of the page table for unused pages, without the page number in the lower bits. */
static u32 unused;

#ifdef __386__

/* Nothing can interrupt the engine, and it must not enable interrupts. */
#define LOCK()
#define UNLOCK()
#else
#define LOCK()      _disable()
#define UNLOCK()    _enable()
#endif

/**
 * Reads a register through the index and the data port.
 *
 * @param [in] port   the address of the index port, the data port is 4 higher
 * @param [in] reg    the register number
 * @param [in] voice  the voice number
 * @return the value of the register
 */
extern u32 in_indexed(u16 port, u16 reg, u16 voice);
#ifdef __386__
#pragma aux in_indexed = \
    "shl eax,16"         \
    "mov ax,cx"          \
    "out dx,eax"         \
    "add dx,4"           \
    "in eax,dx"          \
    parm [dx] [ax] [cx] value [eax] modify exact [eax dx];
#else
#pragma aux in_indexed = \
    ".386"               \
    "shl eax,16"         \
    "mov ax,cx"          \
    "out dx,eax"         \
    "add dx,4"           \
    "in eax,dx"          \
    "mov edx,eax"        \
    "shr edx,16"         \
    parm [dx] [ax] [cx] value [dx ax] modify exact [ax dx];
#endif

/**
 * Writes a register through the index and the data port.
 *
 * @param [in] port   the address of the index port, the data port is 4 higher
 * @param [in] reg    the register number
 * @param [in] voice  the voice number
 * @param [in] value  the new value
 */
extern void out_indexed(u16 port, u16 reg, u16 voice, u32 value);
#ifdef __386__
#pragma aux out_indexed = \
    "shl eax,16"          \
    "mov ax,cx"           \
    "out dx,eax"          \
    "add dx,4"            \
    "mov eax,ebx"         \
    "out dx,eax"          \
    parm [dx] [ax] [cx] [ebx] modify exact [eax dx];
#else
#pragma aux out_indexed = \
    ".386"                \
    "shl eax,16"          \
    "mov ax,cx"           \
    "out dx,eax"          \
    "add dx,4"            \
    "mov ax,si"           \
    "shl eax,16"          \
    "mov ax,bx"           \
    "out dx,eax"          \
    parm [dx] [ax] [cx] [si bx] modify exact [ax dx];
#endif

/**
 * Reads the index port.
 *
 * @param [in] port  the address of the port
 * @return its value
 */
extern u32 in32(u16 port);

/**
 * Writes the index port.
 *
 * @param [in] port   the address of the port
 * @param [in] value  the new value
 */
extern void out32(u16 port, u32 value);
#ifdef __386__
#pragma aux in32  = "in eax,dx" parm [dx] value [eax] modify exact [eax];
#pragma aux out32 = "out dx,eax" parm [dx] [eax] modify exact [];
#endif

/**
 * Reads a register. Interrupts are off meanwhile, because SBEINIT uses the same ports.
 *
 * @param [in] reg    the register number
 * @param [in] voice  the voice number, 0 for registers that exist only once
 * @return the value of the register
 */
static u32 get(u16 reg, u16 voice)
{
    u32 value;

    LOCK();
    value = in_indexed(io_base, reg, voice);
    UNLOCK();
    return value;
}

/**
 * Writes a register. Interrupts are off meanwhile, because SBEINIT uses the same ports.
 *
 * @param [in] reg    the register number
 * @param [in] voice  the voice number, 0 for registers that exist only once
 * @param [in] value  the new value
 */
static void set(u16 reg, u16 voice, u32 value)
{
    LOCK();
    out_indexed(io_base, reg, voice, value);
    UNLOCK();
}

/**
 * Clears the bit of a voice in a register that has one for each voice.
 *
 * @param [in] reg    the register for voices 0 to 31
 * @param [in] voice  the voice number
 */
static void clear_bit(u16 reg, u16 voice)
{
    u32 bit = 1UL << (voice & 31);
    u32 value;

    reg += voice >> 5;
    LOCK();
    value = in_indexed(io_base, reg, 0);
    if (value & bit)
    {
        out_indexed(io_base, reg, 0, value & ~bit);
    }
    UNLOCK();
}

/* --- Voices (sections 2 and 3) -------------------------------------------- */

void voice_open(u16 io, u32 unused_page)
{
    io_base = io;
    unused  = unused_page;
}

u32 voice_page_table(void)
{
    return get(PAGE_TABLE, 0) & 0xFFFFF000UL;
}

int voice_reads(u16 voice, u32 start, u32 end)
{
    u32 address = get(ADDRESS, voice);
    u32 loop    = get(LOOP_END, voice) & ADDRESS_MASK;
    int shift   = address & ADDRESS_8BIT ? 1 : 0;

    if (voice_is_free(voice))
    {
        return 0;
    }
    /* The addresses of 8 bit samples count bytes. */
    loop  >>= shift;
    address = (address & ADDRESS_MASK) >> shift;
    return (address >= start && address < end) || (loop > start && loop <= end);
}

int voice_is_free(u16 voice)
{
    return get(PITCH_NOW, voice) >> 16 == 0 && get(PITCH_TARGET, voice) >> 16 == 0 &&
           !(get(VOLUME_DECAY, voice) & ENVELOPE_ON);
}

void voice_stop(u16 voice)
{
    set(VOLUME_DECAY, voice, 0);
    set(VOLUME_TARGET, voice, FILTER_OPEN);
    set(VOLUME_NOW, voice, FILTER_OPEN);
    set(PITCH_TARGET, voice, 0);
    set(PITCH_NOW, voice, 0);

    /* Forget the addresses of pages, because the page table may change now. */
    set(CACHE_PAGE_A, voice, unused | PAGE_MASK);
    set(CACHE_PAGE_B, voice, unused | PAGE_MASK);
}

void voice_start(u16 voice, const struct voice_setup *setup)
{
    u32 pitch  = (u32)convert_pitch(setup->pitch) << 16;
    u32 volume = 0;
    u16 rom    = setup->pitch < 0xE400 ? 0 : (setup->pitch - 0xE000) >> 10;

    voice_stop(voice);
    clear_bit(LOOP_INTERRUPT, voice);
    clear_bit(HALF_INTERRUPT, voice);
    clear_bit(STOP_AT_LOOP, voice);

    set(BUSES_AD, voice, MIDI_BUSES);
    set(BUSES_EH, voice, OTHER_BUSES);
    set(LEVELS_EH, voice, 0);

    set(PITCH, voice, setup->pitch);
    set(MOD_DELAY, voice, setup->mod_delay);
    set(MOD_ATTACK, voice, setup->mod_attack);
    set(MOD_DECAY, voice, setup->mod_decay);
    set(VOLUME_DELAY, voice, setup->volume_delay);
    set(VOLUME_ATTACK, voice, setup->volume_attack);
    set(FILTER_ATTENUATION, voice, (u16)setup->cutoff << 8 | setup->attenuation);
    set(MOD_DEPTH, voice, setup->mod_depth);
    set(LFO1_DELAY, voice, setup->lfo1_delay);
    set(LFO2_DELAY, voice, setup->lfo2_delay);
    set(LFO1_DEPTH, voice, setup->lfo1_depth);
    set(LFO1_VOLUME, voice, setup->lfo1_volume);
    set(LFO2_DEPTH, voice, setup->lfo2_depth);

    set(LOOP_START, voice, setup->loop_start);
    set(LOOP_END, voice, setup->loop_end);
    set(FILTER_MEMORY_1, voice, 0);
    set(FILTER_MEMORY_2, voice, 0);
    set(ADDRESS, voice, (u32)setup->resonance << 28 | (u32)rom << 25 |
                        (setup->start + READS_AHEAD));
    set(CACHE, voice, CACHE_EMPTY);

    /* Without this, the volume would rise slowly and drums would sound soft. */
    if ((setup->volume_attack & 0x7F) == AT_ONCE && setup->volume_delay == NO_DELAY)
    {
        volume = (u32)convert_volume(setup->attenuation) << 16;
    }
    set(VOLUME_TARGET, voice, volume | (u16)setup->cutoff << 8);
    set(VOLUME_NOW, voice, volume | FILTER_OPEN);

    /* Now it starts. */
    set(PITCH_TARGET, voice, pitch | (u16)setup->left << 8 | setup->right);
    set(PITCH_NOW, voice, pitch);
    set(VOLUME_DECAY, voice, setup->volume_decay | ENVELOPE_ON);
}

void voice_release(u16 voice, const struct voice_setup *setup)
{
    set(MOD_DECAY, voice, ENVELOPE_RELEASE | setup->mod_release);
    set(VOLUME_DECAY, voice, ENVELOPE_RELEASE | ENVELOPE_ON | setup->volume_release);
}

u16 voice_volume(u16 voice)
{
    return (u16)(get(VOLUME_NOW, voice) >> 16);
}

u32 voice_address(u16 voice)
{
    return get(ADDRESS, voice) & ADDRESS_MASK;
}

#ifdef __386__

/* --- Changes while a voice plays ------------------------------------------ */

u32 voice_begin(void)
{
    return in32(io_base);
}

void voice_end(u32 index)
{
    out32(io_base, index);
}

u32 voice_clock(void)
{
    return in32(io_base + PORT_CLOCK) >> 6 & 0xFFFFFUL;
}

u32 voice_position(u16 voice)
{
    u32 address = get(ADDRESS, voice);

    return (address & ADDRESS_MASK) >> (address & ADDRESS_8BIT ? 1 : 0);
}

u32 voice_interrupts(int half, int high)
{
    return get((half ? HALF_INTERRUPT : LOOP_INTERRUPT) + high, 0);
}

void voice_set_pitch(u16 voice, u16 pitch)
{
    set(PITCH, voice, pitch);
}

void voice_set_attenuation(u16 voice, u8 cutoff, u8 attenuation)
{
    set(FILTER_ATTENUATION, voice, (u16)cutoff << 8 | attenuation);
}

void voice_set_levels(u16 voice, u8 left, u8 right)
{
    set(PITCH_TARGET, voice, (get(PITCH_TARGET, voice) & 0xFFFF0000UL) | (u16)left << 8 | right);
}

void voice_set_vibrato(u16 voice, u16 lfo2_depth)
{
    set(LFO2_DEPTH, voice, lfo2_depth);
}

#endif
