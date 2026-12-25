/**
 * Finding an Audigy 2 card and accessing its registers.
 *
 * The card has several kinds of registers, some behind I/O ports and some
 * behind index/data port pairs. reg_read() and reg_write() hide the difference.
 *
 * Section numbers in comments refer to FACTS.md.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      card.h
 */

#ifndef CARD_H
#define CARD_H

#include "common.h"

struct card
{
    u16 io;         /* I/O base address */
    u16 subsystem;  /* PCI subsystem ID, tells the card model */
    u8  irq;        /* interrupt number */
};

enum card_result
{
    CARD_OK,            /* found an Audigy 2 */
    CARD_MISSING,       /* no card with this chip */
    CARD_UNSUPPORTED,   /* the chip is there, but it isn't an Audigy 2 */
    CARD_PORTS_OFF      /* the BIOS didn't enable the card's I/O ports */
};

/* The card has five kinds of registers (sections 2 to 4 and 9). */
enum reg_kind
{
    PORT16,     /* I/O port, 16 bits */
    PORT32,     /* I/O port, 32 bits */
    CHIP,       /* main chip, through an index and a data port */
    P16V,       /* P16V chip, through its own index and data port */
    AC97        /* AC97 codec, 16 bits, through its own index and data port */
};

/* I/O ports (section 2) */
#define PORT_HCFG   0x14    /* main chip configuration, 32 bits */
#define PORT_GPIO   0x18    /* input and output pins, 16 bits */
#define PORT_HCFG2  0x34    /* P16V configuration, 32 bits */

/**
 * Finds the first Audigy 2 and selects it for reg_read() and reg_write().
 *
 * Only reads the PCI configuration, the card itself isn't changed.
 *
 * @param [out] card  the card that was found, only valid with CARD_OK
 * @return CARD_OK, or the reason why there is no usable card
 */
enum card_result card_find(struct card *card);

/**
 * Reads a register of the card. card_find() must have returned CARD_OK before.
 *
 * @param [in] kind  the kind of register
 * @param [in] reg   port offset for PORT16 and PORT32, otherwise the register number
 * @return the value, for PORT16 and AC97 in the low 16 bits
 */
u32 reg_read(enum reg_kind kind, u16 reg);

/**
 * Writes a register of the card. card_find() must have returned CARD_OK before.
 * With AC97, waits until the codec has received the value.
 *
 * @param [in] kind   the kind of register
 * @param [in] reg    port offset for PORT16 and PORT32, otherwise the register number
 * @param [in] value  the new value, for PORT16 and AC97 only the low 16 bits are used
 */
void reg_write(enum reg_kind kind, u16 reg, u32 value);

#endif
