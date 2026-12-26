/**
 * MIDVOICE - plays a sound with free hardware voices of an Audigy 2 card.
 *
 * Without a file it plays a tone and measures whether the voices work as VOICES.md says. With
 * an SF2 soundfont it plays some notes of an instrument. SBEINIT and A2CONF must have run before.
 *
 * Nothing stays resident. At the end, the voices are stopped and the memory is free again.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      midvoice.c
 */

#include "convert.h"
#include "pages.h"
#include "physmem.h"
#include "sf2.h"
#include "voice.h"
#include "xms.h"
#include "../src/card.h"
#include "../src/common.h"
#include <i86.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --- Clocks --------------------------------------------------------------- */

#define PORT_CLOCK      0x10    /* counts samples in bits 6 to 25 */
#define CLOCK_MASK      0xFFFFFUL
#define SAMPLES_PER_MS  48

/**
 * Returns the time of the BIOS.
 *
 * @return the time, 18.2 ticks are one second
 */
static u32 bios_ticks(void)
{
    return *(volatile u32 __far *)MK_FP(0x40, 0x6C);
}

/**
 * Waits, using the clock of the BIOS.
 *
 * @param [in] ticks  how long to wait, 18.2 ticks are one second
 */
static void wait_ticks(u16 ticks)
{
    u32 last = bios_ticks();

    while (ticks > 0)
    {
        u32 now = bios_ticks();

        if (now != last)
        {
            last = now;
            ticks--;
        }
    }
}

/**
 * Returns the time of the card.
 *
 * @return the time in samples, starts again after 21 seconds
 */
static u32 card_clock(void)
{
    return reg_read(PORT32, PORT_CLOCK) >> 6 & CLOCK_MASK;
}

/* --- Sample memory -------------------------------------------------------- */

#define FIRST_PAGE      4096    /* the upper half, in case SBEINIT uses the lower one */
#define MOST_PAGES      4095
#define SILENCE         128     /* samples after each sound, for the end of the cache */
#define BUFFER_SAMPLES  2048

/** The memory for all samples. */
static struct xms_block memory;

/** Its size in pages. */
static u16 memory_pages;

/** How many samples are in use. */
static u32 memory_used;

static s16 buffer[BUFFER_SAMPLES];

/**
 * Allocates the memory for the samples. The card can't see it yet.
 *
 * @param [in] samples  the number of samples
 * @return NULL, or what is wrong
 */
static const char *memory_open(u32 samples)
{
    u32 pages = (samples + PAGE_SAMPLES - 1) / PAGE_SAMPLES;

    if (pages > MOST_PAGES)
    {
        return "the samples are too large";
    }
    memory_pages = (u16)pages;
    memory_used  = 0;
    if (!pages_free(FIRST_PAGE, memory_pages))
    {
        return "the sample memory of the card is in use";
    }

    /* One page more, because the block may start in the middle of a page. */
    if (!xms_alloc((memory_pages + 1) * 4, &memory))
    {
        return "not enough extended memory";
    }
    return NULL;
}

/**
 * Returns the offset of the first page in the memory block.
 *
 * @return the offset in bytes
 */
static u32 memory_start(void)
{
    return -memory.physical & 4095;
}

/**
 * Adds samples to the memory and checks that they are at the address that the card will use.
 *
 * @param [in] samples  the samples, in the data segment
 * @param [in] count    the number of samples
 * @return 1 if it worked, otherwise 0
 */
static int memory_add(const s16 *samples, u16 count)
{
    static s16 check[64];
    u32 offset = memory_start() + memory_used * 2;
    u16 size   = count < ARRAY_SIZE(check) ? count * 2 : sizeof(check);

    if (memory_used + count > (u32)memory_pages * PAGE_SAMPLES ||
        !xms_write(&memory, offset, samples, count * 2) ||
        !phys_read(memory.physical + offset, check, size) ||
        memcmp(check, samples, size) != 0)
    {
        return 0;
    }
    memory_used += count;
    return 1;
}

/**
 * Adds silence to the memory.
 *
 * @return 1 if it worked, otherwise 0
 */
static int memory_add_silence(void)
{
    static const s16 silence[SILENCE];

    return memory_add(silence, SILENCE);
}

/**
 * Returns the address for the card where the next samples go.
 *
 * @return the address in samples
 */
