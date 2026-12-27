/**
 * A2MIDI - plays MIDI music with an SF2 soundfont on the hardware voices of an Audigy 2.
 *
 * Runs after SBEINIT, which still plays everything else, and after A2CONF. The first call
 * loads the soundfont and stays resident, see CAPTURE.md. Every further call shows whether the
 * driver works, or replaces the soundfont. Restart the PC to remove the driver.
 *
 * The extended memory contains, in this order: the engine (engine.c), the sounds and the
 * presets of the soundfont, and its samples.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      a2midi.c
 */

#include "catch.h"
#include "engine.h"
#include "pages.h"
#include "physmem.h"
#include "pmscan.h"
#include "sf2.h"
#include "voice.h"
#include "xms.h"
#include "../src/card.h"
#include "../src/common.h"
#include <conio.h>
#include <dos.h>
#include <i86.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SIGNATURE       "A2MIDI11"
#define NAME_LENGTH     6       /* the signature without the version */
#define NMI             2
#define DOS_INT         0x21
#define FIRST_PAGE      4096    /* the upper half, in case SBEINIT uses the lower one */
#define MOST_PAGES      4095
#define SILENCE         128     /* samples before the first and after the last sound */
#define MOST_ZONES      0xFFFFU
#define CHUNK           4096    /* samples that are read at once */
#define FADE_TICKS      2       /* until all voices are quiet, 1/18 second each */
#define STOP_TICKS      18      /* how long a voice may still be shown as running */

/** The memory for everything. */
static struct xms_block memory;

/** The start of the engine, as it is in the file, and then with our values. */
static struct engine_header header;

/** Where the samples start in the memory block, at a page of the card. */
static u32 samples_offset;

static s16 buffer[CHUNK];

/**
 * Waits, using the clock of the BIOS.
 *
 * @param [in] ticks  how long to wait, 18.2 are one second
 */
static void wait_ticks(u16 ticks)
{
    volatile u32 __far *clock = MK_FP(0x40, 0x6C);
    u32 last = *clock;

    while (ticks > 0)
    {
        u32 now = *clock;

        if (now != last)
        {
            last = now;
            ticks--;
        }
    }
}

/* --- Engine --------------------------------------------------------------- */

/**
 * Opens this program and finds the engine. It lies behind the part that DOS loads.
 *
 * @param [in] name  the file name of this program
 * @return the file, or NULL if there is no engine
 */
static FILE *open_engine(const char *name)
{
    u16 exe[3];     /* signature, bytes in the last block, blocks of 512 bytes */
    FILE *file = fopen(name, "rb");
    u32 position;

    if (!file)
    {
        return NULL;
    }
    if (fread(exe, sizeof(exe), 1, file) == 1)
    {
        position = exe[2] * 512UL - (exe[1] ? 512 - exe[1] : 0);
        if (fseek(file, position, SEEK_SET) == 0 &&
            fread(&header, sizeof(header), 1, file) == 1 &&
            memcmp(header.signature, ENGINE_SIGNATURE, sizeof(header.signature)) == 0 &&
            fseek(file, position, SEEK_SET) == 0)
        {
            return file;
        }
    }
    fclose(file);
    return NULL;
}

/**
 * Copies the engine to extended memory. #header must be complete.
 *
 * @param [in] file  the file, at the start of the engine
 * @return 1 if it worked, otherwise 0
 */
static int load_engine(FILE *file)
{
    char check[sizeof(header.signature)];
    u32 offset;

    for (offset = 0; offset < header.size; offset += sizeof(buffer))
    {
        /* Everything behind the end of the file must be 0. */
        memset(buffer, 0, sizeof(buffer));
        fread(buffer, 1, sizeof(buffer), file);
        if (ferror(file) || !xms_write(&memory, offset, buffer, sizeof(buffer)))
        {
            return 0;
        }
    }
    return xms_write(&memory, 0, &header, sizeof(header)) &&
           phys_read(memory.physical, check, sizeof(check)) &&
           memcmp(check, ENGINE_SIGNATURE, sizeof(check)) == 0;
}

