/**
 * The page table of the card. It tells where the sample memory is in the memory of the PC.
 *
 * Section numbers in comments refer to VOICES.md.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      pages.c
 */

#include "pages.h"
#include "physmem.h"
#include "voice.h"
#include <stddef.h>

#define HCFG_LARGE_ADDRESS  0x00040000UL
#define PAGE_MASK           (PAGES - 1UL)
#define ENTRIES             128             /* that are read or written at once */

/** Physical address of the page table. */
static u32 table;

/** Entry for unused pages, without the page number in the lower bits. */
static u32 unused;

/** Part of the page table. */
static u32 entries[ENTRIES];

const char *pages_open(const struct card *card)
{
    if (reg_read(PORT32, PORT_HCFG) & HCFG_LARGE_ADDRESS)
    {
        return "unknown format of the page table";
    }
    voice_open(card->io, 0);
    table = voice_page_table();
    if (!table)
    {
        return "no page table, run SBEINIT first";
    }
    /* The last page is taken as an unused one. */
    if (!phys_read(table + (PAGES - 1) * 4UL, entries, 4))
    {
        return "can't read the page table";
    }
    unused = entries[0] & ~PAGE_MASK;
    voice_open(card->io, unused);
    return NULL;
}

u32 pages_unused(void)
{
    return unused;
}

int pages_free(u16 first, u16 count)
{
    u32 start = (u32)first * PAGE_SAMPLES;
    u32 end   = start + (u32)count * PAGE_SAMPLES;
    u16 i;

    if (count > PAGES || first > PAGES - count)
    {
        return 0;
    }
    for (i = 0; i < VOICES; i++)
    {
        if (voice_reads(i, start, end))
        {
            return 0;
        }
    }
    for (i = 0; i < count; i++)
    {
        if (i % ENTRIES == 0 && !phys_read(table + (first + i) * 4UL, entries, sizeof(entries)))
        {
            return 0;
        }
        if ((entries[i % ENTRIES] & ~PAGE_MASK) != unused)
        {
            return 0;
        }
    }
    return 1;
}

int pages_map(u16 first, u16 count, u32 physical)
{
    u16 done, i;

    for (done = 0; done < count; done += i)
    {
        for (i = 0; i < ENTRIES && done + i < count; i++)
        {
            u16 page  = first + done + i;
            u32 entry = physical ? (physical + (u32)(done + i) * 4096) << 1 : unused;

            entries[i] = entry | page;
        }
        if (!phys_write(table + (first + done) * 4UL, entries, i * 4))
        {
            return 0;
        }
    }
    return 1;
}

u16 pages_changed(u16 first, u16 count, u32 physical)
{
    u16 changed = 0;
    u16 i;

    for (i = 0; i < count; i++)
    {
        u16 page = first + i;

        if (i % ENTRIES == 0 && !phys_read(table + page * 4UL, entries, sizeof(entries)))
        {
            return count;
        }
        changed += entries[i % ENTRIES] != ((physical + (u32)i * 4096) << 1 | page);
    }
    return changed;
}