static u32 memory_address(void)
{
    return (u32)FIRST_PAGE * PAGE_SAMPLES + memory_used;
}

/**
 * Lets the card see the samples.
 *
 * @return 1 if it worked, otherwise 0
 */
static int memory_show(void)
{
    return pages_map(FIRST_PAGE, memory_pages, memory.physical + memory_start());
}

/**
 * Hides the samples from the card and frees the memory. No voice may use them any more.
 */
static void memory_close(void)
{
    if (pages_map(FIRST_PAGE, memory_pages, 0))
    {
        xms_release(&memory);
        return;
    }
    printf("Warning: the page table couldn't be restored, please restart the PC.\n");
}

/* --- Sounds --------------------------------------------------------------- */

#define MOST_SOUNDS     32

/** A voice and what it plays. */
struct sound
{
    struct voice_setup setup;
    u16                voice;
    u8                 note;    /* sounds with the same number start together */
};

static struct sound sounds[MOST_SOUNDS];
static int sound_count;

/** The voice that next_voice() has returned last. */
static u16 last_voice = END_VOICE;

/**
 * Finds a voice that nobody uses. SBEINIT needs the last two for sound effects.
 *
 * @return the voice number, or VOICES if there is none left
 */
static u16 next_voice(void)
{
    while (last_voice > 0)
    {
        if (voice_is_free(--last_voice))
        {
            return last_voice;
        }
    }
    return VOICES;
}

/**
 * Starts all sounds of a note.
 *
 * @param [in] note  the number of the note
 */
static void start_note(int note)
{
    int i;

    for (i = 0; i < sound_count; i++)
    {
        if (sounds[i].note == note)
        {
            voice_start(sounds[i].voice, &sounds[i].setup);
        }
    }
}

/**
 * Lets all sounds of a note fade out.
 *
 * @param [in] note  the number of the note
 */
static void release_note(int note)
{
    int i;

    for (i = 0; i < sound_count; i++)
    {
        if (sounds[i].note == note)
        {
            voice_release(sounds[i].voice, &sounds[i].setup);
        }
    }
}

/**
 * Stops all sounds.
 */
static void stop_all(void)
{
    int i;

    for (i = 0; i < sound_count; i++)
    {
        voice_stop(sounds[i].voice);
    }
}

/* --- Test tone ------------------------------------------------------------ */

#define TONE_PERIOD     96              /* 500 Hz */
#define TONE_PERIODS    50
#define TONE_SAMPLES    (TONE_PERIOD * TONE_PERIODS)
#define TONE_STEP       4289            /* 2 * sin(pi / TONE_PERIOD) * 65536 */
#define TONE_PEAK       (12000L * 16)
#define TIMEOUT         91              /* 5 seconds */
#define FALL            64              /* 1/64 is 36.1 dB less */

/**
 * Puts the tone into the memory.
 *
 * @return 1 if it worked, otherwise 0
 */
static int make_tone(void)
{
    long sine = 0, cosine = TONE_PEAK;
    int i;

    for (i = 0; i < TONE_PERIOD; i++)
    {
        buffer[i] = (s16)(sine / 16);
        sine     += cosine * TONE_STEP / 65536L;
        cosine   -= sine * TONE_STEP / 65536L;
    }
    if (!memory_add_silence())
    {
        return 0;
    }
    for (i = 0; i < TONE_PERIODS; i++)
    {
        if (!memory_add(buffer, TONE_PERIOD))
        {
            return 0;
        }
    }
    return memory_add(buffer, TONE_PERIOD) && memory_add_silence();
}

/**
 * Returns the settings of a sound that only plays the tone.
 *
 * @param [in]  loop_start  the address of the tone
 * @param [out] setup       the settings
 */
static void tone_setup(u32 loop_start, struct voice_setup *setup)
{
    memset(setup, 0, sizeof(*setup));
    setup->start          = loop_start;
    setup->loop_start     = loop_start;
    setup->loop_end       = loop_start + TONE_SAMPLES;
    setup->pitch          = 0xE000;
    setup->attenuation    = 24;         /* 9 dB */
    setup->cutoff         = 0xFF;
    setup->left           = 0xFF;
    setup->right          = 0xFF;
    setup->volume_delay   = 0x8000;
    setup->volume_attack  = 0x7F7F;
    setup->volume_decay   = 0x7F7F;
    setup->volume_release = convert_decay(-1200);
    setup->mod_delay      = 0x8000;
    setup->mod_attack     = 0x7F7F;
    setup->mod_decay      = 0x7F7F;
    setup->mod_release    = 0x7F;
    setup->lfo1_delay     = 0x8000;
    setup->lfo2_delay     = 0x8000;
}

