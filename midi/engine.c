/**
 * The engine of A2MIDI: plays MIDI data with the hardware voices of the card.
 *
 * Runs with interrupts off and must be fast. It can't call DOS or the BIOS, and there is no
 * C library.
 *
 * SBEINIT plays the sound effects with voices of its own. It normally doesn't use those of the
 * engine, but the engine never touches a voice that doesn't play our samples any more.
 *
 * The voices do most of the work alone: envelopes, vibrato and filters. So the engine
 * only has to run when MIDI data arrives.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      engine.c
 */

#include "engine.h"
#include "convert.h"
#include "sf2.h"
#include "voice.h"
#include "../src/common.h"

#define CHANNELS        16
#define DRUM_CHANNEL    9
#define NO_PRESET       0xFFFF
#define NO_PARAMETER    0x3FFF
#define CENTER          64
#define BEND_CENTER     8192
#define VIBRATO_DEPTH   50      /* cents, for the full modulation wheel (SF2) */
#define FAST_RELEASE    0x7F
#define SYSEX_SIZE      12
#define INAUDIBLE       0x0020  /* a volume of -66 dB */
#define LOUD            0x0200  /* a volume of -42 dB */
#define NO_DELAY        0x8000
#define NEW_NOTES       4       /* the last notes are only stopped if there is no other way */

/** What a voice does. */
enum state
{
    FREE,
    HELD,                       /* the key is pressed */
    SUSTAINED,                  /* the key was released, but the pedal holds the note */
    RELEASED                    /* fades out */
};

/** A MIDI channel. */
struct channel
{
    u16 preset;                 /* number in the table, or NO_PRESET */
    u8  bank;
    u8  program;
    u8  is_drums;
    u8  volume;
    u8  expression;
    u8  pan;
    u8  modulation;
    u8  pressure;
    u8  sustain;                /* 1 while the pedal is pressed */
    u8  bend_range;             /* in semitones */
    u8  bend_range_cents;       /* added to it */
    s8  coarse_tune;            /* in semitones */
    s16 fine_tune;              /* in cents */
    u16 bend;                   /* 0 to 16383 */
    u16 parameter;              /* the one that data entry changes, or NO_PARAMETER */
    u16 data;                   /* the last data entry, 14 bits */
};

/** A voice and what it plays. */
struct playing
{
    struct voice_setup setup;   /* without the settings of the channel */
    u32                note;    /* number of the note, counts up */
    s16                pan;
    u16                exclusive;
    u8                 state;
    u8                 channel;
    u8                 key;
    u8                 is_once; /* 1 if the sample has no loop */
};

extern struct engine_header engine_header;

static struct channel channels[CHANNELS];
static struct playing playing[VOICES];

/** Number of the last note. 0 until the first event has set up everything. */
static u32 last_note;

/** Where each voice was before the engine has used it */
static u32 first_position[VOICES];

/** The volume of all channels, 0 to 127 */
static u8 master_volume;

/* The MIDI message that is being received */
static u8 status;               /* 0 if there is none */
static u8 data[2];
static u8 data_count;
static u8 sysex[SYSEX_SIZE];
static u8 sysex_count;          /* goes on after the end of the array, up to 255 */

/* --- Channels ------------------------------------------------------------- */

/**
 * Finds a preset of the soundfont.
 *
 * @param [in] bank     the bank
 * @param [in] program  the program
 * @return its number, or NO_PRESET
 */
static u16 find_exact(u16 bank, u16 program)
{
    const struct engine_preset *preset = (const struct engine_preset *)engine_header.presets;
    u16 i;

    for (i = 0; i < engine_header.preset_count; i++, preset++)
    {
        if (preset->bank == bank && preset->program == program)
        {
            return i;
        }
    }
    return NO_PRESET;
}

/**
 * Selects the preset for a channel. Variations that the soundfont doesn't have are
 * replaced by the basic sound.
 *
 * @param [in,out] channel  the channel
 */
static void select_preset(struct channel *channel)
{
    u16 bank = channel->is_drums ? ENGINE_DRUM_BANK : channel->bank;

    channel->preset = find_exact(bank, channel->program);
    if (channel->preset == NO_PRESET)
    {
        channel->preset = channel->is_drums ? find_exact(bank, 0)
                                            : find_exact(0, channel->program);
    }
}

