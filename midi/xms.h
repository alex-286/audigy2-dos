/**
 * Extended memory from HIMEM.SYS (XMS).
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      xms.h
 */

#ifndef XMS_H
#define XMS_H

#include "../src/common.h"

/** A block of extended memory. */
struct xms_block
{
    u16 handle;
    u32 physical;   /* address of the first byte, the block doesn't move */
};

/**
 * Allocates a block and locks it, so that its physical address stays the same.
 *
 * @param [in]  kb     the size in KB
 * @param [out] block  the block, only valid if it worked
 * @return 1 if it worked, otherwise 0
 */
int xms_alloc(u16 kb, struct xms_block *block);

/**
 * Frees a block.
 *
 * @param [in] block  the block
 */
void xms_release(const struct xms_block *block);

/**
 * Copies data to a block.
 *
 * @param [in] block   the block
 * @param [in] offset  where to put it in the block
 * @param [in] buffer  what to copy, in the data segment
 * @param [in] size    the number of bytes, must be even
 * @return 1 if it worked, otherwise 0
 */
int xms_write(const struct xms_block *block, u32 offset, const void *buffer, u16 size);

#endif