/**
 * Returns the upper half of a segment descriptor.
 *
 * @param [in] base   the address of the segment
 * @param [in] flags  the type in bits 8 to 15, and the size
 * @return the upper half
 */
static u32 descriptor_high(u32 base, u32 flags)
{
    return (base & 0xFF000000UL) | (base >> 16 & 0xFF) | flags;
}

/**
 * Prepares the connection between the resident part and the engine.
 *
 * @param [out] link  the connection, in the resident part
 * @param [in]  size  the size of the engine and the tables in bytes
 */
static void prepare_engine(struct engine_link __far *link, u32 size)
{
    u32 base   = (u32)FP_SEG(link) << 4;
    u32 engine = memory.physical;
    int i;

    /* The engine can only reach itself and the tables. Other accesses are exceptions. */
    link->gdt[1][0] = engine << 16 | (u16)(size >> 12);
    link->gdt[1][1] = descriptor_high(engine, 0x00C09A00UL);
    link->gdt[2][0] = link->gdt[1][0];
    link->gdt[2][1] = descriptor_high(engine, 0x00C09200UL);
    link->gdt[3][0] = base << 16 | 0xFFFF;
    link->gdt[3][1] = descriptor_high(base, 0x9A00);
    link->gdt[4][0] = link->gdt[3][0];
    link->gdt[4][1] = descriptor_high(base, 0x9200);
    for (i = 0; i < ENGINE_FAULTS; i++)
    {
        link->idt[i][0] = 3 * 8UL << 16 | engine_faults[i];
        link->idt[i][1] = 0x8E00;
    }
    link->gdt_address = base + FP_OFF(link->gdt);
    link->idt_address = base + FP_OFF(link->idt);
    link->base        = engine;
    link->entry       = header.entry;
    link->stack       = header.size;
    link->handle      = memory.handle;
}

/**
 * Frees the memory of the engine and the soundfont. The card must not use it any more.
 *
 * @param [in,out] link  the connection to the engine
 */
static void free_memory(struct engine_link __far *link)
{
    memory.handle = link->handle;
    link->handle  = 0;
    link->base    = 0;
    xms_release(&memory);
}

/* --- Soundfont ------------------------------------------------------------ */

/** What list_presets() counts */
static u32 zone_count;
static u16 preset_count;

/** The number of sounds that may hum at their end. */
static u16 bad_ends;

/**
 * Counts a sound.
 *
 * @param [in] zone  the sound
 * @return 1 to go on
 */
static int count_zone(const struct sf2_zone *zone)
{
    (void)zone;
    zone_count++;
    return 1;
}

/**
 * Checks whether a sound ends with silence.
 *
 * @param [in] zone  the sound, with the addresses of the file
 * @return 1 if it does, otherwise 0
 */
static int ends_silent(const struct sf2_zone *zone)
{
    static s16 samples[40];
    int i;

    if (!phys_read(memory.physical + samples_offset + (SILENCE + zone->end) * 2, samples,
                   sizeof(samples)))
    {
        return 0;
    }
    for (i = 0; i < ARRAY_SIZE(samples); i++)
    {
        if (samples[i])
        {
            return 0;
        }
    }
    return 1;
}

/**
 * Writes a sound to the table of the engine, with addresses for the card.
 *
 * @param [in] found  the sound, with addresses of the file
 * @return 1 to go on, 0 if there was an error
 */