/**
 * Sets the controllers to their normal values, as the MIDI message for it demands.
 *
 * @param [out] channel  the channel
 */
static void reset_controllers(struct channel *channel)
{
    channel->expression = 127;
    channel->modulation = 0;
    channel->pressure   = 0;
    channel->sustain    = 0;
    channel->bend       = BEND_CENTER;
    channel->parameter  = NO_PARAMETER;
}

/**
 * Sets all channels to the state after switching on.
 */
static void reset_channels(void)
{
    int i;

    for (i = 0; i < CHANNELS; i++)
    {
        struct channel *channel = &channels[i];

        reset_controllers(channel);
        channel->bank             = 0;
        channel->program          = 0;
        channel->is_drums         = i == DRUM_CHANNEL;
        channel->volume           = 100;
        channel->pan              = CENTER;
        channel->bend_range       = 2;
        channel->bend_range_cents = 0;
        channel->coarse_tune      = 0;
        channel->fine_tune        = 0;
        channel->data             = 0;
        select_preset(channel);
    }
    master_volume = 127;
}

/* --- Voices of SBEINIT ---------------------------------------------------- */

/**
 * Checks whether a voice belongs to SBEINIT.
 *
 * @param [in] number  the number of the voice
 * @return 1 if it does, otherwise 0
 */
static int is_foreign(u16 number)
{
    return (engine_header.foreign[number >> 5] >> (number & 31) & 1) != 0;
}

/**
 * Remembers that a voice belongs to SBEINIT. The engine never uses it again.
 *
 * @param [in] number  the number of the voice
 */
static void set_foreign(u16 number)
{
    engine_header.foreign[number >> 5] |= 1UL << (number & 31);
}

/**
 * Checks whether a voice is at an address of our samples.
 *
 * @param [in] number  the number of the voice
 * @return 1 if it is, otherwise 0
 */
static int is_in_samples(u16 number)
{
    u32 position = voice_position(number);

    return position >= engine_header.samples_start && position < engine_header.samples_end;
}

/**
 * Looks which voices SBEINIT has prepared for itself. Called once, before the first note.
 *
 * An earlier engine has already cleared the interrupts of the voices that it has used. After
 * that, the registers don't show any more that nobody has set them up, so only the first
 * engine looks at them.
 */
static void find_foreign_voices(void)
{
    int half, high;
    u16 i;

    for (half = 0; half < 2 && !engine_header.is_later; half++)
    {
        for (high = 0; high < 2; high++)
        {
            u32 bits = voice_interrupts(half, high);

            if (bits != 0xFFFFFFFFUL)       /* otherwise nobody has set them up */
            {
                engine_header.foreign[high] |= bits;
            }
        }
    }
    for (i = 0; i < VOICES; i++)
    {
        first_position[i] = voice_position(i);
        if (!voice_is_free(i))
        {
            set_foreign(i);
        }
    }
    engine_header.foreign_first[0] = engine_header.foreign[0];
    engine_header.foreign_first[1] = engine_header.foreign[1];
}

/**
 * Remembers that SBEINIT has used a voice after the start.
 *
 * @param [in] number  the number of the voice
 */
static void set_taken(u16 number)
{
    set_foreign(number);
    engine_header.position = voice_position(number);
}

/**
 * Checks whether a voice can be used for a new sound.
 *
 * @param [in] number  the number of the voice
 * @return 1 if it can, otherwise 0
 */
static int is_usable(u16 number)
{
    if (playing[number].state != FREE || is_foreign(number))
    {
        return 0;
    }
    if (is_in_samples(number))
    {
        /* We were the last to use it. The chip can still show it as running after we have
           stopped it, but a new sound replaces everything. */
        engine_header.restless += !voice_is_free(number);
        return 1;
    }
    if (!voice_is_free(number) || voice_position(number) != first_position[number])
    {
        set_taken(number);      /* SBEINIT has used it, and may use it again */
        return 0;
    }
    return 1;
}

/**
 * Checks whether SBEINIT has taken one of our voices. Must be called before each change of
 * a voice that is in use.
 *
 * @param [in] number  the number of the voice
 * @return 1 if it is gone, 0 if it is still ours
 */
