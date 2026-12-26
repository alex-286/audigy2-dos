/**
 * Looks at the tables of a protected-mode game from real mode.
 *
 * A DOS extender has its own interrupt table (IDT) and descriptor table (GDT).
 * It switches to protected mode with the VCPI function DE0C and passes a
 * table to it. That table must be below 1 MB and leads to all others:
 *
 *   CR3 (4 bytes), address of GDTR (4), address of IDTR (4), LDTR (2), TR (2),
 *   EIP (4), CS (2)
 *
 * With DRIVER defined, this is a part of A2MIDI. Then it only does what is needed to
 * prepare games, and nothing for the output of MIDCATCH.
 *
 * GDTR and IDTR consist of the size of the table - 1 (2) and its address (4).
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      pmscan.c
 */

#include "pmscan.h"
#include "physmem.h"
#include <i86.h>
#include <string.h>

#define FIRST_ADDRESS   0x00500UL
#define LAST_ADDRESS    0x9F000UL
#define GATES           32          /* so many valid entries in a row are an IDT */
#define MAX_LIMIT       0x07FF      /* an IDT has 256 entries at most */
#define GATE_MASK       0x96FF      /* type of a gate: present, for interrupts or traps */
#define GATE_VALID      0x8600
#define NMI             2
#define PAGE_PRESENT    0x01
#define PAGE_LARGE      0x80
#define NOT_FOUND       0xFFFFFFFFUL
#define OWN_SEGMENTS    3
#define RESIDENT_SIZE   4096        /* not less than the segment of catch.asm */
#define FIRST_FREE      0x0100      /* selectors below belong to the extender */
#define MAX_BLOCKS      1000        /* of DOS memory, in case the chain is broken */
#define STABLE          4           /* checks without a change before we install */
#define TSS_CS          19          /* index of CS and LDTR in the state of a task */
#define TSS_LDT         24

/** The table that find_switch_table() has found, and the GDTR that belongs to it */
static u32 switch_table, switch_gdtr;

/**
 * Returns a pointer to an address below 1 MB.
 *
 * @param [in] address  the linear address
 * @return the pointer, its offset is less than 16
 */
static void __far *at(u32 address)
{
    return MK_FP((u16)(address >> 4), (u16)address & 15);
}

/**
 * Checks whether an entry of an interrupt table is a normal one.
 *
 * @param [in] gate  the entry
 * @return 1 if it is, otherwise 0
 */
static int is_normal(const struct gate __far *gate)
{
    return (gate->type & GATE_MASK) == GATE_VALID && gate->selector != 0;
}

/**
 * Checks whether an entry of an interrupt table leads to pm_nmi_handler().
 *
 * @param [in] gate  the entry
 * @return 1 if it does, otherwise 0
 */
static int is_ours(const struct gate __far *gate)
{
    return catch_pm.code_selector != 0 && gate->selector == catch_pm.code_selector &&
           gate->offset_low == FP_OFF(pm_nmi_handler) && gate->offset_high == 0;
}

/**
 * Checks whether there are as many normal entries in a row as in an interrupt table.
 *
 * @param [in] gate  the first entry
 * @return 1 if there are, otherwise 0
 */
static int is_idt(const struct gate __far *gate)
{
    int i;

    for (i = 0; i < GATES; i++, gate++)
    {
        if (!is_normal(gate))
        {
            return 0;
        }
    }
    return 1;
}

/**
 * Searches the memory below 640 KB for a double word.
 *
 * @param [in] value  the double word
 * @param [in] start  where to start
 * @return its address, or #NOT_FOUND
 */
static u32 find_dword(u32 value, u32 start)
{
    u32 address;

    for (address = start; address < LAST_ADDRESS; address += 0x8000)
    {
        const u8 __far *p = at(address);
        u32 rest          = LAST_ADDRESS - address;
        u16 count         = rest < 0x8000 ? (u16)rest : 0x8000;
        u16 i;

        for (i = 0; i < count; i++)
        {
            if (*(const u32 __far *)(p + i) == value)
            {
                return address + i;
            }
        }
    }
    return NOT_FOUND;
}