static int store_zone(const struct sf2_zone *found)
{
    static struct sf2_zone zone;
    const u32 first = (u32)FIRST_PAGE * PAGE_SAMPLES + SILENCE;

    zone = *found;
    if (!(zone.value[SF2_SAMPLE_MODE] & 1) || zone.loop_start < zone.start ||
        zone.loop_end > zone.end || zone.loop_end <= zone.loop_start)
    {
        /* Without a loop, the voice repeats the silence that follows each sample. */
        zone.value[SF2_SAMPLE_MODE] = 0;
        zone.loop_start             = zone.end + 8;
        zone.loop_end               = zone.end + 40;
        bad_ends                   += !ends_silent(found);
    }
    zone.start      += first;
    zone.end        += first;
    zone.loop_start += first;
    zone.loop_end   += first;
    if (zone_count >= MOST_ZONES ||
        !xms_write(&memory, header.zones + zone_count * sizeof(zone), &zone, sizeof(zone)))
    {
        return 0;
    }
    zone_count++;
    return 1;
}

/**
 * Lists all presets with all their sounds.
 *
 * @param [in] sf2       the soundfont
 * @param [in] is_final  0 to count them, 1 to write them to the tables of the engine
 * @return 1 if it worked, 0 if not
 */
static int list_presets(struct sf2_file *sf2, int is_final)
{
    static struct engine_preset preset;
    int i;

    zone_count   = 0;
    preset_count = 0;
    for (i = 0; sf2_read_preset(sf2, i, &preset.bank, &preset.program); i++)
    {
        preset.first = (u16)zone_count;
        if (sf2_list_zones(sf2, i, is_final ? store_zone : count_zone) != 1)
        {
            return 0;
        }
        preset.count = (u16)(zone_count - preset.first);
        if (is_final && !xms_write(&memory, header.presets + preset_count * sizeof(preset),
                                   &preset, sizeof(preset)))
        {
            return 0;
        }
        preset_count++;
    }
    return zone_count > 0 && zone_count < MOST_ZONES;
}

/**
 * Copies all samples to extended memory and shows the progress.
 *
 * @param [in] sf2  the soundfont
 * @return 1 if it worked, otherwise 0
 */
static int load_samples(struct sf2_file *sf2)
{
    static s16 check[32];
    u32 offset = samples_offset;
    u32 position;

    memset(buffer, 0, SILENCE * 2);
    if (!xms_write(&memory, offset, buffer, SILENCE * 2) ||
        !xms_write(&memory, offset + (SILENCE + sf2->data_size) * 2, buffer, SILENCE * 2))
    {
        return 0;
    }
    offset += SILENCE * 2;
    for (position = 0; position < sf2->data_size; position += CHUNK)
    {
        u32 rest  = sf2->data_size - position;
        u16 count = rest < CHUNK ? (u16)rest : CHUNK;

        if (!sf2_read_samples(sf2, position, count, buffer) ||
            !xms_write(&memory, offset, buffer, count * 2))
        {
            return 0;
        }
        /* The card must find them at the same address. */
        if (count == CHUNK &&
            (!phys_read(memory.physical + offset, check, sizeof(check)) ||
             memcmp(check, buffer, sizeof(check)) != 0))
        {
            return 0;
        }
        offset += count * 2;
        if (position % (CHUNK * 64UL) == 0)
        {
            printf(".");
            fflush(stdout);
        }
    }
    printf("\n");
    return 1;
}

/**
 * Stops all voices that play samples of a soundfont. The chip can show a voice as running
 * shortly after that, so this checks it and tries it again.
 *
 * @param [in] start  the address of the first sample
 * @param [in] end    the address after the last sample
 * @return 1 if it worked, 0 if a voice is still running
 */
static int stop_voices(u32 start, u32 end)
{
    int attempt, running;
    u16 i;

    for (attempt = 0; attempt < STOP_TICKS; attempt++)
    {
        running = 0;
        for (i = FIRST_VOICE; i < END_VOICE; i++)
        {
            if (voice_reads(i, start, end))
            {
                voice_stop(i);
                running = 1;
            }
        }
        if (!running)
        {
            return 1;
        }
        wait_ticks(1);
    }
    return 0;
}

