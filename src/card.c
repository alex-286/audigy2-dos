/**
 * Finding an Audigy 2 card with the PCI BIOS and accessing its registers.
 *
 * Needs a 386 or later: the card's 32 bit ports are accessed with 32 bit
 * instructions from a 16 bit program. Interrupts are off during index/data
 * accesses, because SBEINIT stays resident and may use the same ports.
 *
 * Section numbers in comments refer to FACTS.md.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      card.c
 */

#include "card.h"
#include "common.h"
#include <i86.h>

/* --- 16 and 32 bit port access -------------------------------------------- */

/**
 * Reads a 16 bit I/O port.
 *
 * @param [in] port  the port address
 * @return the value of the port
 */
extern u16 in16(u16 port);
#pragma aux in16 = "in ax,dx" parm [dx] value [ax] modify exact [ax];

/**
 * Writes a 16 bit I/O port.
 *
 * @param [in] port   the port address
 * @param [in] value  the new value
 */
extern void out16(u16 port, u16 value);
#pragma aux out16 = "out dx,ax" parm [dx] [ax] modify exact [];

/**
 * Reads a 32 bit I/O port in a single access.
 *
 * A 16 bit program passes a u32 in two registers: high word, low word.
 *
 * @param [in] port  the port address
 * @return the value of the port
 */
extern u32 in32(u16 port);
#pragma aux in32 =  \
    ".386"          \
    "in eax,dx"     \
    "mov edx,eax"   \
    "shr edx,16"    \
    parm [dx] value [dx ax] modify exact [ax dx];

/**
 * Writes a 32 bit I/O port in a single access.
 *
 * @param [in] port   the port address
 * @param [in] value  the new value
 */
extern void out32(u16 port, u32 value);
#pragma aux out32 = \
    ".386"          \
    "shl ecx,16"    \
    "mov cx,ax"     \
    "mov eax,ecx"   \
    "out dx,eax"    \
    parm [dx] [cx ax] modify exact [ax cx];

/* --- Registers (sections 2 to 4) ------------------------------------------ */

#define INDEX_CHIP      0x00
#define INDEX_P16V      0x20
#define DATA_OFFSET     4       /* the data port follows its index port */

/** I/O base address of the card in use, set by card_find(). */
static u16 io_base;

/**
 * Reads a register through an index port and the data port that follows it.
 *
 * SBEINIT stays resident and may use the same index port from an interrupt,
 * so interrupts are off between selecting a register and using it.
 *
 * @param [in] index_port  the address of the index port
 * @param [in] reg         the register number
 * @return the value of the register for channel 0
 */
static u32 indexed_read(u16 index_port, u16 reg)
{
    u32 value;

    _disable();
    out32(index_port, (u32)reg << 16);
    value = in32(index_port + DATA_OFFSET);
    _enable();
    return value;
}

/**
 * Writes a register through an index port and the data port that follows it.
 * Interrupts are off meanwhile, for the same reason as in indexed_read().
 *
 * @param [in] index_port  the address of the index port
 * @param [in] reg         the register number
 * @param [in] value       the new value of the register for channel 0
 */
static void indexed_write(u16 index_port, u16 reg, u32 value)
{
    _disable();
    out32(index_port, (u32)reg << 16);
    out32(index_port + DATA_OFFSET, value);
    _enable();
}

u32 reg_read(enum reg_kind kind, u16 reg)
{
    switch (kind)
    {
        case PORT16: return in16(io_base + reg);
        case PORT32: return in32(io_base + reg);
        case CHIP:   return indexed_read(io_base + INDEX_CHIP, reg);
        default:     return indexed_read(io_base + INDEX_P16V, reg);
    }
}

void reg_write(enum reg_kind kind, u16 reg, u32 value)
{
    switch (kind)
    {
        case PORT16: out16(io_base + reg, (u16)value);                break;
        case PORT32: out32(io_base + reg, value);                     break;
        case CHIP:   indexed_write(io_base + INDEX_CHIP, reg, value); break;
        default:     indexed_write(io_base + INDEX_P16V, reg, value); break;
    }
}

/* --- PCI (section 1) ------------------------------------------------------ */

#define VENDOR_CREATIVE     0x1102
#define DEVICE_EMU10K2      0x0004
#define REVISION_AUDIGY2    4
#define SUBSYSTEM_EMU1010   0x4001
#define SUBSYSTEM_EMU0404   0x4002

#define PCI_INTERRUPT       0x1A
#define PCI_FIND_DEVICE     0xB102
#define PCI_READ_BYTE       0xB108
#define PCI_READ_WORD       0xB109

#define CONFIG_COMMAND      0x04
#define CONFIG_REVISION     0x08
#define CONFIG_BASE_ADDRESS 0x10
#define CONFIG_SUBSYSTEM    0x2E
#define CONFIG_IRQ          0x3C

#define COMMAND_PORTS_ON    0x0001

/**
 * Looks for a card with the EMU10K2 chip, using the PCI BIOS.
 *
 * @param [in] index  which one of these cards, counted from 0
 * @return the PCI location (bus, device, function), or -1 if there is none
 */
static long pci_find(u16 index)
{
    union REGS r;

    r.w.ax = PCI_FIND_DEVICE;
    r.w.cx = DEVICE_EMU10K2;
    r.w.dx = VENDOR_CREATIVE;
    r.w.si = index;
    int86(PCI_INTERRUPT, &r, &r);
    /* A BIOS without PCI support sets the carry flag, but AH may be 0. */
    return !r.w.cflag && r.h.ah == 0 ? (long)r.w.bx : -1L;
}

/**
 * Reads from the PCI configuration of a card.
 *
 * @param [in] function  PCI_READ_BYTE or PCI_READ_WORD
 * @param [in] location  the PCI location that pci_find() returned
 * @param [in] offset    the offset in the configuration space
 * @return the byte or word that was read
 */
static u16 pci_config(u16 function, u16 location, u16 offset)
{
    union REGS r;

    r.w.ax = function;
    r.w.bx = location;
    r.w.di = offset;
    int86(PCI_INTERRUPT, &r, &r);
    return function == PCI_READ_BYTE ? r.h.cl : r.w.cx;
}

enum card_result card_find(struct card *card)
{
    enum card_result result = CARD_MISSING;
    long found;
    u16 index, location;

    for (index = 0; (found = pci_find(index)) >= 0; index++)
    {
        location = (u16)found;
        card->subsystem = pci_config(PCI_READ_WORD, location, CONFIG_SUBSYSTEM);
        if (pci_config(PCI_READ_BYTE, location, CONFIG_REVISION) != REVISION_AUDIGY2
            || card->subsystem == SUBSYSTEM_EMU1010
            || card->subsystem == SUBSYSTEM_EMU0404)
        {
            result = CARD_UNSUPPORTED;
            continue;
        }

        /* The two lowest bits of the base address are flags. */
        io_base = pci_config(PCI_READ_WORD, location, CONFIG_BASE_ADDRESS) & 0xFFFC;
        card->io  = io_base;
        card->irq = (u8)pci_config(PCI_READ_BYTE, location, CONFIG_IRQ);
        if (io_base == 0
            || !(pci_config(PCI_READ_WORD, location, CONFIG_COMMAND) & COMMAND_PORTS_ON))
        {
            return CARD_PORTS_OFF;
        }
        return CARD_OK;
    }
    return result;
}
