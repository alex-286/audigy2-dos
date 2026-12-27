/**
 * The resident part of MIDCATCH and A2MIDI in catch.asm, and how to install it.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      catch.h
 */

#ifndef CATCH_H
#define CATCH_H

#include "../src/common.h"

#define CATCH_BYTES     16

/* Values of nmi_device: what the program accessed when the card caused the NMI */
enum
{
    DEVICE_MPU        = 0,
    DEVICE_SB         = 2,
    DEVICE_ADLIB      = 3,
    DEVICE_PIC        = 4,
    DEVICE_DMA_MASTER = 5,
    DEVICE_DMA_SLAVE  = 7,
    CATCH_DEVICES     = 8
};

/** The data of the resident part. Must match catch.asm. */
struct catch_data
{
    char       signature[8];
    u16        data_port;           /* table for EMM386: port, handler */
    u16        data_handler;
    u16        command_port;
    u16        command_handler;
    void __far *old_nmi;
    u16        hcfg_port;
    u16        emm_reads;           /* caught through EMM386 */
    u16        emm_writes;
    u16        emm_next;            /* where the next byte goes in emm_bytes */
    u8         emm_bytes[CATCH_BYTES];
    u16        nmi_count;           /* NMIs at the real-mode vector */
    u16        nmi_device[CATCH_DEVICES];
    u16        nmi_other;           /* not caused by a captured port */
    u16        nmi_next;            /* where the next byte goes in nmi_bytes */
    u8         nmi_bytes[CATCH_BYTES];
    u32        nmi_hcfg;            /* HCFG at the last NMI */
    void __far *old_int21;
    u16        dos_calls;
};

extern struct catch_data __far catch_data;

/** An interrupt that extenders pass on to real mode. */
struct hook
{
    u16 number;                     /* 0 marks the end of the table */
    u16 handler;                    /* offsets in the resident part */
    u16 old;
};

/** All these interrupts. In catch.asm. */
extern struct hook __far catch_hooks[];

/**
 * Handles an NMI: counts it and calls the previous handler. In catch.asm.
 */
extern void __interrupt __far nmi_handler(void);

/**
 * Handles DOS calls: calls scan_memory() and then the previous handler. In catch.asm.
 */
extern void __interrupt __far int21_handler(void);

/**
 * Asks EMM386 to pass accesses to the MIDI port to the resident part. In catch.asm.
 *
 * @return 1 if it worked, otherwise 0
 */
extern int __far install_trap(void);

/**
 * Finds the MIDI port in the BLASTER variable.
 *
 * @return the port address, 0x330 if the variable has none
 */
extern u16 catch_midi_port(void);

/**
 * Asks DOS for its first memory block.
 *
 * @return the segment of its header
 */
extern u16 catch_first_block(void);

/**
 * Connects arm_switch() in catch.asm to the interrupts that extenders pass on to real mode.
 */
extern void catch_hook_interrupts(void);

/* --- Only in A2MIDI ------------------------------------------------------- */

#define ENGINE_FAULTS   20
#define NO_FAULT        0xFFFF

#pragma pack(push, 1)

/** The connection between the resident part and the engine. Must match catch.asm. */
struct engine_link
{
    u16 ready;                      /* 1 if the engine may be called */
    u16 both;                       /* 1 if SBEINIT shall play the notes, too */
    u16 silence;
    u16 busy;
    u32 calls;
    u32 refused;                    /* calls that were not possible */
    u16 fault;                      /* the exception that the engine has caused, or NO_FAULT */
    u32 info[4];                    /* error code or address, and what follows on the stack */
    u32 base;                       /* physical address of the engine */
    u32 entry;                      /* the function in it, counted from there */
    u16 entry_selector;
    u32 stack;                      /* the end of its stack */
    u16 gdt_limit;
    u32 gdt_address;
    u16 idt_limit;
    u32 idt_address;
    u32 gdt[5][2];                  /* unused, code, data, this segment as code and as data */
    u32 idt[ENGINE_FAULTS][2];
    u32 sb_last;                    /* MIDI bytes until the last access to the Sound Blaster */
    u32 sb_pause;                   /* most MIDI bytes between two accesses to it */
    u16 handle;                     /* the block of extended memory, 0 if there is none */
    u16 is_later;                   /* 1 if an engine has already run */
    u32 foreign[2];                 /* the voices of SBEINIT that it knew, for the next one */
};

#pragma pack(pop)

extern struct engine_link __far engine_link;

/** The handlers for exceptions in the engine, offsets in the resident part. */
extern u16 __far engine_faults[ENGINE_FAULTS];

#endif