/**
 * Removes the soundfont of an earlier call and its engine, if there is one. Until the next one
 * is ready, SBEINIT gets the music.
 *
 * @param [in,out] link          the connection to the engine
 * @param [in]     command_port  the command port of the MIDI interface
 * @return NULL, or what is wrong
 */
static const char *remove_soundfont(struct engine_link __far *link, u16 command_port)
{
    static struct engine_header old;
    const u32 start = (u32)FIRST_PAGE * PAGE_SAMPLES;
    u16 pages       = MOST_PAGES;
    int is_intact, was_ready;

    if (!link->handle)
    {
        return NULL;
    }
    if (!phys_read(link->base, &old, sizeof(old)))
    {
        return "can't read the memory of the driver";
    }

    /* Otherwise an earlier call was aborted, or a game has overwritten the engine. Then it must
       not be called, and all pages that it may have used are cleared. */
    is_intact = memcmp(old.signature, ENGINE_SIGNATURE, sizeof(old.signature)) == 0 &&
                old.page_count <= MOST_PAGES;
    if (is_intact && link->ready)
    {
        link->silence = 1;              /* all sounds fade out, see end_notes */
        outp(command_port, 0xFF);
        wait_ticks(FADE_TICKS);
    }
    was_ready   = is_intact && link->ready;     /* not if it has caused an exception now */
    link->ready = 0;
    if (is_intact)
    {
        /* The engine may only have noticed now that SBEINIT uses some of its voices. */
        if (!phys_read(link->base, &old, sizeof(old)))
        {
            link->ready = was_ready;
            return "can't read the memory of the driver";
        }
        pages = (u16)old.page_count;
    }
    if (!stop_voices(start, start + (u32)pages * PAGE_SAMPLES))
    {
        link->ready = was_ready;
        return "the card doesn't stop playing";
    }
    if (!pages_map(FIRST_PAGE, pages, 0))
    {
        return "can't change the page table";
    }
    if (!is_intact)
    {
        link->is_later = 1;             /* an engine has run, but its list is gone */
    }
    else if (old.bytes)
    {
        /* The next engine must not use the voices of SBEINIT either. */
        link->is_later   = 1;
        link->foreign[0] = old.foreign[0];
        link->foreign[1] = old.foreign[1];
    }
    free_memory(link);
    return NULL;
}

/**
 * Loads the engine and a soundfont, and lets the card see the samples. Replaces the
 * soundfont of an earlier call, but only if the tables of the new one are fine.
 *
 * @param [in]     sf2           the soundfont
 * @param [in]     engine        the file with the engine
 * @param [in]     card          the card
 * @param [in,out] link          the connection to the engine, in the resident part
 * @param [in]     command_port  the command port of the MIDI interface
 * @return NULL, or what is wrong
 */
static const char *load(struct sf2_file *sf2, FILE *engine, const struct card *card,
                        struct engine_link __far *link, u16 command_port)
{
    const char *error;
    u32 pages = (sf2->data_size + 2 * SILENCE + PAGE_SAMPLES - 1) / PAGE_SAMPLES;
    u32 tables_end, size;

    if (pages > MOST_PAGES)
    {
        return "the soundfont is too large, 16 MB are possible";
    }
    if (!list_presets(sf2, 0))
    {
        return "the soundfont has no sounds, or it is damaged";
    }
    error = remove_soundfont(link, command_port);
    if (error)
    {
        return error;
    }
    if (!pages_free(FIRST_PAGE, (u16)pages))
    {
        return "the sample memory of the card is in use";
    }
    header.samples_start = (u32)FIRST_PAGE * PAGE_SAMPLES;
    header.samples_end   = header.samples_start + pages * PAGE_SAMPLES;
    header.page_count    = pages;
    header.zones         = (header.size + 15) & ~15UL;
    header.presets       = header.zones + zone_count * sizeof(struct sf2_zone);
    header.preset_count  = preset_count;
    header.io            = card->io;
    header.unused_page   = pages_unused();
    header.first_voice   = FIRST_VOICE;
    header.end_voice     = END_VOICE;
    header.is_later      = link->is_later;
    header.foreign[0]    = link->foreign[0];
    header.foreign[1]    = link->foreign[1];
    tables_end           = header.presets + (u32)preset_count * sizeof(struct engine_preset);

