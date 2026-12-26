/**
 * MIDCATCH - tests whether a program can catch the MIDI port next to SBEINIT.
 *
 * CAPTURE.md explains the two ways to catch it. The first call stays resident. Every further
 * call shows what was caught since the call before and starts counting again. With /WATCH it
 * also looks for the interrupt tables of protected-mode games, and with /CATCH it puts its own
 * NMI handler in front of the one of SBEINIT there. Games have no MIDI music while it catches
 * their data through EMM386. Restart the PC to remove it.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      midcatch.c
 */

#include "catch.h"
#include "pmscan.h"
#include "../src/card.h"
#include "../src/common.h"
#include <dos.h>
#include <i86.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/**
 * Reads an 8 bit I/O port.
 *
 * @param [in] port  the port address
 * @return the value of the port
 */
extern u8 in8(u16 port);
#pragma aux in8 = "in al,dx" parm [dx] value [al] modify exact [al];

#define SIGNATURE       "MIDCATC9"
#define NMI             2
#define DOS_INT         0x21
#define BYTES           CATCH_BYTES

/**
 * Finds the resident part of an earlier call.
 *
 * @return its data, or NULL if MIDCATCH isn't resident
 */
static struct catch_data __far *find_resident(void)
{
    struct catch_data __far *data = MK_FP(FP_SEG(_dos_getvect(NMI)), 0);

    return _fmemcmp(data->signature, SIGNATURE, sizeof(data->signature)) == 0 ? data : NULL;
}

/**
 * Shows some bytes that were caught, the oldest one first.
 *
 * @param [in] name   which bytes, one word
 * @param [in] bytes  the ring buffer
 * @param [in] next   where the next byte would go
 */
static void print_bytes(const char *name, const u8 __far *bytes, u16 next)
{
    int i;

    printf("  %s MIDI bytes:", name);
    for (i = 0; i < BYTES; i++)
    {
        printf(" %02X", bytes[(next + i) % BYTES]);
    }
    printf("\n");
}

/**
 * Shows what was caught since the last call.
 *
 * @param [in] data  the data of the resident part
 */
static void print_counts(const struct catch_data __far *data)
{
    printf("Through EMM386: %u reads, %u writes\n", data->emm_reads, data->emm_writes);
    if (data->emm_writes)
    {
        print_bytes("Last", data->emm_bytes, data->emm_next);
    }
    printf("Through NMI: %u in total, last HCFG %08lX\n", data->nmi_count, data->nmi_hcfg);
    if (data->nmi_count)
    {
        printf("  MIDI %u, SB %u, AdLib %u, DMA %u, PIC %u, other %u\n",
               data->nmi_device[DEVICE_MPU], data->nmi_device[DEVICE_SB],
               data->nmi_device[DEVICE_ADLIB],
               data->nmi_device[DEVICE_DMA_MASTER] + data->nmi_device[DEVICE_DMA_SLAVE],
               data->nmi_device[DEVICE_PIC], data->nmi_other);
        print_bytes("Last", data->nmi_bytes, data->nmi_next);
    }
}

/**
 * Shows the interrupt tables for protected mode that were found.
 *
 * @param [in] data    the data of the resident part
 * @param [in] tables  its tables
 */
static void print_tables(const struct catch_data __far *data,
                         const struct pm_tables __far *tables)
{
    u16 i;
    int k;

    if (!data->old_int21)
    {
        printf("Protected mode: not watched\n");
        return;
    }
    printf("Protected mode: %u DOS calls, %u interrupt tables found\n", data->dos_calls,
           tables->idt_count);
    for (i = 0; i < tables->idt_count; i++)
    {
        const struct idt __far *idt = &tables->idt[i];

        printf("  %05lX", idt->address);
        for (k = 0; k < PM_GATES; k++)
        {
            const struct gate __far *gate = &idt->gate[k];

            printf(" | %d %04X:%04X%04X %04X", k, gate->selector, gate->offset_high,
                   gate->offset_low, gate->type);
        }
        printf("\n");
    }
}

/**
 * Shows where an entry of an interrupt table leads to.
 *
 * @param [in] handler  the handler of the entry
 */
