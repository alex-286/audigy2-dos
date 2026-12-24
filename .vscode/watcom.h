/**
 * Makes the VS Code editor understand Open Watcom's language extensions.
 * Only the editor reads this file, the compiler never does.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      watcom.h
 */

#define __based(segment)
#define __far
#define __huge
#define __interrupt
#define __near
#define __watcall
#define _Packed

/* MK_FP() uses the :> operator, which the editor doesn't know. */
#include <i86.h>
#undef MK_FP
#define MK_FP(segment, offset) ((void *)(offset))
