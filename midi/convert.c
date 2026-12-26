/**
 * Converts the units of SF2 soundfonts to those of the card.
 *
 * Only uses integers, so that an interrupt handler could call it, too. Logarithms have
 * 4096 steps per octave, like the pitch register.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      convert.c
 */

#include "convert.h"

#define OCTAVE          4096L
#define CARD_RATE       48000UL

/* Section 4: times that belong to register value 16, in timecents */
#define ATTACK_16       (-647)
#define DECAY_16        1653

/**
 * Limits a number to a range.
 *
 * @param [in] value  the number
 * @param [in] low    the lowest result
 * @param [in] high   the highest result
 * @return the number, or the limit that is nearer
 */
static long limit(long value, long low, long high)
{
    return value < low ? low : value > high ? high : value;
}

/**
 * Calculates a logarithm to the base 2.
 *
 * @param [in] value  the number, not 0
 * @return the logarithm, 4096 is 1.0
 */
static long log2_of(u32 value)
{
    long result = 31;
    u16 mantissa;
    int i;

    while (!(value & 0x80000000UL))
    {
        value <<= 1;
        result--;
    }

    /* Each squaring of a number from 1 to 2 gives one more bit. */
    mantissa = (u16)(value >> 16);
    for (i = 0; i < 12; i++)
    {
        u32 square = (u32)mantissa * mantissa;

        result <<= 1;
        if (square & 0x80000000UL)
        {
            result |= 1;
            mantissa = (u16)(square >> 16);
        }
        else
        {
            mantissa = (u16)(square >> 15);
        }
    }
    return result;
}

/**
 * Multiplies a number by a power of 2.
 *
 * @param [in] factor    the number
 * @param [in] exponent  the exponent, 4096 is 1.0. The result must fit into 32 bits.
 * @return the result, rounded down
 */
static u32 times_exp2(u16 factor, long exponent)
{
    /* 32768 * 2 ^ (i / 16), the last one is 1 less so that it fits */
    static const u16 powers[17] =
    {
        32768, 34219, 35734, 37316, 38968, 40693, 42495, 44376, 46341, 48393, 50535, 52773,
        55109, 57549, 60097, 62757, 65535
    };
    u16 fraction = (u16)exponent & 4095;
    int shift    = (int)(exponent >> 12);
    u16 below    = powers[fraction >> 8];
    u16 above    = powers[(fraction >> 8) + 1];
    u32 power    = below + ((u32)(above - below) * (fraction & 255) >> 8);
    u32 result   = factor * power;

    /* The power has 15 bits after the point. */
    shift -= 15;
    if (shift <= -32)
    {
        return 0;
    }
    return shift < 0 ? result >> -shift : result << shift;
}

long convert_cents(long cents)
{
    return cents * 256 / 75;
}

u16 convert_pitch(u16 pitch)
{
    /* Two octaves up would need one bit more. */
    return (u16)limit(times_exp2(0x4000, (long)pitch - 0xE000L), 0, 0xFFFFL);
}

u16 convert_volume(u8 attenuation)
{
    /* 16 steps are 6 dB, so half the volume. */
    return (u16)times_exp2(0xFFFF, -(long)attenuation * (OCTAVE / 16));
}

/**
 * Returns the register value for a time of an envelope (section 4).
 *
 * @param [in] timecents  the time
 * @param [in] middle     the time that belongs to value 16
 * @return the value, 1 to 127
 */
static u8 convert_time(int timecents, int middle)
{
    long difference = (long)middle - timecents;
    long value;

    /* Up to 16, half the value means twice the time. Above, 16 more mean half the time. */
    value = difference < 0 ? times_exp2(16, convert_cents(difference)) : 16 + difference / 75;
    return (u8)limit(value, 1, 127);
}

u8 convert_attack(int timecents)
{
    return convert_time(timecents, ATTACK_16);
}

u8 convert_decay(int timecents)
{
    return convert_time(timecents, DECAY_16);
}

/**
 * Returns the register value for a delay.
 *
 * @param [in] timecents  the time
 * @return the value, 0x8000 is no delay, one less is 0.666 ms
 */
static u16 convert_delay(int timecents)
{
    /* One second is 1501.5 steps. */
    long time  = limit(timecents, -12000, 8000);
    long steps = time == -12000 ? 0 : times_exp2(48048U, convert_cents(time)) >> 5;

    return (u16)(0x8000UL - limit(steps, 0, 0x7FFF));
}

/**
 * Returns the register value for attack and hold time.
 *
 * @param [in] attack  the attack time in timecents
 * @param [in] hold    the hold time in timecents
 * @return the value
 */
static u16 convert_attack_hold(int attack, long hold)
{
    /* One second is 11.34 steps of 88.2 ms. */
    long steps = times_exp2(46449U, convert_cents(limit(hold, -12000, 5000))) >> 12;

    return (u16)(127 - limit(steps, 0, 126)) << 8 | convert_attack(attack);
}

/**
 * Converts the depth of a modulation to a signed byte.
 *
 * @param [in] amount  the depth
 * @param [in] full    the depth that belongs to 128
 * @return the byte
 */
static u8 convert_depth(int amount, int full)
{
    return (u8)limit((long)amount * 128 / full, -128, 127);
}

/**
 * Returns the register value for the frequency of an oscillator.
 *
 * @param [in] cents  the frequency in cents, 0 is 8.176 Hz
 * @return the value, in steps of 0.039 Hz
 */