/**
 * Searches the size and address of an interrupt table, as the processor needs them.
 *
 * @param [in] idt    the address of the interrupt table
 * @param [in] start  where to start
 * @return where they are, or #NOT_FOUND
 */
static u32 find_idtr(u32 idt, u32 start)
{
    u32 base = find_dword(idt, start + 2);

    for (; base != NOT_FOUND; base = find_dword(idt, base + 1))
    {
        u16 limit = *(const u16 __far *)at(base - 2);

        if (limit >= GATES * sizeof(struct gate) - 1 && limit <= MAX_LIMIT && (limit & 7) == 7)
        {
            return base - 2;
        }
    }
    return NOT_FOUND;
}

/**
 * Searches the table that the extender passes to VCPI and copies CR3 and the
 * place of the GDT from it to #catch_tables.
 *
 * @param [in] idt  the address of the interrupt table
 * @return 1 if it was found, otherwise 0
 */
static int find_switch_table(u32 idt)
{
    u32 idtr = find_idtr(idt, FIRST_ADDRESS);

    catch_tables.cr3 = 0;
    for (; idtr != NOT_FOUND; idtr = find_idtr(idt, idtr + 1))
    {
        u32 entry = find_dword(idtr, FIRST_ADDRESS + 8);

        for (; entry != NOT_FOUND; entry = find_dword(idtr, entry + 1))
        {
            const u32 __far *table = at(entry - 8);
            const u8 __far *gdtr;
            u32 gdtr_address = table[1];

            if (table[0] < 0x1000 || table[1] < FIRST_ADDRESS || table[1] >= LAST_ADDRESS)
            {
                continue;
            }
            if (catch_pm.ready && gdtr_address == catch_pm.own_gdtr)
            {
                gdtr_address = catch_pm.gdtr_address;   /* arm_switch() has changed it */
            }
            gdtr = at(gdtr_address);
            catch_tables.gdt_limit = *(const u16 __far *)gdtr;
            catch_tables.gdt       = *(const u32 __far *)(gdtr + 2);
            if ((catch_tables.gdt_limit & 7) == 7 && catch_tables.gdt != 0)
            {
                catch_tables.cr3 = table[0];
                switch_table     = entry - 8;
                switch_gdtr      = gdtr_address;
                return 1;
            }
        }
    }
    return 0;
}

/**
 * Translates an address of the game with its page tables.
 *
 * @param [in] linear  the linear address
 * @return the physical address, or 0 if there is no memory
 */
static u32 to_physical(u32 linear)
{
    static u32 entry;

    if (!phys_read((catch_tables.cr3 & 0xFFFFF000UL) + (linear >> 22) * 4, &entry, 4) ||
        !(entry & PAGE_PRESENT))
    {
        return 0;
    }
    if (entry & PAGE_LARGE)
    {
        return (entry & 0xFFC00000UL) + (linear & 0x3FFFFFUL);
    }
    if (!phys_read((entry & 0xFFFFF000UL) + (linear >> 12 & 0x3FF) * 4, &entry, 4) ||
        !(entry & PAGE_PRESENT))
    {
        return 0;
    }
    return (entry & 0xFFFFF000UL) + (linear & 0xFFF);
}

#ifndef DRIVER
u32 descriptor_base(const u32 __far *descriptor)
{
    return descriptor[0] >> 16 | (descriptor[1] & 0xFF) << 16 | (descriptor[1] & 0xFF000000UL);
}
#endif

#ifndef DRIVER
/**
 * Reads a descriptor of the game.
 *
 * @param [in]  selector    its selector
 * @param [in]  ldt         the selector of the local table, used if bit 2 is set in #selector
 * @param [out] descriptor  the two double words of the descriptor
 * @return 1 if it worked, otherwise 0
 */
