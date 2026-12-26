/**
 * MIDPROBE - shows how SBEINIT uses an Audigy 2 card for MIDI.
 *
 * Shows which I/O ports the card captures, where its sample memory is and which voices are
 * playing. With /NOTE it plays a note through the MIDI port and shows the voices it uses.
 * Without /NOTE it only reads.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      midprobe.c
 */

#include "physmem.h"
#include "../src/card.h"
#include "../src/common.h"
#include <dos.h>
#include <i86.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --- Port access and processor -------------------------------------------- */

/**
 * Reads an 8 bit I/O port.
 *
 * @param [in] port  the port address
 * @return the value of the port
 */
extern u8 in8(u16 port);
#pragma aux in8 = "in al,dx" parm [dx] value [al] modify exact [al];

/**
 * Writes an 8 bit I/O port.
 *
 * @param [in] port   the port address
 * @param [in] value  the new value
 */
extern void out8(u16 port, u8 value);
#pragma aux out8 = "out dx,al" parm [dx] [al] modify exact [];

/**
 * Reads a register of the card's index/data port pair in two 32 bit accesses.
 *
 * @param [in] port      the address of the index port, the data port is 4 higher
 * @param [in] index_hi  the register number
 * @param [in] index_lo  the voice number
 * @return the value of the register
 */
extern u32 in_indexed(u16 port, u16 index_hi, u16 index_lo);
#pragma aux in_indexed = \
    ".386"               \
    "shl eax,16"         \
    "mov ax,cx"          \
    "out dx,eax"         \
    "add dx,4"           \
    "in eax,dx"          \
    "mov edx,eax"        \
    "shr edx,16"         \
    parm [dx] [ax] [cx] value [dx ax] modify exact [ax dx];

/**
 * Reads the machine status word of the processor.
 *
 * @return the value, bit 0 is set if a memory manager runs DOS in V86 mode
 */
extern u16 machine_status(void);
#pragma aux machine_status = ".386" "smsw ax" value [ax] modify exact [ax];

/* --- Registers of the card ------------------------------------------------ */

#define PORT_IPR            0x08    /* pending events */
#define PORT_INTE           0x0C    /* port capture and interrupts */

#define INTE_SB             0x00800000UL
#define INTE_ADLIB          0x00400000UL
#define INTE_MPU            0x00200000UL
#define INTE_DMA            0x0C000000UL
#define INTE_PIC            0x03000000UL

#define HCFG_LARGE_ADDRESS  0x00040000UL

#define REG_PAGE_TABLE      0x40

#define VOICES              64

/* Registers that each voice has */
#define VOICE_PITCH         0x00
#define VOICE_SEND_AB       0x01
#define VOICE_VOLUME        0x02
#define VOICE_TARGET        0x03
#define VOICE_SEND_C_START  0x06
#define VOICE_SEND_D_END    0x07
#define VOICE_ADDRESS       0x08
#define VOICE_BUS_EH        0x7C
#define VOICE_SEND_EH       0x7D
#define VOICE_BUS_AD        0x7E

#define ADDRESS_MASK        0x00FFFFFFUL
#define ADDRESS_8BIT        0x01000000UL

/** The card, filled by card_find(). */
static struct card card;

/**
 * Reads a register of a voice. Interrupts are off meanwhile, because SBEINIT
 * may use the same ports.
 *
 * @param [in] reg    the register number
 * @param [in] voice  the voice number, 0 to 63
 * @return the value of the register
 */
static u32 voice_read(u16 reg, u16 voice)
{
    u32 value;

    _disable();
    value = in_indexed(card.io, reg, voice);
    _enable();
    return value;
}

/* --- DOS, memory manager and PCI ------------------------------------------ */

#define PCI_INTERRUPT       0x1A
#define PCI_FIND_DEVICE     0xB102
#define PCI_READ_WORD       0xB109
#define PCI_BASE_ADDRESS    0x10

#define SERR_ENABLED        0x0100  /* in the command register */
#define SERR_SIGNALED       0x4000  /* in the status register */

/**
 * Reads a word from the PCI configuration of the card.
 *
 * @param [in] offset  the offset in the configuration space
 * @return the word, or 0xFFFF if the card isn't found
 */
