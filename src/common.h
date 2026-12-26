/**
 * Types and macros that all programs use.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      common.h
 */

#ifndef COMMON_H
#define COMMON_H

/* Unsigned integers with a fixed size. In a 16 bit program, int has 16 bits. */
typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned long  u32;

/** Every program shows this line below its title. */
#define COPYRIGHT "(c) 2026 Alexander Schmidt <alex-286@web.de>\n"

/**
 * Number of elements in an array. Doesn't work with pointers, and so not with
 * array parameters of a function either.
 *
 * @param [in] array  the array
 */
#define ARRAY_SIZE(array) (sizeof(array) / sizeof((array)[0]))

#endif