static int is_lost(u16 number)
{
    if (is_in_samples(number))
    {
        return 0;
    }
    playing[number].state = FREE;
    set_taken(number);
    engine_header.lost++;
    return 1;
}

/* --- Effects of the channel on a voice ------------------------------------ */

/**
 * Limits a number to a range.
 *
 * @param [in] value  the number
 * @param [in] high   the highest result, the lowest one is 0
 * @return the number, or the limit that is nearer
 */
static u32 limit(long value, long high)
{
    return value < 0 ? 0 : value > high ? high : value;
}

/**
 * Returns the attenuation of a voice.
 *
 * @param [in] voice  the voice and what it plays
 * @return the attenuation for the card
 */
static u8 get_attenuation(const struct playing *voice)
{
    const struct channel *channel = &channels[voice->channel];

    return (u8)limit((long)voice->setup.attenuation + convert_midi_volume(channel->volume) +
                     convert_midi_volume(channel->expression) +
                     convert_midi_volume(master_volume), 255);
}

/**
 * Returns the pitch of a voice.
 *
 * @param [in] voice  the voice and what it plays
 * @return the pitch for the card
 */
static u16 get_pitch(const struct playing *voice)
{
    const struct channel *channel = &channels[voice->channel];
    long range = channel->bend_range * 100L + channel->bend_range_cents;
    long bend  = ((long)channel->bend - BEND_CENTER) * convert_cents(range) / BEND_CENTER;
    long cents = channel->fine_tune;

    if (!channel->is_drums)
    {
        cents += channel->coarse_tune * 100L;
    }
    return (u16)limit(voice->setup.pitch + bend + convert_cents(cents), 0xFFFF);
}

/**
 * Returns the levels of both sides of a voice.
 *
 * @param [in]  voice  the voice and what it plays
 * @param [out] left   the level of the left side
 * @param [out] right  the level of the right side
 */
static void get_levels(const struct playing *voice, u8 *left, u8 *right)
{
    int pan = channels[voice->channel].pan;

    /* 0 and 1 are both left, so that 127 is as far away from the center. */
    convert_pan(voice->pan + ((pan ? pan : 1) - CENTER) * 500 / 63, left, right);
}

/**
 * Returns the depth and the frequency of the vibrato of a voice.
 *
 * @param [in] voice  the voice and what it plays
 * @return the value for the card
 */
static u16 get_vibrato(const struct playing *voice)
{
    const struct channel *channel = &channels[voice->channel];
    int depth  = (s8)(voice->setup.lfo2_depth >> 8);
    int amount = channel->modulation + channel->pressure;

    depth += amount * VIBRATO_DEPTH * 128 / (127 * 1200);
    return (u16)(limit(depth + 128, 255) - 128) << 8 | (voice->setup.lfo2_depth & 0xFF);
}

/** What update_channel() has to change. */
enum update
{
    UPDATE_VOLUME  = 1,
    UPDATE_PITCH   = 2,
    UPDATE_PAN     = 4,
    UPDATE_VIBRATO = 8,
    UPDATE_ALL     = 15
};

/**
 * Changes the voices of a channel after a controller has changed.
 *
 * @param [in] number  the number of the channel
 * @param [in] what    what to change, a sum of #update
 */
static void update_channel(u8 number, int what)
{
    u16 i;

    for (i = engine_header.first_voice; i < engine_header.end_voice; i++)
    {
        const struct playing *voice = &playing[i];
        u8 left, right;

        if (voice->state == FREE || voice->channel != number || is_lost(i))
        {
            continue;
        }
        if (what & UPDATE_VOLUME)
        {
            voice_set_attenuation(i, voice->setup.cutoff, get_attenuation(voice));
        }
        if (what & UPDATE_PITCH)
        {
            voice_set_pitch(i, get_pitch(voice));
        }
        if (what & UPDATE_PAN)
        {
            get_levels(voice, &left, &right);
            voice_set_levels(i, left, right);
        }
        if (what & UPDATE_VIBRATO)
        {
            voice_set_vibrato(i, get_vibrato(voice));
        }
    }
}

/* --- Notes ---------------------------------------------------------------- */