static u16 pci_word(u16 offset)
{
    union REGS r;
    u16 index, location;

    for (index = 0;; index++)
    {
        r.w.ax = PCI_FIND_DEVICE;
        r.w.cx = 0x0004;
        r.w.dx = 0x1102;
        r.w.si = index;
        int86(PCI_INTERRUPT, &r, &r);
        if (r.w.cflag || r.h.ah != 0)
        {
            return 0xFFFF;
        }
        location = r.w.bx;
        r.w.ax = PCI_READ_WORD;
        r.w.di = PCI_BASE_ADDRESS;
        int86(PCI_INTERRUPT, &r, &r);
        if ((r.w.cx & 0xFFFC) == card.io)
        {
            r.w.ax = PCI_READ_WORD;
            r.w.bx = location;
            r.w.di = offset;
            int86(PCI_INTERRUPT, &r, &r);
            return r.w.cx;
        }
    }
}

/**
 * Shows the memory manager and whether there is a DPMI host.
 */
static void print_memory_managers(void)
{
    char name[9] = "none";
    u8 version[2] = { 2, 0 };   /* 2 asks for the version */
    int handle, vcpi = 0;
    void __far *vector = _dos_getvect(0x67);
    union REGS r;

    if (FP_SEG(vector) != 0)
    {
        /* The device name is at offset 10 of the driver. */
        _fmemcpy(name, MK_FP(FP_SEG(vector), 10), 8);
        name[8] = '\0';
    }
    if (strncmp(name, "EMM", 3) != 0)
    {
        strcpy(name, "none");
    }
    else
    {
        r.w.ax = 0xDE00;
        int86(0x67, &r, &r);
        vcpi = r.h.ah == 0;
        if (_dos_open(name, 0, &handle) == 0)
        {
            r.w.ax = 0x4402;
            r.w.bx = handle;
            r.w.cx = sizeof(version);
            r.w.dx = (u16)version;
            int86(0x21, &r, &r);
            if (r.w.cflag)
            {
                version[0] = 0;
            }
            _dos_close(handle);
        }
    }
    printf("Memory manager %s", name);
    if (version[0] != 2)
    {
        printf(" version %u.%02u", version[0], version[1]);
    }
    r.w.ax = 0x1687;
    int86(0x2F, &r, &r);
    printf(", V86 mode %s, VCPI %s, DPMI host %s\n", machine_status() & 1 ? "yes" : "no",
           vcpi ? "yes" : "no", r.w.ax == 0 ? "yes" : "no");
}

/* --- Port capture --------------------------------------------------------- */

/**
 * Shows which ports the card captures and how it reports an access.
 */
static void print_capture(void)
{
    u32 inte    = reg_read(PORT32, PORT_INTE);
    u16 command = pci_word(0x04);
    u16 status  = pci_word(0x06);

    printf("INTE %08lX  IPR %08lX  HCFG %08lX  PCI %04X/%04X  port 61 %02X\n",
           inte, reg_read(PORT32, PORT_IPR), reg_read(PORT32, PORT_HCFG),
           command, status, in8(0x61));
    printf("Card captures: SB %03X %s, MPU %03X %s, AdLib %s, DMA %s, PIC %s\n",
           0x220 + (u16)(inte >> 30) * 0x20,       inte & INTE_SB    ? "ON" : "off",
           0x300 + (u16)(inte >> 28 & 3) * 0x10,   inte & INTE_MPU   ? "ON" : "off",
           inte & INTE_ADLIB ? "ON" : "off",       inte & INTE_DMA   ? "ON" : "off",
           inte & INTE_PIC   ? "ON" : "off");
    printf("SERR# (NMI) %s, signaled %s, NMI vector %Fp, IRQ %u vector %Fp\n",
           command & SERR_ENABLED ? "ON" : "off", status & SERR_SIGNALED ? "yes" : "no",
           _dos_getvect(2), card.irq,
           _dos_getvect(card.irq < 8 ? card.irq + 8 : card.irq + 0x68));
}

/* --- Sample memory -------------------------------------------------------- */

#define ENTRIES_PER_BLOCK   256

/** Part of the card's page table, filled by phys_read(). */
static u32 entries[ENTRIES_PER_BLOCK];

/**
 * Shows where the page table of the sample memory is and how much of it is in use.
 *
 * Unused pages all point to the same memory. The last entry is taken as an unused one.
 */