/**
 * Measures how fast a voice plays, and shows it.
 *
 * @param [in] voice  the voice, it must play the tone at its original pitch
 */
static void measure_speed(u16 voice)
{
    u32 ticks = bios_ticks();
    u32 start_clock, start_address, time, distance;

    start_clock   = card_clock();
    start_address = voice_address(voice);
    do
    {
        time     = card_clock() - start_clock & CLOCK_MASK;
        distance = voice_address(voice) + TONE_SAMPLES - start_address;
    }
    while (time < TONE_SAMPLES / 2 && bios_ticks() - ticks < TIMEOUT);
    distance %= TONE_SAMPLES;
    printf("Speed: %lu samples in %lu samples of the clock (should be the same)\n", distance,
           time);
}

/**
 * Measures how long the volume of a voice takes to reach a limit.
 *
 * @param [in] voice   the voice
 * @param [in] limit   the volume to wait for
 * @param [in] rising  1 to wait until it is louder, 0 until it is softer
 * @return the time in ms, or 0 if it takes too long
 */
static u32 measure_volume(u16 voice, u16 limit, int rising)
{
    u32 ticks = bios_ticks();
    u32 start = card_clock();

    while (bios_ticks() - ticks < TIMEOUT)
    {
        u16 volume = voice_volume(voice);

        if (rising ? volume >= limit : volume <= limit)
        {
            return (card_clock() - start & CLOCK_MASK) / SAMPLES_PER_MS;
        }
    }
    return 0;
}

/**
 * Plays the tone and measures the envelopes.
 *
 * @return 0 if everything worked, otherwise 1
 */
static int play_tone(void)
{
    static const char *const names[] = { "left", "right", "both sides" };
    struct sound *sound = &sounds[0];
    const char *error;
    u16 full;
    u32 attack, decay;
    int i;

    sound->voice = next_voice();
    if (sound->voice == VOICES)
    {
        printf("Error: no voice is free.\n");
        return 1;
    }
    error = memory_open(TONE_SAMPLES + TONE_PERIOD + 2 * SILENCE);
    if (error)
    {
        printf("Error: %s.\n", error);
        return 1;
    }
    tone_setup(memory_address() + SILENCE, &sound->setup);
    sound_count = 1;
    if (!make_tone() || !memory_show())
    {
        printf("Error: can't write the samples.\n");
        memory_close();
        return 1;
    }
    printf("Voice %u, samples at %08lX, address %06lX\n", sound->voice,
           memory.physical + memory_start(), sound->setup.start);

    for (i = 0; i < ARRAY_SIZE(names); i++)
    {
        printf("Tone 500 Hz, %s\n", names[i]);
        sound->setup.left  = i == 1 ? 0 : 0xFF;
        sound->setup.right = i == 0 ? 0 : 0xFF;
        start_note(0);
        wait_ticks(18);
        if (i == 2)
        {
            measure_speed(sound->voice);
            printf("Volume: %04X (should be about %04X)\n", voice_volume(sound->voice),
                   convert_volume(sound->setup.attenuation));
        }
        voice_stop(sound->voice);
        wait_ticks(6);
    }

    printf("Tone with a slow start and a slow end\n");
    full = convert_volume(sound->setup.attenuation);
    sound->setup.volume_attack = 0x7F00 | convert_attack(0);
    sound->setup.volume_decay  = convert_decay(2400);
    start_note(0);
    attack = measure_volume(sound->voice, full - full / 16, 1);
    decay  = measure_volume(sound->voice, full / FALL, 0);
    printf("Attack: %lu ms (should be about 1000)\n", attack);
    printf("Decay by 36 dB: %lu ms (should be about 1440)\n", decay);

    stop_all();
    memory_close();
    return 0;
}

/* --- Soundfont ------------------------------------------------------------ */

#define DRUM_BANK       128
#define VELOCITY        100
#define ZONES_PER_NOTE  4
#define NOTES           4

/** Samples in the file and where they are in the memory. */
struct loaded
{
    u32 start;
    u32 end;
    u32 address;
};

