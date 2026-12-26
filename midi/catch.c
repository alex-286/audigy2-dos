/**
 * Installs the resident part in catch.asm.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      catch.c
 */

#include "catch.h"
#include <dos.h>
#include <i86.h>
#include <stdlib.h>

u16 catch_midi_port(void)
{
    const char *p = getenv("BLASTER");

    for (; p && *p; p++)
    {
        if ((*p == 'P' || *p == 'p') && strtoul(p + 1, NULL, 16) >= 0x300)
        {
            return (u16)strtoul(p + 1, NULL, 16);
        }
    }
    return 0x330;
}

u16 catch_first_block(void)
{
    union REGS r;
    struct SREGS s;

    segread(&s);
    r.h.ah = 0x52;
    int86x(0x21, &r, &r, &s);
    return *(u16 __far *)MK_FP(s.es, r.w.bx - 2);
}

void catch_hook_interrupts(void)
{
    const struct hook __far *hook = catch_hooks;

    for (; hook->number; hook++)
    {
        void __far *old = (void __far *)_dos_getvect(hook->number);

        if (old)
        {
            *(void __far * __far *)MK_FP(FP_SEG(catch_hooks), hook->old) = old;
            _dos_setvect(hook->number,
                         (void (__interrupt __far *)())MK_FP(FP_SEG(catch_hooks), hook->handler));
        }
    }
}
