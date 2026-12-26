/**
 * Converts the units of SF2 soundfonts to those of the card.
 *
 * Section numbers in comments refer to VOICES.md.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      convert.h
 */

#ifndef CONVERT_H
#define CONVERT_H

#include "sf2.h"
#include "voice.h"
#include "../src/common.h"

/**
 * Converts the pitch of a voice to a playing speed.
 *
 * @param [in] pitch  the pitch, 0xE000 is the original one, 0x1000 is an octave
 * @return the speed, 0x4000 is the original one
 */
u16 convert_pitch(u16 pitch);

/**
 * Converts an attenuation to a volume.
 *
 * @param [in] attenuation  in steps of 0.375 dB
 * @return the volume, linear, 0xFFFF is the maximum
 */
u16 convert_volume(u8 attenuation);

/**
 * Returns the register value for an attack time.
 *
 * @param [in] timecents  the time, 0 is one second, 1200 is twice as long
 * @return the value, 1 to 127
 */
u8 convert_attack(int timecents);

/**
 * Returns the register value for a decay or release time.
 *
 * @param [in] timecents  the time for 100 dB
 * @return the value, 1 to 127
 */
u8 convert_decay(int timecents);

/**
 * Converts cents or timecents to the unit of the pitch register.
 *
 * @param [in] cents  1200 are an octave
 * @return the same with 4096 per octave
 */
long convert_cents(long cents);

/**
 * Converts a velocity or a volume of MIDI to an attenuation.
 *
 * @param [in] value  0 to 127
 * @return the attenuation in steps of 0.375 dB, 0 to 255
 */
u16 convert_midi_volume(u8 value);

/**
 * Converts a position between left and right to the levels of both sides.
 *
 * @param [in]  pan    the position, -500 (left) to 500 (right), others are limited
 * @param [out] left   the level of the left side, 0 to 255
 * @param [out] right  the same for the right side
 */
void convert_pan(int pan, u8 *left, u8 *right);

/**
 * Converts everything about a sound except its addresses.
 *
 * @param [in]  zone      the sound
 * @param [in]  key       the MIDI key, 0 to 127
 * @param [in]  velocity  how hard it was pressed, 1 to 127
 * @param [out] setup     the values for the card, the addresses stay as they are
 */
void convert_zone(const struct sf2_zone *zone, u8 key, u8 velocity, struct voice_setup *setup);

#endif