/**
 * Lets a voice fade out.
 *
 * @param [in] number   the number of the voice
 * @param [in] is_fast  1 to do it in some milliseconds
 */
static void release(u16 number, int is_fast)
{
    struct playing *voice = &playing[number];

    if (is_lost(number))
    {
        return;
    }
    if (is_fast)
    {
        voice->setup.volume_release = FAST_RELEASE;
    }
    voice->state = RELEASED;
    voice_release(number, &voice->setup);
}

/**
 * Lets all voices fade out quickly.
 *
 * @param [in] channel  the number of the channel, or CHANNELS for all
 */
static void silence(u8 channel)
{
    u16 i;

    for (i = engine_header.first_voice; i < engine_header.end_voice; i++)
    {
        if (playing[i].state != FREE && (channel == CHANNELS || playing[i].channel == channel))
        {
            release(i, 1);
        }
    }
}

/**
 * Lets all voices fade out quickly, and releases the pedals and other controllers. Otherwise,
 * a game that ends while a pedal is pressed would disturb the next one.
 */
static void silence_all(void)
{
    int i;

    silence(CHANNELS);
    for (i = 0; i < CHANNELS; i++)
    {
        reset_controllers(&channels[i]);
    }
}

/**
 * Handles a key that was released.
 *
 * @param [in] channel  the number of the channel
 * @param [in] key      the key, or 128 for all
 */
static void note_off(u8 channel, u8 key)
{
    u16 i;

    for (i = engine_header.first_voice; i < engine_header.end_voice; i++)
    {
        struct playing *voice = &playing[i];

        if (voice->state != HELD || voice->channel != channel ||
            (key != 128 && voice->key != key))
        {
            continue;
        }
        if (channels[channel].sustain)
        {
            voice->state = SUSTAINED;
        }
        else
        {
            release(i, 0);
        }
    }
}

/**
 * Handles the sustain pedal.
 *
 * @param [in] number      the number of the channel
 * @param [in] is_pressed  1 if it is pressed now
 */
static void set_sustain(u8 number, int is_pressed)
{
    u16 i;

    channels[number].sustain = is_pressed;
    if (is_pressed)
    {
        return;
    }
    for (i = engine_header.first_voice; i < engine_header.end_voice; i++)
    {
        if (playing[i].state == SUSTAINED && playing[i].channel == number)
        {
            release(i, 0);
        }
    }
}

/**
 * Checks whether the sound of a voice has ended.
 *
 * @param [in] number  the number of the voice, it must be in use
 * @return 1 if it has, otherwise 0
 */
static int has_ended(u16 number)
{
    const struct playing *voice = &playing[number];

    if (voice->is_once && voice_address(number) >= voice->setup.loop_start)
    {
        return 1;
    }
    if (voice->state == RELEASED)
    {
        return voice_volume(number) < INAUDIBLE;
    }

    /* Some sounds end while the key is still pressed. But the volume can also be 0 because the
       sound starts later, or because the game has turned down the channel. */
    return voice->setup.volume_decay >> 8 == 0 && voice->setup.volume_delay == NO_DELAY &&
           last_note - voice->note > NEW_NOTES && get_attenuation(voice) < 128 &&
           voice_volume(number) == 0;
}

/**
 * Finds the voices whose sound has ended.
 *
 * @return the number of voices that are still in use
 */
static u16 free_silent_voices(void)
{
    u16 used = 0;
    u16 i;

    for (i = engine_header.first_voice; i < engine_header.end_voice; i++)
    {
        struct playing *voice = &playing[i];

        if (voice->state == FREE || is_lost(i))
        {
            continue;
        }
        if (has_ended(i))
        {
            voice_stop(i);
            voice->state = FREE;
            continue;
        }
        used++;
    }
    return used;
}

/**
 * Finds the voice that nobody will miss: a quiet one, best one that already fades out.
 * free_silent_voices() must have been called before, it finds the voices of SBEINIT.
 *
 * @return the number of the voice, or VOICES if all belong to the current note
 */
