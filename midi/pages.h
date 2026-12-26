/**
 * The page table of the card. It tells where the sample memory is in the memory of the PC.
 *
 * SBEINIT has set it up. All unused pages lead to the same 4 KB of silence.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      pages.h
 */

#ifndef PAGES_H
#define PAGES_H

#include "../src/card.h"
#include "../src/common.h"

/**
 * Finds the page table and prepares the access to the voices. Only reads.
 *
 * @param [in] card  the card, from card_find()
 * @return NULL, or what is wrong
 */
const char *pages_open(const struct card *card);

/**
 * Returns the entry for unused pages.
 *
 * @return the entry with page number 0
 */
u32 pages_unused(void);

/**
 * Checks whether a part of the sample memory is free: no page is mapped there, and no
 * voice plays from it.
 *
 * @param [in] first  the first page
 * @param [in] count  the number of pages
 * @return 1 if it is free, otherwise 0
 */
int pages_free(u16 first, u16 count);

/**
 * Lets the card see memory of the PC as sample memory.
 *
 * @param [in] first     the first page
 * @param [in] count     the number of pages
 * @param [in] physical  the physical address of the memory, or 0 to undo it
 * @return 1 if it worked, otherwise 0
 */
int pages_map(u16 first, u16 count, u32 physical);

/**
 * Counts the pages that don't lead to our memory any more.
 *
 * @param [in] first     the first page
 * @param [in] count     the number of pages
 * @param [in] physical  the physical address of the memory, as for pages_map()
 * @return the number of changed pages, or #count if the table can't be read
 */
u16 pages_changed(u16 first, u16 count, u32 physical);

#endif
