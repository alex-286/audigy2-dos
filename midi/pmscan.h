/**
 * Looks at the tables of a protected-mode game from real mode.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      pmscan.h
 */

#ifndef PMSCAN_H
#define PMSCAN_H

#include "../src/common.h"

#define PM_MAX_IDTS     4
#define PM_TSS_SIZE     26      /* double words */
#define PM_GATES        3
#define PM_BYTES        16
#define PM_TASK_GATE    0x0500  /* type of a gate */
#define PM_TASK_MASK    0x1F00
#define PM_TABLES_SIZE  544     /* of struct pm_tables, must match catch.asm */

/** An entry of an interrupt table for protected mode. */
struct gate
{
    u16 offset_low;
    u16 selector;
    u16 type;
    u16 offset_high;
};

/** An interrupt table (IDT) that was found in memory. */
struct idt
{
    u32         address;
    u32         found_at;               /* first of many normal entries in a row */
    struct gate gate[PM_GATES];         /* 0 to 2, where 1 is the debugger and 2 the NMI */
};

/** The handler of an entry that looks different from the others. */
struct handler
{
    u16         number;                 /* of the entry */
    struct gate gate;
    u32         descriptor[2];          /* of its selector, a code segment or a task */
    u32         physical;               /* address of the code or the task, 0 if unknown */
    u32         tss[PM_TSS_SIZE];       /* only for a task gate: the state of the task, */
    u32         cs_descriptor[2];       /* and its code segment */
};

/** What scan_memory() has found. catch.asm reserves the memory for it. */
struct pm_tables
{
    u16            idt_count;
    struct idt     idt[PM_MAX_IDTS];    /* different tables, or with different entries */
    u32            cr3;                 /* page directory of the game, 0 if it wasn't found */
    u32            gdt;                 /* linear address of its descriptor table */
    u16            gdt_limit;
    u16            handler_count;       /* handlers of the last table that has some */
    struct handler handler[PM_GATES];
};

/**
 * What the handlers for protected mode in catch.asm need and count. Must match
 * catch.asm.
 *
 * SBEINIT puts its NMI handler into the game at every switch to protected mode.
 * So ours has to follow at every switch, too: arm_switch() in catch.asm changes
 * the table for the switch, so that the game goes on in our code. It replaces the
 * NMI handler and jumps to where the game wanted to.
 *
 * The table stays changed, because a game can switch many times while a single
 * call of DOS or the BIOS runs, for example to play music in its timer interrupt.
 * Our selectors only exist in one GDT, but some extenders use another one at the
 * start and at the end. So the table also leads to our copy of the GDTR. If the
 * game wants another GDT, our code loads that one and undoes the changes.
 */
struct pm_catch
{
    char       tag[4];                  /* only for the tests */
    u32        old_offset;              /* the NMI handler of SBEINIT */
    u16        old_selector;
    u32        entry_offset;            /* where the game goes on after a switch */
    u16        entry_selector;
    u16        code_selector;           /* of the resident part, 0 if it was never used */
    u16        data_selector;           /* the same memory, but writable */
    u16        flat_selector;           /* all memory */
    u32        table;                   /* linear address of the table for the switch */
    u32        gate;                    /* linear address of the NMI entry */
    u32 __far *table_pointer;           /* the same table for real mode */
    u16 __far *gdtr;                    /* size and address of the GDT for the next switch */
    u32        gdtr_address;            /* linear address of it */
    u32        own_gdtr;                /* linear address of the next two, our copy of it */
    u16        gdt_limit;               /* the GDT that has our selectors */
    u32        gdt;
    u16        catching;                /* 1 if scan_memory() shall prepare games */
    u16        first_block;             /* segment of the first memory block of DOS */
    u16        ready;                   /* 1 if all of this is valid. Cleared with the counters: */
    u16        installs;
    u32        armed;                   /* times that the table was changed */
    u32        entries;                 /* switches that went through our code */
    u32        changes;                 /* switches with another GDT */
    u32        renewed;                 /* times that we replaced the handler of SBEINIT */
    u32        count;                   /* NMIs */
    u32        device[8];               /* what the game accessed, see HCFG */
    u32        other;                   /* not caused by a captured port */
    u32        midi_writes;
    u8         first[PM_BYTES];         /* the first and the last MIDI bytes */
    u8         last[PM_BYTES];
    u32        broken;                  /* MIDI messages that ended too early */
    u8         length;                  /* data bytes of the current message */
    u8         left;                    /* how many of them are still missing */
};

extern struct pm_catch __far catch_pm;

/**
 * Handles the NMI while a game runs in protected mode: counts it and jumps to
 * the handler of SBEINIT. In catch.asm.
 */
extern void __far pm_nmi_handler(void);

/**
 * Where a game goes on after a redirected switch to protected mode. In catch.asm.
 */
extern void __far pm_entry(void);

/** Doesn't compile if the size is wrong. */
typedef char pm_check_size[sizeof(struct pm_tables) == PM_TABLES_SIZE ? 1 : -1];

extern struct pm_tables __far catch_tables;

/**
 * Searches the memory below 640 KB for interrupt tables and writes them to
 * #catch_tables. Follows the entries 0 to 2 if they look different.
 * Only reads, unless catch_pm.catching is set.
 *
 * Runs inside of DOS calls, so it must not call DOS.
 */
extern void __far scan_memory(void);

/**
 * Returns the address in a segment descriptor.
 *
 * @param [in] descriptor  the two double words of the descriptor
 * @return the linear address of the segment
 */
extern u32 descriptor_base(const u32 __far *descriptor);

#endif