    /* One page more, because the block may start in the middle of a page. */
    size = ((tables_end + 4095) / 4096 + pages + 1) * 4;
    printf("%u programs, %lu sounds, %lu KB of extended memory\nLoading ", preset_count,
           zone_count, size);
    fflush(stdout);
    if (size > 0xFFFFUL || !xms_alloc((u16)size, &memory))
    {
        return "not enough extended memory";
    }
    samples_offset = ((memory.physical + tables_end + 4095) & ~4095UL) - memory.physical;
    header.samples = samples_offset;
    prepare_engine(link, tables_end);
    if (!load_engine(engine))
    {
        free_memory(link);
        return "can't load the engine";
    }
    if (!load_samples(sf2) || !list_presets(sf2, 1))
    {
        free_memory(link);
        return "can't load the soundfont";
    }
    if (!pages_map(FIRST_PAGE, (u16)pages, memory.physical + samples_offset))
    {
        pages_map(FIRST_PAGE, (u16)pages, 0);
        return "can't change the page table";
    }
    return NULL;
}

/* --- Test melody ---------------------------------------------------------- */

/** A MIDI message and how long to wait after it. */
struct step
{
    u8 data[3];         /* the last one is END_OF_DATA if there are only two */
    u8 ticks;           /* 18.2 are one second */
};

#define END_OF_DATA     0xFF

/**
 * Plays some notes through the MIDI port, as a game would do.
 *
 * @param [in] port  the MIDI port
 */
static void play_test(u16 port)
{
    static const struct step steps[] =
    {
        { { 0xC0, 0, END_OF_DATA }, 0 }, { { 0xC1, 48, END_OF_DATA }, 0 },
        { { 0xB1, 7, 80 }, 0 },
        { { 0x90, 60, 100 }, 4 }, { { 0x90, 64, 100 }, 4 }, { { 0x90, 67, 100 }, 4 },
        { { 0x90, 72, 100 }, 8 },
        { { 0x91, 48, 90 }, 0 }, { { 0x91, 55, 90 }, 0 }, { { 0x91, 64, 90 }, 0 },
        { { 0x99, 36, 110 }, 4 }, { { 0x99, 42, 90 }, 4 },
        { { 0x99, 38, 110 }, 4 }, { { 0x99, 46, 90 }, 4 },
        { { 0x99, 36, 110 }, 4 }, { { 0x99, 42, 90 }, 4 },
        { { 0x99, 38, 110 }, 4 }, { { 0x99, 49, 100 }, 18 },
        { { 0xB0, 123, 0 }, 0 }, { { 0xB1, 123, 0 }, 0 }, { { 0xB9, 123, 0 }, 18 }
    };
    int i, k;

    for (i = 0; i < ARRAY_SIZE(steps); i++)
    {
        for (k = 0; k < 3 && steps[i].data[k] != END_OF_DATA; k++)
        {
            outp(port, steps[i].data[k]);
        }
        wait_ticks(steps[i].ticks);
    }
}

/* --- Resident part -------------------------------------------------------- */

/**
 * Finds the resident part of an earlier call. It may have another version.
 *
 * @return its data, or NULL if the driver isn't resident
 */
static struct catch_data __far *find_resident(void)
{
    struct catch_data __far *data = MK_FP(FP_SEG(_dos_getvect(NMI)), 0);

    return _fmemcmp(data->signature, SIGNATURE, NAME_LENGTH) == 0 ? data : NULL;
}

/**
 * Returns the connection of a resident part to its engine.
 *
 * @param [in] data  the data of the resident part, it must have the version of this program
 * @return the connection
 */