static u16 find_quiet_voice(void)
{
    u32 best_score = 0xFFFFFFFFUL;
    u16 best = VOICES;
    u16 i;

    for (i = engine_header.first_voice; i < engine_header.end_voice; i++)
    {
        const struct playing *voice = &playing[i];
        u32 score;

        if (voice->state == FREE || voice->note == last_note)
        {
            continue;       /* free means that SBEINIT uses it */
        }
        score = voice_volume(i);
        if (voice->state != RELEASED)
        {
            score += 0x10000UL;
        }
        if (last_note - voice->note <= NEW_NOTES)
        {
            score += 0x20000UL;
        }
        if (score < best_score)
        {
            best_score = score;
            best       = i;
        }
    }
    return best;
}

/**
 * Finds a voice for a new sound.
 *
 * @return the number of the voice, or VOICES if there is none
 */
static u16 find_voice(void)
{
    int attempt;
    u16 i;

    for (attempt = 0; attempt < 2; attempt++)
    {
        for (i = engine_header.first_voice; i < engine_header.end_voice; i++)
        {
            if (is_usable(i))
            {
                return i;
            }
        }
        if (attempt == 0)
        {
            free_silent_voices();
        }
    }
    i = find_quiet_voice();
    if (i < VOICES)
    {
        engine_header.stolen++;
        engine_header.stolen_loud += voice_volume(i) >= LOUD;
        engine_header.stolen_held += playing[i].state != RELEASED;
    }
    return i;
}

/**
 * Stops the sounds that can't play together with a new one, for example an open hi-hat.
 *
 * @param [in] channel  the number of the channel
 * @param [in] group    the number of the group in the soundfont
 */
static void stop_group(u8 channel, u16 group)
{
    u16 i;

    for (i = engine_header.first_voice; i < engine_header.end_voice; i++)
    {
        const struct playing *voice = &playing[i];

        if (voice->state != FREE && voice->channel == channel && voice->exclusive == group &&
            voice->note != last_note)
        {
            release(i, 1);
        }
    }
}

/**
 * Starts one sound of a note.
 *
 * @param [in] channel   the number of the channel
 * @param [in] key       the key
 * @param [in] velocity  how hard it was pressed
 * @param [in] zone      the sound
 */
static void start_zone(u8 channel, u8 key, u8 velocity, const struct sf2_zone *zone)
{
    static struct voice_setup setup;
    struct playing *voice;
    u16 number;

    if (zone->value[SF2_EXCLUSIVE])
    {
        stop_group(channel, zone->value[SF2_EXCLUSIVE]);
    }
    number = find_voice();
    if (number == VOICES)
    {
        return;
    }
    voice = &playing[number];
    convert_zone(zone, key, velocity, &voice->setup);
    voice->setup.start      = zone->start;
    voice->setup.loop_start = zone->loop_start;
    voice->setup.loop_end   = zone->loop_end;
    voice->note             = last_note;
    voice->pan              = zone->value[SF2_PAN];
    voice->exclusive        = zone->value[SF2_EXCLUSIVE];
    voice->state            = HELD;
    voice->channel          = channel;
    voice->key              = key;
    voice->is_once          = !(zone->value[SF2_SAMPLE_MODE] & 1);

    setup             = voice->setup;
    setup.attenuation = get_attenuation(voice);
    setup.pitch       = get_pitch(voice);
    setup.lfo2_depth  = get_vibrato(voice);
    get_levels(voice, &setup.left, &setup.right);
    voice_start(number, &setup);
    engine_header.voices++;
}

/**
 * Handles a key that was pressed.
 *
 * @param [in] channel   the number of the channel
 * @param [in] key       the key
 * @param [in] velocity  how hard it was pressed
 */