static void print_sample_memory(void)
{
    u32 table = reg_read(CHIP, REG_PAGE_TABLE) & 0xFFFFF000UL;
    int large = (reg_read(PORT32, PORT_HCFG) & HCFG_LARGE_ADDRESS) != 0;
    u16 pages = large ? 4096 : 8192;
    u32 silence;
    u16 page, used = 0, first = 0, last = 0, wrong = 0;

    printf("Sample memory: table %08lX, ", table);
    if (table == 0 ||
        !phys_read(table + (pages - ENTRIES_PER_BLOCK) * 4UL, entries, sizeof(entries)))
    {
        printf("can't be read\n");
        return;
    }
    silence = entries[ENTRIES_PER_BLOCK - 1] & ~(u32)(pages - 1);
    for (page = 0; page < pages; page++)
    {
        u32 entry;

        if (page % ENTRIES_PER_BLOCK == 0 &&
            !phys_read(table + page * 4UL, entries, sizeof(entries)))
        {
            printf("read error at page %u\n", page);
            return;
        }
        entry = entries[page % ENTRIES_PER_BLOCK];
        /* The low bits of each entry repeat its number. */
        wrong += (u16)(entry & (pages - 1)) != page;
        if ((entry & ~(u32)(pages - 1)) != silence)
        {
            first = used ? first : page;
            last  = page;
            used++;
        }
    }
    if (used == 0)
    {
        printf("all %u pages show the same 4 KB at %08lX, %u unclear\n",
               pages, large ? silence : silence >> 1, wrong);
        return;
    }
    printf("%u of %u pages used (%u-%u), %u unclear\n", used, pages, first, last, wrong);
}

/* --- Voices --------------------------------------------------------------- */

#define MOST_SHOWN  8       /* everything must fit on one screen */

/**
 * Finds out which voices are playing.
 *
 * @param [out] playing  one element for each voice, 1 if it is playing, otherwise 0
 * @return the number of voices that are playing
 */
static int find_playing(u8 playing[VOICES])
{
    u16 voice;
    int count = 0;

    for (voice = 0; voice < VOICES; voice++)
    {
        /* Pitch and volume are both in the upper half. */
        playing[voice] = voice_read(VOICE_PITCH, voice) >> 16 != 0 &&
                         (voice_read(VOICE_VOLUME, voice) >> 16 != 0 ||
                          voice_read(VOICE_TARGET, voice) >> 16 != 0);
        count += playing[voice];
    }
    return count;
}

/**
 * Shows the registers of the voices that are playing.
 *
 * @param [in] before  the voices that were already playing before the note, others are
 *                     marked with a star
 */
static void print_voices(const u8 before[VOICES])
{
    u8 playing[VOICES];
    int shown = 0, count = find_playing(playing);
    u16 voice;

    printf("%d voices are playing", count);
    if (count > MOST_SHOWN)
    {
        printf(", the first %d are", MOST_SHOWN);
    }
    printf("%s\n", count ? ":\n   ptch vol  addr   loop          bt "
                           "A     B     C     D     E-H lvl  E-H bus" : ".");
    for (voice = 0; voice < VOICES && shown < MOST_SHOWN; voice++)
    {
        u32 send_ab, start, end, address, bus;

        if (!playing[voice])
        {
            continue;
        }
        send_ab = voice_read(VOICE_SEND_AB, voice);
        start   = voice_read(VOICE_SEND_C_START, voice);
        end     = voice_read(VOICE_SEND_D_END, voice);
        address = voice_read(VOICE_ADDRESS, voice);
        bus     = voice_read(VOICE_BUS_AD, voice);
        printf("%2u%c%04X %04X %06lX %06lX-%06lX %2d %02X:%02X %02X:%02X %02X:%02X %02X:%02X"
               " %08lX %08lX\n",
               voice, before[voice] ? ' ' : '*',
               (u16)(voice_read(VOICE_PITCH, voice) >> 16),
               (u16)(voice_read(VOICE_TARGET, voice) >> 16),
               address & ADDRESS_MASK, start & ADDRESS_MASK, end & ADDRESS_MASK,
               address & ADDRESS_8BIT ? 8 : 16,
               (u16)bus         & 0x3F, (u16)(send_ab >> 8) & 0xFF,
               (u16)(bus >> 8)  & 0x3F, (u16)send_ab & 0xFF,
               (u16)(bus >> 16) & 0x3F, (u16)(start >> 24),
               (u16)(bus >> 24) & 0x3F, (u16)(end >> 24),
               voice_read(VOICE_SEND_EH, voice), voice_read(VOICE_BUS_EH, voice));
        shown++;
    }
}

/* --- MIDI port ------------------------------------------------------------ */

#define MPU_BUSY        0x40    /* can't take a byte now */
#define MPU_EMPTY       0x80    /* has no byte for us */
#define MPU_RESET       0xFF
#define MPU_UART        0x3F    /* passes all bytes on without changes */
#define MPU_TRIES       0xFFFF