static u8 convert_frequency(int cents)
{
    /* 8.176 Hz are 209.6 steps. */
    return (u8)limit(times_exp2(53658U, convert_cents(limit(cents, -16000, 2000))) >> 8, 0, 255);
}

/**
 * Returns the level of one side (section 3).
 *
 * @param [in] part  how much of the sound goes there, 0 to 1000
 * @return the level, 0 to 255
 */
static u8 convert_level(int part)
{
    /* 1 - (1 - part)^3, because the levels of the card aren't linear */
    u32 rest = 1000 - part;

    return (u8)(255 - (rest * rest * rest / 1000000UL * 255 + 500) / 1000);
}

u16 convert_midi_volume(u8 value)
{
    /* The volume is the square of the value: 32.1 steps per octave. */
    return value ? (u16)((log2_of(127) - log2_of(value)) * 321 / (OCTAVE * 10)) : 255;
}

void convert_pan(int pan, u8 *left, u8 *right)
{
    pan    = (int)limit(pan, -500, 500);
    *left  = convert_level(500 - pan);
    *right = convert_level(500 + pan);
}

/**
 * Returns the attenuation (section 5).
 *
 * @param [in] centibels  the attenuation of the sound
 * @param [in] velocity   how hard the key was pressed, 1 to 127
 * @return the attenuation in steps of 0.375 dB
 */
static u8 convert_attenuation(int centibels, u8 velocity)
{
    long steps = convert_midi_volume(velocity ? velocity : 1);

    /* E-mu's cards only use 40 percent of the value, and soundfonts expect that. */
    steps += limit(centibels, 0, 1440) * 4 / 10 * 4 / 15;
    return (u8)limit(steps, 0, 255);
}

void convert_zone(const struct sf2_zone *zone, u8 key, u8 velocity, struct voice_setup *setup)
{
    const s16 *v = zone->value;
    int from_60;
    long cents, pitch;

    if (v[SF2_KEY] >= 0)
    {
        key = (u8)v[SF2_KEY];
    }
    if (v[SF2_VELOCITY] >= 0)
    {
        velocity = (u8)v[SF2_VELOCITY];
    }
    from_60 = 60 - key;

    cents = (long)(key - (v[SF2_ROOT_KEY] >= 0 ? v[SF2_ROOT_KEY] : zone->root_key)) *
            v[SF2_SCALE_TUNING] + v[SF2_COARSE_TUNE] * 100L + v[SF2_FINE_TUNE] +
            zone->correction;
    pitch = 0xE000L + log2_of(zone->rate) - log2_of(CARD_RATE) + convert_cents(cents);
    setup->pitch       = (u16)limit(pitch, 0, 0xFFFFL);
    setup->attenuation = convert_attenuation(v[SF2_ATTENUATION], velocity);
    setup->cutoff      = (u8)limit(((long)v[SF2_CUTOFF] + 15) / 29 - 153, 0, 255);
    setup->resonance   = (u8)limit(v[SF2_RESONANCE] / 15, 0, 15);

    convert_pan(v[SF2_PAN], &setup->left, &setup->right);

    setup->volume_delay   = convert_delay(v[SF2_VOLUME_DELAY]);
    setup->volume_attack  = convert_attack_hold(v[SF2_VOLUME_ATTACK], v[SF2_VOLUME_HOLD] +
                                                (long)from_60 * v[SF2_VOLUME_HOLD_KEY]);
    setup->volume_decay   = (u16)limit(127 - v[SF2_VOLUME_SUSTAIN] * 2L / 15, 0, 127) << 8 |
                            convert_decay((int)limit(v[SF2_VOLUME_DECAY] +
                                                     (long)from_60 * v[SF2_VOLUME_DECAY_KEY],
                                                     -12000, 8000));
    setup->volume_release = convert_decay(v[SF2_VOLUME_RELEASE]);

    setup->mod_delay   = convert_delay(v[SF2_MOD_DELAY]);
    setup->mod_attack  = convert_attack_hold(v[SF2_MOD_ATTACK], v[SF2_MOD_HOLD] +
                                             (long)from_60 * v[SF2_MOD_HOLD_KEY]);
    setup->mod_decay   = (u16)limit(127 - v[SF2_MOD_SUSTAIN] * 127L / 1000, 0, 127) << 8 |
                         convert_decay((int)limit(v[SF2_MOD_DECAY] +
                                                  (long)from_60 * v[SF2_MOD_DECAY_KEY],
                                                  -12000, 8000));
    setup->mod_release = convert_decay(v[SF2_MOD_RELEASE]);
    setup->mod_depth   = (u16)convert_depth(v[SF2_MOD_TO_PITCH], 1200) << 8 |
                         convert_depth(v[SF2_MOD_TO_FILTER], 7200);

    setup->lfo1_delay  = convert_delay(v[SF2_LFO1_DELAY]);
    setup->lfo1_depth  = (u16)convert_depth(v[SF2_LFO1_TO_PITCH], 1200) << 8 |
                         convert_depth(v[SF2_LFO1_TO_FILTER], 3600);
    setup->lfo1_volume = (u16)convert_depth(v[SF2_LFO1_TO_VOLUME], 120) << 8 |
                         convert_frequency(v[SF2_LFO1_FREQUENCY]);
    setup->lfo2_delay  = convert_delay(v[SF2_LFO2_DELAY]);
    setup->lfo2_depth  = (u16)convert_depth(v[SF2_LFO2_TO_PITCH], 1200) << 8 |
                         convert_frequency(v[SF2_LFO2_FREQUENCY]);
}
