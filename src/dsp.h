/**
 * The DSP program that mixes the sound and feeds the outputs.
 *
 * dsp_load() replaces the program, dsp_print() lists the one that is in the
 * DSP now.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      dsp.h
 */

#ifndef DSP_H
#define DSP_H

/* What the DSP program should do */
#define DSP_BOOST       0x01    /* game sound +6 dB */
#define DSP_ALIGN       0x02    /* send S/PDIF right one sample later */
#define DSP_TONE_LEFT   0x04    /* test tone on the left, no game sound */
#define DSP_TONE_RIGHT  0x08    /* test tone on the right, no game sound */
#define DSP_ANALOG_IN   0x10    /* add the analog inputs, see section 9 of FACTS.md */

#define FULL_VOLUME     100     /* percent, leaves the sound as it is */

struct dsp_setup
{
    unsigned features;  /* a combination of the DSP_ flags */
    int      volume;    /* volume of everything, 0 to FULL_VOLUME */
    int      cd_volume; /* volume of the digital CD input, 0 to FULL_VOLUME */
};

/**
 * Replaces the whole DSP program. The DSP is stopped meanwhile.
 *
 * @param [in] setup  what the program should do. With a DSP_TONE_ flag, the test
 *                    tone replaces the game sound and all inputs
 * @return 1 if the program reads back correctly, otherwise 0
 */
int dsp_load(const struct dsp_setup *setup);

/**
 * Lists the instructions that are in the DSP now, without the ones that do
 * nothing. Only reads from the card.
 */
void dsp_print(void);

#endif