static struct loaded loaded[MOST_SOUNDS];
static struct sf2_zone zones[MOST_SOUNDS];

/**
 * Finds a sample that an earlier sound uses, too.
 *
 * @param [in] number  the number of the sound
 * @return the number of the earlier sound, or #number if there is none
 */
static int find_loaded(int number)
{
    int i;

    for (i = 0; i < number; i++)
    {
        if (zones[i].start == zones[number].start && zones[i].end == zones[number].end)
        {
            return i;
        }
    }
    return number;
}

/**
 * Finds the sounds for some notes.
 *
 * @param [in] sf2     the soundfont
 * @param [in] preset  the number of the preset
 * @param [in] keys    the MIDI keys
 * @return the number of samples that are needed, or 0 if the file is damaged
 */
static u32 find_sounds(struct sf2_file *sf2, int preset, const u8 keys[NOTES])
{
    u32 samples = SILENCE;
    int note, count;

    sound_count = 0;
    for (note = 0; note < NOTES; note++)
    {
        count = sf2_find_zones(sf2, preset, keys[note], VELOCITY, &zones[sound_count],
                               ZONES_PER_NOTE);
        if (count < 0)
        {
            return 0;
        }
        while (count-- > 0)
        {
            struct sound *sound = &sounds[sound_count];

            sound->note  = note;
            sound->voice = next_voice();
            if (sound->voice == VOICES)
            {
                break;
            }
            convert_zone(&zones[sound_count], keys[note], VELOCITY, &sound->setup);
            if (find_loaded(sound_count) == sound_count)
            {
                samples += zones[sound_count].end - zones[sound_count].start + SILENCE;
            }
            sound_count++;
        }
    }
    return samples;
}

/**
 * Loads the sample of a sound, and sets its addresses.
 *
 * @param [in] sf2     the soundfont
 * @param [in] number  the number of the sound
 * @return 1 if it worked, otherwise 0
 */
static int load_sound(struct sf2_file *sf2, int number)
{
    const struct sf2_zone *zone = &zones[number];
    struct voice_setup *setup   = &sounds[number].setup;
    int earlier                 = find_loaded(number);
    u32 address, position;

    if (earlier != number)
    {
        loaded[number] = loaded[earlier];
    }
    else
    {
        loaded[number].address = memory_address();
        for (position = zone->start; position < zone->end; position += BUFFER_SAMPLES)
        {
            u32 rest  = zone->end - position;
            u16 count = rest < BUFFER_SAMPLES ? (u16)rest : BUFFER_SAMPLES;

            if (!sf2_read_samples(sf2, position, count, buffer) || !memory_add(buffer, count))
            {
                return 0;
            }
        }
        if (!memory_add_silence())
        {
            return 0;
        }
    }
    address      = loaded[number].address;
    setup->start = address;
    if ((zone->value[SF2_SAMPLE_MODE] & 1) && zone->loop_start >= zone->start &&
        zone->loop_end <= zone->end && zone->loop_end > zone->loop_start)
    {
        setup->loop_start = address + (zone->loop_start - zone->start);
        setup->loop_end   = address + (zone->loop_end - zone->start);
    }
    else
    {
        /* Without a loop, the voice repeats the silence at the end. */
        setup->loop_start = address + (zone->end - zone->start) + SILENCE / 4;
        setup->loop_end   = setup->loop_start + SILENCE / 4;
    }
    return 1;
}

/**
 * Plays the notes one after the other, then together.
 */
static void play_notes(void)
{
    int note, i, sounding = 0;

    for (note = 0; note < NOTES; note++)
    {
        start_note(note);
        wait_ticks(8);
        release_note(note);
        wait_ticks(1);
    }
    wait_ticks(9);
    for (note = 0; note < NOTES; note++)
    {
        start_note(note);
    }
    wait_ticks(4);
    for (i = 0; i < sound_count; i++)
    {
        sounding += voice_volume(sounds[i].voice) != 0;
    }
    printf("Chord: %d of %d voices have a sound\n", sounding, sound_count);
    wait_ticks(32);
    for (note = 0; note < NOTES; note++)
    {
        release_note(note);
    }
    wait_ticks(27);
}

/**
 * Plays an instrument of a soundfont.
 *
 * @param [in] name     the file name
 * @param [in] bank     the bank, #DRUM_BANK for drums
 * @param [in] program  the program, 0 to 127
 * @return 0 if everything worked, otherwise 1
 */