static void print_handler(const struct handler __far *handler)
{
    /* Places in the task state. Many double words only use the lower half. */
    enum
    {
        LINK = 0,
        CR3  = 7,
        EIP,
        EFLAGS,
        ESP  = 14,
        CS   = 19,
        SS,
        DS,
        LDT  = 24
    };
    const u32 __far *tss = handler->tss;
    int is_task = (handler->gate.type & PM_TASK_MASK) == PM_TASK_GATE;

    printf("Entry %u: %s %04X at %08lX, descriptor %08lX %08lX, physical %08lX\n",
           handler->number, is_task ? "task" : "code", handler->gate.selector,
           descriptor_base(handler->descriptor), handler->descriptor[1], handler->descriptor[0],
           handler->physical);
    if (is_task && handler->physical)
    {
        printf("  link %04X CR3 %08lX EFL %08lX LDT %04X DS %04X SS %04X:%08lX\n",
               (u16)tss[LINK], tss[CR3], tss[EFLAGS], (u16)tss[LDT], (u16)tss[DS],
               (u16)tss[SS], tss[ESP]);
        printf("  CS %04X:%08lX, segment %08lX, descriptor %08lX %08lX\n", (u16)tss[CS],
               tss[EIP], descriptor_base(handler->cs_descriptor), handler->cs_descriptor[1],
               handler->cs_descriptor[0]);
    }
}

/**
 * Shows the handlers of the entries that look different from the others.
 *
 * @param [in] tables  the tables of the resident part
 */
static void print_handlers(const struct pm_tables __far *tables)
{
    u16 i;

    if (!tables->handler_count)
    {
        return;
    }
    if (tables->cr3)
    {
        printf("Game: CR3 %08lX, GDT %08lX limit %04X\n", tables->cr3, tables->gdt,
               tables->gdt_limit);
    }
    else
    {
        printf("Game: its tables were not found\n");
    }
    for (i = 0; i < tables->handler_count; i++)
    {
        print_handler(&tables->handler[i]);
    }
}

/**
 * Shows what our NMI handler has counted in protected mode.
 *
 * @param [in] pm  the data of the handler
 */
static void print_caught(const struct pm_catch __far *pm)
{
    if (!pm->code_selector)
    {
        return;
    }
    printf("Our handler: selector %04X, prepared %u, redirected %lu\n", pm->code_selector,
           pm->installs, pm->armed);
    printf("  Switches %lu, with another GDT %lu, renewed %lu\n", pm->entries, pm->changes,
           pm->renewed);
    printf("  NMIs %lu: MIDI %lu, SB %lu, AdLib %lu, DMA %lu, PIC %lu, other %lu\n",
           pm->count, pm->device[DEVICE_MPU], pm->device[DEVICE_SB], pm->device[DEVICE_ADLIB],
           pm->device[DEVICE_DMA_MASTER] + pm->device[DEVICE_DMA_SLAVE],
           pm->device[DEVICE_PIC], pm->other);
    if (pm->midi_writes)
    {
        printf("  MIDI bytes %lu, incomplete messages %lu, missing at the end %u\n",
               pm->midi_writes, pm->broken, pm->left);
        print_bytes("First", pm->first, 0);
        print_bytes("Last", pm->last, (u16)(pm->midi_writes % PM_BYTES));
    }
}

/**
 * Sets all counters to 0.
 *
 * @param [out] data    the data of the resident part
 * @param [out] tables  its tables
 * @param [out] pm      the data of its handler for protected mode
 */
static void clear_counts(struct catch_data __far *data, struct pm_tables __far *tables,
                         struct pm_catch __far *pm)
{
    _disable();
    data->emm_reads  = 0;
    data->emm_writes = 0;
    data->emm_next   = 0;
    data->nmi_count  = 0;
    data->nmi_other  = 0;
    data->nmi_next   = 0;
    data->nmi_hcfg   = 0;
    data->dos_calls  = 0;
    _fmemset(data->emm_bytes, 0, sizeof(data->emm_bytes));
    _fmemset(data->nmi_bytes, 0, sizeof(data->nmi_bytes));
    _fmemset(data->nmi_device, 0, sizeof(data->nmi_device));
    _fmemset(tables, 0, sizeof(*tables));
    _fmemset(&pm->ready, 0, sizeof(*pm) - offsetof(struct pm_catch, ready));
    _enable();
}

