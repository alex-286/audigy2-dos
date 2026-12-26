/**
 * Reads and writes memory at physical addresses, also above 1 MB.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      physmem.c
 */

#include "physmem.h"
#include <i86.h>
#include <string.h>

/* This file is also a part of the resident memory of A2MIDI, so it doesn't use the library. */

/**
 * Calls the BIOS.
 *
 * @param [in] function     0x8700
 * @param [in] words        the number of words to copy
 * @param [in] descriptors  what to copy
 * @return 0 if it worked
 */
extern u16 call_bios(u16 function, u16 words, const u8 __far *descriptors);
#pragma aux call_bios = \
    "int 15h"           \
    "sbb cx,cx"         \
    "or cl,ah"          \
    parm [ax] [cx] [es si] value [cx] modify [ax];

/**
 * Fills in a descriptor.
 *
 * @param [out] descriptor  the descriptor
 * @param [in]  address     the physical address
 */
static void set_descriptor(u16 *descriptor, u32 address)
{
    descriptor[0] = 0xFFFF;
    descriptor[1] = (u16)address;
    descriptor[2] = 0x9300 | (u8)(address >> 16);
    descriptor[3] = (u16)(address >> 16) & 0xFF00;
}

/**
 * Copies memory with the BIOS.
 *
 * @param [in] from  the physical address of the source
 * @param [in] to    the physical address of the target
 * @param [in] size  the number of bytes, must be even
 * @return 1 if it worked, otherwise 0
 */
static int copy(u32 from, u32 to, u16 size)
{
    static u16 descriptors[24];

    /* Descriptor 2 is the source and descriptor 3 the target. The BIOS uses the others. */
    memset(descriptors, 0, sizeof(descriptors));
    set_descriptor(&descriptors[8], from);
    set_descriptor(&descriptors[12], to);
    return call_bios(0x8700, size / 2, (const u8 __far *)descriptors) == 0;
}

/**
 * Returns the physical address of a variable in the data segment.
 *
 * @param [in] variable  the variable
 * @return its address
 */
static u32 address_of(const void *variable)
{
    const void __far *address = variable;

    return ((u32)FP_SEG(address) << 4) + FP_OFF(address);
}

int phys_read(u32 address, void *buffer, u16 size)
{
    return copy(address, address_of(buffer), size);
}

int phys_write(u32 address, const void *buffer, u16 size)
{
    return copy(address_of(buffer), address, size);
}
