/**
 * Extended memory from HIMEM.SYS (XMS).
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      xms.c
 */

#include "xms.h"
#include <dos.h>
#include <i86.h>
#include <stddef.h>

/** The function of HIMEM.SYS that does everything. NULL until find_driver() was called. */
static void (__far *driver)(void);

/**
 * Calls HIMEM.SYS.
 *
 * @param [in] function  the function number in the upper byte
 * @param [in] argument  a size or a handle
 * @return AX in the lower and DX in the upper half
 */
extern u32 call_driver(u16 function, u16 argument);
#pragma aux call_driver = "call dword ptr driver" parm [ax] [dx] value [dx ax] modify [bx];

/**
 * Locks a block.
 *
 * @param [in] function  0x0C00
 * @param [in] handle    the handle of the block
 * @return its physical address, or 0 if it didn't work
 */
extern u32 call_lock(u16 function, u16 handle);
#pragma aux call_lock =       \
    "call dword ptr driver"   \
    "neg ax"                  \
    "sbb ax,ax"               \
    "and bx,ax"               \
    "and dx,ax"               \
    parm [ax] [dx] value [dx bx] modify [ax];

/** What to copy. A handle of 0 means that the offset is a far pointer. */
#pragma pack(push, 1)
struct move
{
    u32 size;
    u16 from_handle;
    u32 from_offset;
    u16 to_handle;
    u32 to_offset;
};
#pragma pack(pop)

/**
 * Copies memory.
 *
 * @param [in] function  0x0B00
 * @param [in] move      what to copy, in the data segment
 * @return 1 if it worked, otherwise 0
 */
extern u16 call_move(u16 function, const struct move *move);
#pragma aux call_move = "call dword ptr driver" parm [ax] [si] value [ax] modify [bx dx];

/**
 * Finds HIMEM.SYS.
 *
 * @return 1 if it is there, otherwise 0
 */
static int find_driver(void)
{
    union REGS r;
    struct SREGS s;

    if (driver)
    {
        return 1;
    }
    r.w.ax = 0x4300;
    int86(0x2F, &r, &r);
    if (r.h.al != 0x80)
    {
        return 0;
    }
    segread(&s);
    r.w.ax = 0x4310;
    int86x(0x2F, &r, &r, &s);
    driver = (void (__far *)(void))MK_FP(s.es, r.w.bx);
    return 1;
}

int xms_alloc(u16 kb, struct xms_block *block)
{
    u32 result;

    if (!find_driver())
    {
        return 0;
    }
    result = call_driver(0x0900, kb);
    if ((u16)result != 1)
    {
        return 0;
    }
    block->handle   = (u16)(result >> 16);
    block->physical = call_lock(0x0C00, block->handle);
    if (!block->physical)
    {
        call_driver(0x0A00, block->handle);
        return 0;
    }
    return 1;
}

void xms_release(const struct xms_block *block)
{
    /* The block can be from an earlier program. */
    if (!find_driver())
    {
        return;
    }
    call_driver(0x0D00, block->handle);     /* unlock */
    call_driver(0x0A00, block->handle);
}

int xms_write(const struct xms_block *block, u32 offset, const void *buffer, u16 size)
{
    static struct move move;

    move.size        = size;
    move.from_handle = 0;
    move.from_offset = (u32)(const void __far *)buffer;
    move.to_handle   = block->handle;
    move.to_offset   = offset;
    return call_move(0x0B00, &move) == 1;
}