static struct engine_link __far *find_link(const struct catch_data __far *data)
{
    /* Everything has the same offset in the resident part of the earlier call. */
    return MK_FP(FP_SEG(data), FP_OFF(&engine_link));
}

/**
 * Shows why the driver is off, and what to do.
 *
 * @param [in] link  the connection to the engine
 */
static void print_off(const struct engine_link __far *link)
{
    printf("%s, and SBEINIT plays the music. Load a\nsoundfont to use the driver again.\n",
           link->base ? "The driver has stopped after an error" : "No soundfont is loaded");
}

/**
 * Shows whether the driver works.
 *
 * @param [in] data  the data of the resident part
 */
static void print_summary(const struct catch_data __far *data)
{
    const struct engine_link __far *link = find_link(data);

    if (!link->ready)
    {
        print_off(link);
    }
    else
    {
        printf("The driver is ready for General MIDI on port %03X.\n", data->data_port);
    }
    if (!link->base)
    {
        return;
    }
    if (!phys_read(link->base, &header, sizeof(header)))
    {
        printf("Its memory can't be read.\n");
    }
    else if (header.notes)
    {
        printf("Notes so far: %lu, without a sound: %lu\n", header.notes, header.missing);
    }
    else if (link->ready)
    {
        printf("No music has arrived yet. Choose General MIDI and this port in your game.\n");
    }
    printf("A2MIDI /STATUS shows more.\n");
}

/**
 * Shows what the engine has done.
 *
 * @param [in] link  the connection to the engine
 */
static void print_engine(const struct engine_link __far *link)
{
    if (!link->base)
    {
        printf("Engine: no soundfont is loaded\n");
        return;
    }
    if (!phys_read(link->base, &header, sizeof(header)))
    {
        printf("Engine: can't read its memory\n");
        return;
    }
    printf("Engine: %lu bytes, %lu notes, %lu without a sound, longest call %lu us\n",
           header.bytes, header.notes, header.missing, header.longest * 125 / 6);
    printf("  Voices: %lu started, %u at the same time\n", header.voices, header.most);
    printf("  Stopped for new notes: %lu, still audible %lu, key still pressed %lu\n",
           header.stolen, header.stolen_loud, header.stolen_held);
    printf("  Voices of SBEINIT: %08lX %08lX, at the start %08lX %08lX\n", header.foreign[1],
           header.foreign[0], header.foreign_first[1], header.foreign_first[0]);
    printf("  Taken from us %lu, last one at %06lX, still running after a stop %lu\n",
           header.lost, header.position, header.restless);
    printf("  Sample pages: %lu, changed %u\n", header.page_count,
           pages_changed(FIRST_PAGE, (u16)header.page_count, link->base + header.samples));
}

/**
 * Shows everything that the driver has counted, to find errors.
 *
 * @param [in] data  the data of the resident part
 */
static void print_status(const struct catch_data __far *data)
{
    const struct pm_catch __far *pm      = MK_FP(FP_SEG(data), FP_OFF(&catch_pm));
    const struct engine_link __far *link = find_link(data);

    printf("MIDI port %03X, engine at %08lX, %s\n", data->data_port, link->base,
           link->ready ? "ready" : "OFF");
    if (link->fault != NO_FAULT)
    {
        printf("The engine has stopped: exception %u, %08lX %08lX %08lX %08lX\n", link->fault,
               link->info[0], link->info[1], link->info[2], link->info[3]);
    }
    print_engine(link);
    printf("  Calls: %lu, refused %lu\n", link->calls, link->refused);
    printf("Real mode: %u writes, %u reads\n", data->emm_writes, data->emm_reads);
    printf("Protected mode: %lu MIDI bytes, incomplete messages %lu\n", pm->midi_writes,
           pm->broken);
    printf("  Prepared %u, switches %lu, with another GDT %lu, renewed %lu\n", pm->installs,
           pm->entries, pm->changes, pm->renewed);
    printf("  NMIs %lu: MIDI %lu, SB %lu, AdLib %lu, DMA %lu, other %lu\n", pm->count,
           pm->device[DEVICE_MPU], pm->device[DEVICE_SB], pm->device[DEVICE_ADLIB],
           pm->device[DEVICE_DMA_MASTER] + pm->device[DEVICE_DMA_SLAVE],
           pm->device[DEVICE_PIC] + pm->other);
    printf("  Longest pause of the Sound Blaster: %lu MIDI bytes, at the end %lu\n",
           link->sb_pause, pm->midi_writes - link->sb_last);
}