/**
 * Finds the MIDI port in the BLASTER variable.
 *
 * @return the port address, 0x330 if the variable has none
 */
static u16 mpu_port(void)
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

/**
 * Sends a byte to the MIDI port.
 *
 * @param [in] mpu     the base address of the MIDI port
 * @param [in] offset  0 for MIDI data, 1 for a command
 * @param [in] value   the byte
 * @return 1 if the port took it, 0 if it stayed busy
 */
static int mpu_send(u16 mpu, u16 offset, u8 value)
{
    u16 tries;

    for (tries = 0; tries < MPU_TRIES; tries++)
    {
        u8 status = in8(mpu + 1);

        if (!(status & MPU_EMPTY))
        {
            in8(mpu);
        }
        if (!(status & MPU_BUSY))
        {
            out8(mpu + offset, value);
            return 1;
        }
    }
    return 0;
}

/**
 * Sends several bytes of MIDI data.
 *
 * @param [in] mpu     the base address of the MIDI port
 * @param [in] data    the bytes
 * @param [in] length  the number of bytes
 * @return 1 if the port took them, 0 if it stayed busy
 */
static int mpu_send_data(u16 mpu, const u8 *data, int length)
{
    while (length-- > 0)
    {
        if (!mpu_send(mpu, 0, *data++))
        {
            return 0;
        }
    }
    return 1;
}

/**
 * Waits, using the clock of the BIOS.
 *
 * @param [in] ticks  how long to wait, 18.2 ticks are one second
 */
static void wait_ticks(int ticks)
{
    volatile u32 __far *counter = (volatile u32 __far *)MK_FP(0x40, 0x6C);
    u32 last = *counter;

    while (ticks > 0)
    {
        if (*counter != last)
        {
            last = *counter;
            ticks--;
        }
    }
}

/**
 * Plays a note for about a second and shows the voices while it sounds.
 *
 * @param [in] mpu  the base address of the MIDI port
 * @return 1 if the MIDI port works, otherwise 0
 */
static int play_note(u16 mpu)
{
    /* Strings, because they don't fade away. C5, medium volume. */
    static const u8 note_on[]  = { 0xC0, 48, 0x90, 72, 100 };
    static const u8 note_off[] = { 0x80, 72, 64 };
    u8 before[VOICES];
    int good;

    find_playing(before);
    good = mpu_send(mpu, 1, MPU_RESET);
    wait_ticks(2);
    good = good && mpu_send(mpu, 1, MPU_UART);
    wait_ticks(2);
    good = good && mpu_send_data(mpu, note_on, sizeof(note_on));
    if (good)
    {
        wait_ticks(9);
        printf("While the note plays, ");
        print_voices(before);
        wait_ticks(9);
        good = mpu_send_data(mpu, note_off, sizeof(note_off));
        mpu_send(mpu, 1, MPU_RESET);
    }
    if (!good)
    {
        printf("The MIDI port %03X doesn't accept data.\n", mpu);
    }
    return good;
}

/* --- Main program --------------------------------------------------------- */

/**
 * Shows what the card is doing.
 *
 * @param [in] argc  the number of arguments, including the program name
 * @param [in] argv  the arguments, only /NOTE is known
 * @return 0 if everything worked, 1 if not, 2 for a wrong option
 */
int main(int argc, char **argv)
{
    static const u8 none[VOICES];
    const char *blaster = getenv("BLASTER");
    int note = argc == 2 && stricmp(argv[1], "/NOTE") == 0;
    u16 mpu = mpu_port();

    printf("MIDPROBE 0.2 - shows how SBEINIT uses an Audigy 2\n" COPYRIGHT);
    if (argc > 1 && !note)
    {
        printf("Run it after SBEINIT.\n\n"
               "Usage: MIDPROBE [/NOTE]\n\n"
               "  /NOTE  play a note through the MIDI port and show the voices it uses\n");
        return 2;
    }
    if (card_find(&card) != CARD_OK)
    {
        printf("Error: no usable Audigy 2 found.\n");
        return 1;
    }
    printf("Audigy 2 at port %X, DOS %u.%02u, BLASTER=%.23s\n",
           card.io, _osmajor, _osminor, blaster ? blaster : "(not set)");
    print_memory_managers();
    print_capture();
    print_sample_memory();
    printf("MIDI port %03X: status %02X\n", mpu, in8(mpu + 1));
    if (note)
    {
        return play_note(mpu) ? 0 : 1;
    }
    print_voices(none);
    return 0;
}