static void note_on(u8 channel, u8 key, u8 velocity)
{
    const struct engine_preset *preset = (const struct engine_preset *)engine_header.presets;
    const struct sf2_zone *zone = (const struct sf2_zone *)engine_header.zones;
    u32 before = engine_header.voices;
    u16 used = 0;
    u16 i;

    engine_header.notes++;
    last_note++;
    for (i = engine_header.first_voice; i < engine_header.end_voice; i++)
    {
        /* The same key again: the old sound ends. */
        if ((playing[i].state == HELD || playing[i].state == SUSTAINED) &&
            playing[i].channel == channel && playing[i].key == key)
        {
            release(i, 0);
        }
    }
    if (channels[channel].preset != NO_PRESET)
    {
        preset += channels[channel].preset;
        zone   += preset->first;
        for (i = 0; i < preset->count; i++, zone++)
        {
            if (SF2_IN_RANGE(zone->value[SF2_KEY_RANGE], key) &&
                SF2_IN_RANGE(zone->value[SF2_VELOCITY_RANGE], velocity))
            {
                start_zone(channel, key, velocity, zone);
            }
        }
    }
    if (engine_header.voices == before)
    {
        engine_header.missing++;
    }
    for (i = engine_header.first_voice; i < engine_header.end_voice; i++)
    {
        used += playing[i].state != FREE;
    }
    if (used > engine_header.most)
    {
        /* Some of them may have ended since the last look. */
        used = free_silent_voices();
        if (used > engine_header.most)
        {
            engine_header.most = used;
        }
    }
}

/* --- Messages ------------------------------------------------------------- */

/**
 * Handles data entry: changes the selected parameter.
 *
 * @param [in] number  the number of the channel
 */
static void set_parameter(u8 number)
{
    struct channel *channel = &channels[number];

    switch (channel->parameter)
    {
        case 0:
            channel->bend_range       = channel->data >> 7;
            channel->bend_range_cents = channel->data & 127;
            break;
        case 1:
            channel->fine_tune = ((s16)channel->data - 8192) * 100 / 8192;
            break;
        case 2:
            channel->coarse_tune = (s8)((channel->data >> 7) - CENTER);
            break;
        default:
            return;
    }
    update_channel(number, UPDATE_PITCH);
}

/**
 * Handles a controller.
 *
 * @param [in] number      the number of the channel
 * @param [in] controller  the number of the controller
 * @param [in] value       its new value
 */
static void control_change(u8 number, u8 controller, u8 value)
{
    struct channel *channel = &channels[number];

    switch (controller)
    {
        case 0:
            channel->bank = value;      /* used by the next program change */
            break;
        case 1:
            channel->modulation = value;
            update_channel(number, UPDATE_VIBRATO);
            break;
        case 6:
            channel->data = (u16)value << 7;
            set_parameter(number);
            break;
        case 7:
            channel->volume = value;
            update_channel(number, UPDATE_VOLUME);
            break;
        case 10:
            channel->pan = value;
            update_channel(number, UPDATE_PAN);
            break;
        case 11:
            channel->expression = value;
            update_channel(number, UPDATE_VOLUME);
            break;
        case 38:
            channel->data = (channel->data & 0x3F80) | value;
            set_parameter(number);
            break;
        case 64:
            set_sustain(number, value >= 64);
            break;
        case 98:
        case 99:
            channel->parameter = NO_PARAMETER;      /* of other makers, not known here */
            break;
        case 100:
            channel->parameter = (channel->parameter & 0x3F80) | value;
            break;
        case 101:
            channel->parameter = (u16)value << 7 | (channel->parameter & 127);
            break;
        case 120:
            silence(number);
            break;
        case 121:
            set_sustain(number, 0);
            reset_controllers(channel);
            update_channel(number, UPDATE_ALL);
            break;
        case 123:
        case 124:
        case 125:
        case 126:
        case 127:
            note_off(number, 128);
            break;
        default:
            break;
    }
}

/**
 * Handles a complete message for a channel.
 */
static void handle_message(void)
{
    u8 number               = status & 15;
    struct channel *channel = &channels[number];

    switch (status >> 4)
    {
        case 0x8:
            note_off(number, data[0]);
            break;
        case 0x9:
            if (data[1])
            {
                note_on(number, data[0], data[1]);
            }
            else
            {
                note_off(number, data[0]);
            }
            break;
        case 0xB:
            control_change(number, data[0], data[1]);
            break;
        case 0xC:
            channel->program = data[0];
            select_preset(channel);
            break;
        case 0xD:
            channel->pressure = data[0];
            update_channel(number, UPDATE_VIBRATO);
            break;
        case 0xE:
            channel->bend = (u16)data[1] << 7 | data[0];
            update_channel(number, UPDATE_PITCH);
            break;
        default:
            break;
    }
}