/**
 * Connects the resident part to EMM386, the NMI and all interrupts that it needs.
 *
 * @param [in] card  the card
 * @return 1 if it worked, 0 if EMM386 doesn't pass on the MIDI port
 */
static int install(const struct card *card)
{
    catch_data.hcfg_port    = card->io + PORT_HCFG;
    catch_pm.catching       = 1;
    catch_pm.first_block    = catch_first_block();
    if (!install_trap())
    {
        return 0;
    }
    catch_data.old_nmi = (void __far *)_dos_getvect(NMI);
    _dos_setvect(NMI, nmi_handler);
    catch_data.old_int21 = (void __far *)_dos_getvect(DOS_INT);
    _dos_setvect(DOS_INT, int21_handler);
    catch_hook_interrupts();
    return 1;
}

/**
 * Sends a byte without a meaning to the MIDI port and checks whether the engine gets it.
 *
 * @param [in] port  the MIDI port
 * @return 1 if it does, otherwise 0
 */
static int engine_works(u16 port)
{
    outp(port, 0xFE);
    return phys_read(memory.physical, &header, sizeof(header)) && header.bytes == 1;
}

/**
 * Returns how much memory has to stay resident. The linker puts it before the code of this
 * file.
 *
 * @return the size in paragraphs, counted from the PSP
 */
static u16 resident_size(void)
{
    struct SREGS s;

    segread(&s);
    return s.cs - _psp + 1;
}

/* --- Main program --------------------------------------------------------- */

/**
 * Shows how to use the program.
 */
static void print_usage(void)
{
    printf("Plays MIDI music with a soundfont on the hardware voices of an Audigy 2. Needs\n"
           "EMM386. Run it after SBEINIT and A2CONF.\n\n"
           "Usage: A2MIDI soundfont.sf2 [/TEST] [/BOTH]\n"
           "       A2MIDI [/TEST] [/STATUS]\n\n"
           "The first call loads the soundfont and stays resident. After that, a call with\n"
           "another soundfont replaces it, and a call without one shows if the driver\n"
           "works. Restart the PC to remove it.\n\n"
           "  /TEST    play some notes\n"
           "  /STATUS  show everything that the driver has counted, to find errors\n"
           "  /BOTH    let SBEINIT play the music of protected-mode games, too\n"
           "  /HELP    show this text\n");
}

/**
 * Loads the driver, replaces its soundfont, or shows whether it works.
 *
 * @param [in] argc  the number of arguments, including the program name
 * @param [in] argv  the arguments
 * @return 0 if everything worked, 1 if not, 2 for a wrong argument
 */