static int read_descriptor(u16 selector, u16 ldt, u32 __far *descriptor)
{
    static u32 buffer[2];
    u32 table = catch_tables.gdt;
    u32 physical;

    if (selector & 4)
    {
        if ((ldt & 4) || !read_descriptor(ldt, 0, descriptor))
        {
            return 0;
        }
        table = descriptor_base(descriptor);
    }
    else if ((selector | 7) > catch_tables.gdt_limit)
    {
        return 0;
    }
    physical = to_physical(table + (selector & 0xFFF8));
    if (!physical || !phys_read(physical, buffer, sizeof(buffer)))
    {
        return 0;
    }
    descriptor[0] = buffer[0];
    descriptor[1] = buffer[1];
    return 1;
}
#endif

#ifndef DRIVER
/**
 * Looks where an entry of an interrupt table leads to.
 *
 * @param [in,out] handler  the entry, gets the rest
 */
static void follow(struct handler __far *handler)
{
    static u32 tss[PM_TSS_SIZE];
    int is_task = (handler->gate.type & PM_TASK_MASK) == PM_TASK_GATE;
    u32 address;

    if (!read_descriptor(handler->gate.selector, 0, handler->descriptor))
    {
        return;
    }
    address = descriptor_base(handler->descriptor);
    if (!is_task)
    {
        address += (u32)handler->gate.offset_high << 16 | handler->gate.offset_low;
    }
    handler->physical = to_physical(address);
    if (is_task && handler->physical && phys_read(handler->physical, tss, sizeof(tss)))
    {
        _fmemcpy(handler->tss, tss, sizeof(tss));
        read_descriptor((u16)tss[TSS_CS], (u16)tss[TSS_LDT], handler->cs_descriptor);
    }
}
#endif

/**
 * Returns the address of the interrupt table that contains many normal entries.
 *
 * SBEINIT changes some of the first entries, so the table can start before the
 * first normal one.
 *
 * @param [in] found_at  the address of the first normal entry
 * @return the address of the table, or #found_at if it isn't clear
 */
static u32 find_start(u32 found_at)
{
    u32 before;
    u16 i;

    /* Perhaps the table was found before its first entries were changed. */
    for (i = 0; i < catch_tables.idt_count; i++)
    {
        before = found_at - catch_tables.idt[i].address;
        if (before <= PM_GATES * sizeof(struct gate))
        {
            return catch_tables.idt[i].address;
        }
    }

    /* Otherwise a copy of IDTR shows where it starts. */
    for (before = 0; before <= PM_GATES * sizeof(struct gate); before += sizeof(struct gate))
    {
        if (find_idtr(found_at - before, FIRST_ADDRESS) != NOT_FOUND)
        {
            return found_at - before;
        }
    }
    return found_at;
}

/**
 * Writes down an interrupt table, unless it is already known with the same entries.
 *
 * @param [in] found_at  the address of its first normal entry
 * @return the address of the table, or 0 if the list is full
 */
static u32 add_idt(u32 found_at)
{
    struct idt __far *idt = catch_tables.idt;
    const struct gate __far *gate;
#ifndef DRIVER
    int k, changed = 0;
#endif
    u16 i;

    for (i = 0; i < catch_tables.idt_count; i++, idt++)
    {
#ifdef DRIVER
        if (idt->found_at == found_at)
        {
            return idt->address;
        }
#else
        gate = at(idt->address);
        if (idt->found_at == found_at &&
            (is_ours(&gate[NMI]) || _fmemcmp(idt->gate, gate, sizeof(idt->gate)) == 0))
        {
            return idt->address;
        }
#endif
    }
    if (i == PM_MAX_IDTS)
    {
#ifdef DRIVER
        catch_tables.idt_count = 0;     /* the driver needs no list for the user */
        idt                    = catch_tables.idt;
#else
        return 0;
#endif
    }
    idt->found_at = found_at;
    idt->address  = find_start(found_at);
    gate          = at(idt->address);
    _fmemcpy(idt->gate, gate, sizeof(idt->gate));
    catch_tables.idt_count++;

#ifndef DRIVER
    for (k = 0; k < PM_GATES; k++)
    {
        /* Compare with the entry after them. */
        if (!is_normal(&gate[k]) || gate[k].selector != gate[PM_GATES].selector)
        {
            struct handler __far *handler;

            if (!changed)
            {
                changed = 1;
                _fmemset(catch_tables.handler, 0, sizeof(catch_tables.handler));
                catch_tables.handler_count = 0;
                find_switch_table(idt->address);
            }
            handler = &catch_tables.handler[catch_tables.handler_count++];
            handler->number = k;
            handler->gate   = gate[k];
            if (catch_tables.cr3)
            {
                follow(handler);
            }
        }
    }
#endif
    return idt->address;
}