/**
 * Checks whether the system message starts with some bytes.
 *
 * @param [in] bytes  the bytes. The second one, the number of the device, may be different.
 * @param [in] count  how many
 * @return 1 if it does, otherwise 0
 */
static int sysex_is(const u8 *bytes, u8 count)
{
    u8 i;

    for (i = 0; i < count; i++)
    {
        if (i != 1 && sysex[i] != bytes[i])
        {
            return 0;
        }
    }
    return 1;
}

/**
 * Handles a complete system message, without F0 and F7.
 */
static void handle_sysex(void)
{
    static const u8 gm_on[]    = { 0x7E, 0x7F, 0x09 };      /* and the version */
    static const u8 gs_reset[] = { 0x41, 0x10, 0x42, 0x12, 0x40, 0x00, 0x7F };
    static const u8 gs_part[]  = { 0x41, 0x10, 0x42, 0x12, 0x40 };
    static const u8 volume[]   = { 0x7F, 0x7F, 0x04, 0x01 };
    u8 i;

    if ((sysex_count == 4 && sysex_is(gm_on, sizeof(gm_on))) ||
        (sysex_count == 9 && sysex_is(gs_reset, sizeof(gs_reset))))
    {
        silence(CHANNELS);
        reset_channels();
    }
    else if (sysex_count == 6 && sysex_is(volume, sizeof(volume)))
    {
        master_volume = sysex[5];
        for (i = 0; i < CHANNELS; i++)
        {
            update_channel(i, UPDATE_VOLUME);
        }
    }
    else if (sysex_count == 9 && sysex_is(gs_part, sizeof(gs_part)) &&
             (sysex[5] & 0xF0) == 0x10 && sysex[6] == 0x15)
    {
        /* Uses a channel for drums or not. The numbers are 9, 0 to 8, 10 to 15. */
        i = sysex[5] & 15;
        i = i == 0 ? DRUM_CHANNEL : i <= DRUM_CHANNEL ? i - 1 : i;
        channels[i].is_drums = sysex[7] != 0;
        select_preset(&channels[i]);
    }
}

/**
 * Returns how many data bytes a message has.
 *
 * @return the number, 0 for messages that are ignored
 */
static u8 message_length(void)
{
    if (status >= 0xF0)
    {
        return status == 0xF2 ? 2 : status == 0xF1 || status == 0xF3 ? 1 : 0;
    }
    return status >= 0xC0 && status < 0xE0 ? 1 : 2;
}

/**
 * Handles a MIDI byte.
 *
 * @param [in] byte  the byte
 */
static void receive(u8 byte)
{
    if (byte >= 0xF8)
    {
        return;         /* clock and similar ones, may be anywhere */
    }
    if (byte >= 0x80)
    {
        if (status == 0xF0 && byte == 0xF7)
        {
            handle_sysex();
        }
        status      = byte == 0xF7 ? 0 : byte;
        data_count  = 0;
        sysex_count = 0;
        return;
    }
    if (status == 0xF0)
    {
        if (sysex_count < SYSEX_SIZE)
        {
            sysex[sysex_count] = byte;
        }
        if (sysex_count < 255)
        {
            sysex_count++;
        }
        return;
    }
    if (status == 0)
    {
        return;
    }
    if (data_count < ARRAY_SIZE(data))
    {
        data[data_count++] = byte;
    }
    if (data_count >= message_length())
    {
        data_count = 0;
        if (status < 0xF0)
        {
            handle_message();
        }
        else
        {
            status = 0;
        }
    }
}

/**
 * Handles an event. Called by the resident part through engstart.asm.
 *
 * @param [in] event  a MIDI byte, or ENGINE_SILENCE
 */
void engine_event(u32 event)
{
    u32 index, start, time;

    voice_open(engine_header.io, engine_header.unused_page);
    index = voice_begin();
    start = voice_clock();
    if (last_note == 0)
    {
        last_note = 1;
        reset_channels();
        find_foreign_voices();
    }
    if (event == ENGINE_SILENCE)
    {
        silence_all();
    }
    else if (event < 0x100)
    {
        engine_header.bytes++;
        receive((u8)event);
    }
    time = (voice_clock() - start) & 0xFFFFFUL;
    if (time > engine_header.longest)
    {
        engine_header.longest = time;
    }
    voice_end(index);
}