int main(int argc, char **argv)
{
    struct catch_data __far *resident = find_resident();
    struct catch_data __far *data     = resident ? resident : &catch_data;
    struct engine_link __far *link    = find_link(data);
    const char *name = NULL;
    const char *error;
    struct sf2_file sf2;
    struct card card;
    FILE *engine;
    int test = 0, both = 0, status = 0, result = 0;
    int i;

    printf("A2MIDI 1.1 - soundfont MIDI for Audigy 2 cards\n" COPYRIGHT);
    for (i = 1; i < argc; i++)
    {
        if (stricmp(argv[i], "/TEST") == 0)
        {
            test = 1;
        }
        else if (stricmp(argv[i], "/BOTH") == 0)
        {
            both = 1;
        }
        else if (stricmp(argv[i], "/STATUS") == 0)
        {
            status = 1;
        }
        else if (stricmp(argv[i], "/HELP") == 0 || strcmp(argv[i], "/?") == 0)
        {
            print_usage();
            return 0;
        }
        else if (argv[i][0] == '/' || argv[i][0] == '-' || name)
        {
            print_usage();
            return 2;
        }
        else
        {
            name = argv[i];
        }
    }
    if (resident &&
        _fmemcmp(resident->signature, SIGNATURE, sizeof(resident->signature)) != 0)
    {
        printf("Error: another version of A2MIDI is loaded. Restart the PC first.\n");
        return 1;
    }
    if (!resident && !name)
    {
        if (test || status)
        {
            printf("Error: the driver isn't loaded.\n");
            return 1;
        }
        print_usage();
        return 2;
    }

    /* Also for a further call: phys_read() and phys_write() need physical addresses. */
    if (FP_SEG(&engine_link) >= 0xA000)
    {
        printf("Error: this doesn't work in upper memory. Load it without LH.\n");
        return 1;
    }
    if (!name)
    {
        if (both)
        {
            printf("Error: /BOTH needs a soundfont.\n");
            return 1;
        }
        if (card_find(&card) != CARD_OK || pages_open(&card) != NULL)
        {
            printf("Error: the card isn't ready any more.\n");
            return 1;
        }
        if (test)
        {
            play_test(resident->data_port);
        }
        if (status)
        {
            print_status(resident);
        }
        else
        {
            print_summary(resident);
        }
        return 0;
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
    engine = open_engine(argv[0]);
    if (!engine)
    {
        printf("Error: %s doesn't contain the engine.\n", argv[0]);
        return 1;
    }
    error = sf2_open(&sf2, name);
    if (error)
    {
        printf("Error: %s: %s.\n", name, error);
        fclose(engine);
        return 1;
    }

    if (!resident)
    {
        catch_data.data_port    = catch_midi_port();
        catch_data.command_port = catch_data.data_port + 1;
    }

    /* Ctrl+C must not end the program while the card uses its memory. */
    signal(SIGINT, SIG_IGN);
    error = load(&sf2, engine, &card, link, data->command_port);
    sf2_close(&sf2);
    fclose(engine);
    if (error)
    {
        printf("\nError: %s.\n", error);
        if (resident && link->ready)
        {
            printf("The driver still uses the old soundfont.\n");
        }
        else if (resident)
        {
            print_off(link);
        }
        return 1;
    }
    if (bad_ends)
    {
        printf("Warning: %u sounds don't end with silence and may hum.\n", bad_ends);
    }
    if (!resident && !install(&card))
    {
        printf("Error: EMM386 doesn't pass on the MIDI port. Is it loaded?\n");
        pages_map(FIRST_PAGE, MOST_PAGES, 0);
        free_memory(link);
        return 1;
    }
    link->both    = both;
    link->fault   = NO_FAULT;
    link->calls   = 0;
    link->refused = 0;
    link->ready   = 1;
    if (engine_works(data->data_port))
    {
        if (resident)
        {
            printf("The driver is ready with the new soundfont.\n");
        }
        else
        {
            printf("The driver is ready and uses %u KB of conventional memory.\n",
                   (resident_size() + 63) / 64);
        }
        printf("Choose General MIDI on port %03X in your games.\n", data->data_port);
    }
    else
    {
        printf("Warning: the test of the engine failed.\n");
        status = 1;
        result = 1;
    }
    if (test)
    {
        play_test(data->data_port);
    }
    if (status)
    {
        print_status(data);
    }
    fflush(stdout);
    signal(SIGINT, SIG_DFL);
    if (resident)
    {
        return result;
    }

    /* Nobody needs a copy of the environment. */
    _dos_freemem(*(u16 __far *)MK_FP(_psp, 0x2C));
    _dos_keep(result, resident_size());
    return result;
}
