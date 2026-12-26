/**
 * Reads and writes memory at physical addresses, also above 1 MB.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      physmem.h
 */

#ifndef PHYSMEM_H
#define PHYSMEM_H

#include "../src/common.h"

/**
 * Copies memory from a physical address. The BIOS does it, because the memory
 * can be anywhere.
 *
 * @param [in]  address  the physical address
 * @param [out] buffer   where to copy it, in the data segment
 * @param [in]  size     the number of bytes, must be even
 * @return 1 if it worked, otherwise 0
 */
int phys_read(u32 address, void *buffer, u16 size);

/**
 * Copies memory to a physical address.
 *
 * @param [in] address  the physical address
 * @param [in] buffer   what to copy, in the data segment
 * @param [in] size     the number of bytes, must be even
 * @return 1 if it worked, otherwise 0
 */
int phys_write(u32 address, const void *buffer, u16 size);

#endif