static int play_soundfont(const char *name, u16 bank, u16 program)
{
    static const u8 melody[NOTES] = { 60, 64, 67, 72 };     /* C major */
    static const u8 drums[NOTES]  = { 36, 38, 42, 49 };     /* bass, snare, hi-hat, crash */
    struct sf2_file sf2;
    char preset_name[21];
    const char *error = sf2_open(&sf2, name);
    u32 samples;
    int preset, i;

    if (error)
    {
        printf("Error: %s: %s.\n", name, error);
        return 1;
    }
    preset = sf2_find_preset(&sf2, bank, program, preset_name);
    if (preset < 0)
    {
        printf("Error: %s has no program %u in bank %u.\n", name, program, bank);
        sf2_close(&sf2);
        return 1;
    }
    samples = find_sounds(&sf2, preset, bank == DRUM_BANK ? drums : melody);
    printf("%s, %d voices, %lu KB of samples\n", preset_name, sound_count, samples / 512);
    if (sound_count == 0 || samples == 0)
    {
        printf("Error: nothing to play, or the file is damaged.\n");
        sf2_close(&sf2);
        return 1;
    }
    error = memory_open(samples);
    if (error)
    {
        printf("Error: %s.\n", error);
        sf2_close(&sf2);
        return 1;
    }
    if (!memory_add_silence())
    {
        error = "can't write the samples";
    }
    for (i = 0; i < sound_count && !error; i++)
    {
        if (!load_sound(&sf2, i))
        {
            error = "can't load the samples";
        }
    }
    sf2_close(&sf2);
    if (!error && !memory_show())
    {
        error = "can't change the page table";
    }
    if (error)
    {
        printf("Error: %s.\n", error);
        memory_close();
        return 1;
    }
    for (i = 0; i < sound_count && i < 12; i++)
    {
        const struct voice_setup *setup = &sounds[i].setup;

        printf("%d: voice %u at %06lX loop %06lX-%06lX pitch %04X att %02X cut %02X %02X:%02X\n",
               sounds[i].note + 1, sounds[i].voice, setup->start, setup->loop_start,
               setup->loop_end, setup->pitch, setup->attenuation, setup->cutoff, setup->left,
               setup->right);
    }
    play_notes();
    stop_all();
    memory_close();
    return 0;
}

/* --- Main program --------------------------------------------------------- */

/**
 * Shows how to use the program.
 *
 * @return 2, the result of the program for wrong arguments
 */
static int print_usage(void)
{
    printf("Plays a sound with free hardware voices of an Audigy 2. Run it after SBEINIT\n"
           "and A2CONF.\n\n"
           "Usage: MIDVOICE [soundfont.sf2 [program | DRUMS]]\n\n"
           "Without a soundfont it plays a tone and measures the voices.\n"
           "  program  a General MIDI program, 1 to 128. 1 is a piano.\n"
           "  DRUMS    the drum kit\n");
    return 2;
}

/**
 * Prepares the card and plays a tone or an instrument.
 *
 * @param [in] argc  the number of arguments, including the program name
 * @param [in] argv  the arguments: file name and program
 * @return 0 if everything worked, 1 if not, 2 for a wrong argument
 */
int main(int argc, char **argv)
{
    const char *error;
    struct card card;
    u16 bank = 0, program = 1;

    printf("MIDVOICE 0.2 - plays hardware voices of an Audigy 2\n" COPYRIGHT);
    if (argc > 3 || (argc > 1 && (argv[1][0] == '/' || argv[1][0] == '-')))
    {
        return print_usage();
    }
    if (argc == 3)
    {
        bank    = stricmp(argv[2], "DRUMS") == 0 ? DRUM_BANK : 0;
        program = bank ? 1 : (u16)atoi(argv[2]);
        if (program < 1 || program > 128)
        {
            return print_usage();
        }
    }
    if (card_find(&card) != CARD_OK)
    {
        printf("Error: no usable Audigy 2 found.\n");
        return 1;
    }
    error = pages_open(&card);
    if (error)
    {
        printf("Error: %s.\n", error);
        return 1;
    }

    /* Ctrl+C must not end the program while the card uses its memory. */
    signal(SIGINT, SIG_IGN);
    return argc > 1 ? play_soundfont(argv[1], bank, program - 1) : play_tone();
}