/**
 * Reads the status of the MIDI port a few times and shows who has caught it.
 *
 * @param [in] data  the data of the resident part, two of its counters are changed
 */
static void self_test(struct catch_data __far *data)
{
    enum
    {
        READS = 4
    };
    u8 status = 0;
    int i;

    data->emm_reads = 0;
    data->nmi_count = 0;
    for (i = 0; i < READS; i++)
    {
        status = in8(data->command_port);
    }
    printf("Self-test: %d reads of port %03X, EMM386 caught %u, NMI %u, status %02X\n",
           READS, data->command_port, data->emm_reads, data->nmi_count, status);
}

/**
 * Connects the resident part to the DOS calls.
 */
static void watch_dos(void)
{
    catch_data.old_int21 = (void __far *)_dos_getvect(DOS_INT);
    _dos_setvect(DOS_INT, int21_handler);
    printf("INT 21: watched%s\n", catch_pm.catching ? ", catching the NMI of games" : "");
}

/**
 * Prepares the resident part and connects it to EMM386 and the NMI.
 *
 * @param [in] card   the card
 * @param [in] watch  1 to look for interrupt tables of games
 */
static void install(const struct card *card, int watch)
{
    catch_data.data_port    = catch_midi_port();
    catch_data.command_port = catch_data.data_port + 1;
    catch_data.hcfg_port    = card->io + PORT_HCFG;
    catch_data.old_nmi      = (void __far *)_dos_getvect(NMI);
    _dos_setvect(NMI, nmi_handler);
    printf("NMI: caught, the previous handler was %Fp\n", catch_data.old_nmi);
    printf("EMM386: %s\n", install_trap() ? "passes on the MIDI port"
                                          : "doesn't pass on the MIDI port");
    if (watch)
    {
        watch_dos();
    }
    if (catch_pm.catching)
    {
        catch_hook_interrupts();
    }
}

/**
 * Installs the resident part, or shows what it has caught.
 *
 * @param [in] argc  the number of arguments, including the program name
 * @param [in] argv  the arguments, only /WATCH and /CATCH are known
 * @return 0 if everything worked, 1 if there is no usable card, 2 for a wrong argument
 */
int main(int argc, char *argv[])
{
    struct catch_data __far *data = find_resident();
    struct card card;
    int catching = argc == 2 && stricmp(argv[1], "/CATCH") == 0;
    int watch    = catching || (argc == 2 && stricmp(argv[1], "/WATCH") == 0);

    printf("MIDCATCH 0.9 - can the MIDI port be caught next to SBEINIT?\n" COPYRIGHT);
    if (argc > 1 && !watch)
    {
        printf("Usage: MIDCATCH [/WATCH | /CATCH]\n\n"
               "The first call stays resident, every further call shows what was caught since\n"
               "the call before. Restart the PC to remove it.\n\n"
               "For the first call:\n"
               "  /WATCH  look for the interrupt tables of protected-mode games\n"
               "  /CATCH  also put an own NMI handler in front of the one of SBEINIT\n");
        return 2;
    }
    if (data)
    {
        /* The tables have the same offset in the resident part of the earlier call. */
        struct pm_tables __far *tables = MK_FP(FP_SEG(data), FP_OFF(&catch_tables));
        struct pm_catch __far *pm      = MK_FP(FP_SEG(data), FP_OFF(&catch_pm));

        print_counts(data);
        print_tables(data, tables);
        print_handlers(tables);
        print_caught(pm);
        self_test(data);
        clear_counts(data, tables, pm);
        return 0;
    }
    if (card_find(&card) != CARD_OK)
    {
        printf("Error: no usable Audigy 2 found.\n");
        return 1;
    }
    catch_pm.catching    = catching;
    catch_pm.first_block = catch_first_block();
    install(&card, watch);
    self_test(&catch_data);
    clear_counts(&catch_data, &catch_tables, &catch_pm);
    printf("Resident. Play a game with MIDI music, then run MIDCATCH again.\n");
    fflush(stdout);

    /* DOS keeps the size of the program's memory in front of the PSP. */
    _dos_keep(0, *(u16 __far *)MK_FP(_psp - 1, 3));
    return 0;
}