/**
 * Searches free entries in a row in the descriptor table of the game, or the ones that we
 * have already used.
 *
 * @param [in]  own       what we want to write there
 * @param [out] physical  the physical address of the first one
 * @return the selector of the first one, or 0 if there are none
 */
static u16 find_free_descriptors(const u32 *own, u32 *physical)
{
    static u32 buffer[OWN_SEGMENTS * 2];
    u16 selector = (catch_tables.gdt_limit & 0xFFF8) - (OWN_SEGMENTS - 1) * 8;

    /* The table can be smaller than FIRST_FREE, so avoid unsigned underflow. */
    if (catch_tables.gdt_limit < FIRST_FREE + OWN_SEGMENTS * 8)
    {
        return 0;
    }
    for (; selector >= FIRST_FREE; selector -= 8)
    {
        u32 linear = catch_tables.gdt + selector;
        u16 i;

        if ((linear & 0xFFF) > 0x1000 - sizeof(buffer))
        {
            continue;       /* in two pages */
        }
        *physical = to_physical(linear);
        if (!*physical || !phys_read(*physical, buffer, sizeof(buffer)))
        {
            return 0;
        }
        for (i = 0; i < ARRAY_SIZE(buffer) && buffer[i] == 0; i++)
        {
        }
        if (i == ARRAY_SIZE(buffer) || memcmp(buffer, own, sizeof(buffer)) == 0)
        {
            return selector;
        }
    }
    return 0;
}

/**
 * Prepares a game for pm_entry() and pm_nmi_handler(). From then on, arm_switch()
 * in catch.asm does the rest.
 *
 * @param [in] idt  the address of the interrupt table
 */
static void install_handler(u32 idt)
{
    static u32 descriptors[OWN_SEGMENTS * 2];
    u32 base = (u32)FP_SEG(&catch_pm) << 4;
    u16 __far *table;
    u32 physical;
    u16 selector;

    /* call_engine in catch.asm needs the resident part at the same physical address. */
    if (!find_switch_table(idt) || to_physical(base) != base ||
        to_physical(base + RESIDENT_SIZE - 1) != base + RESIDENT_SIZE - 1)
    {
        return;
    }

    /* The resident part as 16 bit code and as data, and all memory as data */
    descriptors[0] = base << 16 | 0xFFFF;
    descriptors[1] = base >> 16 | 0x9B00;
    descriptors[2] = descriptors[0];
    descriptors[3] = base >> 16 | 0x9300;
    descriptors[4] = 0x0000FFFFUL;
    descriptors[5] = 0x00CF9300UL;
    selector = find_free_descriptors(descriptors, &physical);
    if (!selector || !phys_write(physical, descriptors, sizeof(descriptors)))
    {
        return;
    }

    table = at(switch_table);
    _disable();
    if (catch_pm.ready && table[10] == catch_pm.code_selector &&
        *(const u32 __far *)(table + 8) == FP_OFF(pm_entry))
    {
        /* It is still changed for another GDT. */
        *(u32 __far *)(table + 2) = catch_pm.gdtr_address;
        *(u32 __far *)(table + 8) = catch_pm.entry_offset;
        table[10]                 = catch_pm.entry_selector;
    }
    catch_pm.entry_offset   = *(const u32 __far *)(table + 8);
    catch_pm.entry_selector = table[10];
    catch_pm.code_selector  = selector;
    catch_pm.data_selector  = selector + 8;
    catch_pm.flat_selector  = selector + 16;
    catch_pm.table          = switch_table;
    catch_pm.table_pointer  = at(switch_table);
    catch_pm.gdtr           = at(switch_gdtr);
    catch_pm.gdtr_address   = switch_gdtr;
    catch_pm.own_gdtr       = base + FP_OFF(&catch_pm.gdt_limit);
    catch_pm.gdt            = catch_tables.gdt;
    catch_pm.gdt_limit      = catch_tables.gdt_limit;
    catch_pm.gate           = idt + NMI * sizeof(struct gate);
    catch_pm.ready          = 1;
    catch_pm.installs++;
    _enable();
}

/**
 * Checks whether memory belongs to a program. The tables of a game stay in
 * memory after its end, and nobody may write there any more.
 *
 * @param [in] address  the linear address
 * @return 1 if it belongs to a program, 0 if it is free or not known
 */
static int is_allocated(u32 address)
{
    u16 segment = (u16)(address >> 4);
    u16 block   = catch_pm.first_block;
    int i;

    /* Each block has a header: 'M' or 'Z' for the last one, owner (2 bytes), size (2 bytes) */
    for (i = 0; i < MAX_BLOCKS; i++)
    {
        const u8 __far *header = MK_FP(block, 0);
        u16 owner              = *(const u16 __far *)(header + 1);
        u16 size               = *(const u16 __far *)(header + 3);

        if (header[0] != 'M' && header[0] != 'Z')
        {
            return 0;
        }
        if (segment > block && segment - block <= size)
        {
            return owner != 0;
        }
        if (header[0] == 'Z')
        {
            return 0;
        }
        block += size + 1;
    }
    return 0;
}

/**
 * Checks whether a game is already prepared, with the GDT and the interrupt table that it
 * uses now.
 *
 * @param [in] idt  the address of its interrupt table
 * @return 1 if it is, otherwise 0
 */
static int is_prepared(u32 idt)
{
    return catch_pm.ready && catch_pm.gate == idt + NMI * sizeof(struct gate) &&
           catch_pm.gdtr[0] == catch_pm.gdt_limit &&
           *(const u32 __far *)(catch_pm.gdtr + 1) == catch_pm.gdt &&
           *(const u32 __far *)at(catch_pm.table_pointer[2] + 2) == idt;
}

/**
 * Prepares a game as soon as SBEINIT has installed its NMI handler and the entry
 * stays as it is.
 *
 * @param [in] idt  the address of the interrupt table
 */
static void catch_nmi(u32 idt)
{
    static struct gate last;
    static u32 last_idt;
    static u16 same;
    const struct gate __far *gate = (const struct gate __far *)at(idt) + NMI;

    if (is_ours(gate) || !is_allocated(idt) || is_prepared(idt))
    {
        return;
    }
    if (idt != last_idt || _fmemcmp(gate, &last, sizeof(last)) != 0)
    {
        last_idt = idt;
        last     = *gate;
        same     = 0;
        return;
    }
    /* Normal entries aren't from SBEINIT. Only interrupt gates can be used. */
    if (is_normal(gate) || (gate->type & (GATE_MASK & 0xFF00)) != GATE_VALID ||
        ++same < STABLE)
    {
        return;
    }
    same = 0;
    install_handler(idt);
}

void __far scan_memory(void)
{
    u16 segment = (u16)(FIRST_ADDRESS >> 4);

#ifdef DRIVER
    /* When a program starts or ends, catch.asm clears catch_pm.ready. */
    if (is_prepared(catch_pm.gate - NMI * sizeof(struct gate)))
    {
        return;
    }
#endif
    while (segment < (u16)(LAST_ADDRESS >> 4))
    {
        const struct gate __far *gate = MK_FP(segment, 0);
        u32 found_at = 0;
        u32 idt;

        /* An IDT may also start in the middle of a paragraph. */
        if (is_normal(gate) && is_idt(gate))
        {
            found_at = (u32)segment << 4;
        }
        else if (is_normal(gate + 1) && is_idt(gate + 1))
        {
            found_at = ((u32)segment << 4) + 8;
        }
        if (!found_at)
        {
            segment++;
            continue;
        }
        idt = add_idt(found_at);
        if (catch_pm.catching && idt)
        {
            catch_nmi(idt);
        }
        segment += 0x80;
    }
}
