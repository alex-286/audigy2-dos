/**
 * A2CONF - switches on the outputs of Audigy 2 cards under DOS.
 *
 * Contains the command line, the output setup, the status display and the
 * test tone. Runs after Creative's SBEINIT, which provides the Sound Blaster
 * emulation, and doesn't stay resident.
 *
 * Section numbers in comments refer to FACTS.md, which lists all hardware
 * facts with their sources.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      main.c
 */

#include "card.h"
#include "dsp.h"
#include "common.h"
#include <i86.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>

enum
{
    EXIT_OK    = 0,
    EXIT_CARD  = 1,
    EXIT_USAGE = 2
};

/* --- Output setup (sections 2 to 4, order from section 7) ----------------- */

#define HCFG_AUDIO_ON   0x00000001UL
#define GPIO_JACK_BITS  0x0044
#define GPIO_ANALOG_ON  0x0040

struct setting
{
    enum reg_kind kind;     /* kind of register */
    u16           reg;      /* port offset or register number */
    u32           keep;     /* bits that stay as they are */
    u32           set;      /* bits that are switched on */
};

/** Registers that switch on the outputs, in the order in which they are written. */
static const struct setting settings[] =
{
    /* kind  register    keep          set */
    { CHIP,   0x5E,       0x00000000UL, 0x00000F00UL },  /* S/PDIF from the DSP, 24 bit */
    { CHIP,   0x54,       0x00000000UL, 0x02109204UL },  /* S/PDIF status 0: 48 kHz PCM */
    { CHIP,   0x55,       0x00000000UL, 0x02109204UL },  /* S/PDIF status 1: the same */
    { CHIP,   0x56,       0x00000000UL, 0x02109204UL },  /* S/PDIF status 2: the same */
    { CHIP,   0x76,       0xFFFFF11FUL, 0x00000400UL },  /* S/PDIF 48 kHz, I2S 96 kHz */
    { P16V,   0x60,       0x00000000UL, 0x00000014UL },  /* outputs use the converters */
    { P16V,   0x63,       0x00000000UL, 0x30303030UL },  /* S/PDIF volume, low: 0 dB */
    { P16V,   0x64,       0x00000000UL, 0x30303030UL },  /* S/PDIF volume, high: 0 dB */
    { P16V,   0x65,       0x00000000UL, 0x30303030UL },  /* I2S volume, low: 0 dB */
    { P16V,   0x66,       0x00000000UL, 0x30303030UL },  /* I2S volume, high: 0 dB */
    { P16V,   0x6E,       0x00000000UL, 0xFF00FF00UL },  /* converters fed by the DSP */
    { P16V,   0x6F,       0x00000000UL, 0x000100FFUL },  /* all outputs on */
    { PORT32, PORT_HCFG2, 0xFFFFFFFFUL, 0x00000001UL },  /* P16V on */
    { PORT32, PORT_HCFG,  0xFFFFFFFFUL, 0x00000271UL }   /* audio and digital inputs on */
};

/**
 * Writes all #settings and then sets the analog/digital switch.
 *
 * @param [in] digital  0 switches the analog outputs on, any other value mutes them and
 *                      switches the shared jack to digital
 */
static void set_up_outputs(int digital)
{
    const struct setting *s;
    u32 gpio;

    for (s = settings; s < settings + ARRAY_SIZE(settings); s++)
    {
        reg_write(s->kind, s->reg, (reg_read(s->kind, s->reg) & s->keep) | s->set);
    }

    /* The analog switch must come last. */
    gpio = reg_read(PORT16, PORT_GPIO) & ~(u32)GPIO_JACK_BITS;
    reg_write(PORT16, PORT_GPIO, digital ? gpio : gpio | GPIO_ANALOG_ON);
}

/* --- Status --------------------------------------------------------------- */

/**
 * Shows the card's registers and its DSP program. Only reads from the card.
 */
static void print_status(void)
{
    static const struct
    {
        const char   *name;
        enum reg_kind kind;
        u16           reg;
    } shown[] =
    {
        { "HCFG",     PORT32, PORT_HCFG  },
        { "HCFG2",    PORT32, PORT_HCFG2 },
        { "GPIO",     PORT16, PORT_GPIO  },
        { "EHC",      CHIP,   0x76       },
        { "SPBYPASS", CHIP,   0x5E       },
        { "SPCS0",    CHIP,   0x54       },
        { "SPCS1",    CHIP,   0x55       },
        { "SPCS2",    CHIP,   0x56       },
        { "P16V 16",  P16V,   0x16       },
        { "P16V 40",  P16V,   0x40       },
        { "P16V 60",  P16V,   0x60       },
        { "P16V 63",  P16V,   0x63       },
        { "P16V 64",  P16V,   0x64       },
        { "P16V 65",  P16V,   0x65       },
        { "P16V 66",  P16V,   0x66       },
        { "P16V 6D",  P16V,   0x6D       },
        { "P16V 6E",  P16V,   0x6E       },
        { "P16V 6F",  P16V,   0x6F       },
        { "P16V 70",  P16V,   0x70       },
        { "P16V 71",  P16V,   0x71       }
    };
    int i;

    for (i = 0; i < ARRAY_SIZE(shown); i++)
    {
        printf("%-8s %08lX%s", shown[i].name, reg_read(shown[i].kind, shown[i].reg),
               i % 4 == 3 ? "\n" : "  ");
    }
    dsp_print();
}

/* --- Test tone ------------------------------------------------------------ */

#define TICKS_PER_TONE  55      /* 3 seconds, the BIOS counts 18.2 per second */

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
        /* This also works when the counter restarts at midnight. */
        if (*counter != last)
        {
            last = *counter;
            ticks--;
        }
    }
}

/**
 * Plays the test tone on the left, on the right and on both sides.
 *
 * Afterwards the last tone is still on, so the caller must load the normal DSP
 * program again. Ctrl+C is ignored from here on until the program ends.
 *
 * @param [in] features  the DSP_ flags to use in addition to the tone
 * @return 1 if all DSP programs were loaded correctly, otherwise 0
 */
static int play_test_tones(unsigned features)
{
    static const struct
    {
        const char *name;
        unsigned    tone;
    } steps[] =
    {
        { "left",  DSP_TONE_LEFT                  },
        { "right", DSP_TONE_RIGHT                 },
        { "both",  DSP_TONE_LEFT | DSP_TONE_RIGHT }
    };
    int i, good = 1;

    /* Ctrl+C would leave the tone on. */
    signal(SIGINT, SIG_IGN);
    for (i = 0; i < ARRAY_SIZE(steps); i++)
    {
        printf("Test tone: %s\n", steps[i].name);
        good &= dsp_load(features | steps[i].tone);
        wait_ticks(TICKS_PER_TONE);
    }
    return good;
}

/* --- Command line --------------------------------------------------------- */

enum
{
    OPT_STATUS  = 0x01,
    OPT_TEST    = 0x02,
    OPT_DIGITAL = 0x04,
    OPT_NOBOOST = 0x08,
    OPT_NOALIGN = 0x10,
    OPT_HELP    = 0x20
};

struct option
{
    const char *name;
    unsigned    flag;
    const char *help;
};

/** All command line options with their OPT_ flags and help texts. */
static const struct option options[] =
{
    { "STATUS",  OPT_STATUS,  "show the card's registers and DSP program. On its own,\n"
                              "            this changes nothing on the card" },
    { "TEST",    OPT_TEST,    "play a test tone: left, right, both" },
    { "DIGITAL", OPT_DIGITAL, "switch the shared jack to digital, analog is muted" },
    { "NOBOOST", OPT_NOBOOST, "leave out the +6 dB for the game sound" },
    { "NOALIGN", OPT_NOALIGN, "don't delay the right S/PDIF channel by one sample" },
    { "HELP",    OPT_HELP,    "show this text" }
};

/**
 * Shows how to use the program.
 */
static void print_help(void)
{
    int i;

    printf("Switches on the analog and S/PDIF outputs. Run it after SBEINIT.\n\n"
           "Usage: A2CONF [options]\n\n");
    for (i = 0; i < ARRAY_SIZE(options); i++)
    {
        printf("  /%-8s %s\n", options[i].name, options[i].help);
    }
    printf("\nOptions can be shortened as long as they stay unique, such as /S or /NOB.\n");
}

/**
 * Finds the option that a command line argument stands for. Options can be
 * shortened, and upper and lower case are the same.
 *
 * @param [in] arg  the argument, such as /STATUS or -s
 * @return its OPT_ flag, or 0 if the argument is unknown or fits several options
 */
static unsigned parse_option(const char *arg)
{
    unsigned flag = 0;
    size_t length;
    int i;

    if (*arg != '/' && *arg != '-')
    {
        return 0;
    }
    arg++;
    if (strcmp(arg, "?") == 0)
    {
        return OPT_HELP;
    }
    length = strlen(arg);
    if (length == 0)
    {
        return 0;
    }
    for (i = 0; i < ARRAY_SIZE(options); i++)
    {
        if (strnicmp(arg, options[i].name, length) == 0)
        {
            if (flag)
            {
                /* It fits more than one option. */
                return 0;
            }
            flag = options[i].flag;
        }
    }
    return flag;
}

/**
 * Finds the card and shows either its data or an error message.
 *
 * @return 1 if there is a usable card, otherwise 0
 */
static int find_and_show_card(void)
{
    struct card card;

    switch (card_find(&card))
    {
        case CARD_OK:
            printf("Audigy 2 at port %X, IRQ %u, subsystem %04X\n",
                   card.io, card.irq, card.subsystem);
            return 1;
        case CARD_UNSUPPORTED:
            printf("Error: the sound card isn't an Audigy 2. This program can't set it up.\n");
            break;
        case CARD_PORTS_OFF:
            printf("Error: the BIOS didn't enable the I/O ports of the Audigy 2.\n");
            break;
        default:
            printf("Error: no Audigy 2 found.\n");
            break;
    }
    return 0;
}

/**
 * Sets up the card as the command line options say.
 *
 * @param [in] argc  the number of arguments, including the program name
 * @param [in] argv  the arguments
 * @return EXIT_OK, EXIT_CARD (no usable card or the setup failed) or EXIT_USAGE
 */
int main(int argc, char **argv)
{
    unsigned chosen = 0, flag, features;
    int i, good;

    printf("A2CONF 1.0 - output setup for Audigy 2 cards\n");
    for (i = 1; i < argc; i++)
    {
        flag = parse_option(argv[i]);
        if (!flag)
        {
            printf("Unknown or ambiguous option: %s\n\n", argv[i]);
            print_help();
            return EXIT_USAGE;
        }
        chosen |= flag;
    }
    if (chosen & OPT_HELP)
    {
        print_help();
        return EXIT_OK;
    }
    if (!find_and_show_card())
    {
        return EXIT_CARD;
    }
    if (chosen == OPT_STATUS)
    {
        print_status();
        printf("Nothing was changed. Run A2CONF without /STATUS to set up the card.\n");
        return EXIT_OK;
    }

    if (!(reg_read(PORT32, PORT_HCFG) & HCFG_AUDIO_ON))
    {
        printf("Warning: the card isn't started yet. Run SBEINIT first, then A2CONF.\n");
    }

    features = (chosen & OPT_NOBOOST ? 0 : DSP_BOOST)
             | (chosen & OPT_NOALIGN ? 0 : DSP_ALIGN);
    good = dsp_load(features);
    set_up_outputs(chosen & OPT_DIGITAL);
    if (chosen & OPT_TEST)
    {
        good &= play_test_tones(features);
        good &= dsp_load(features);
    }
    if (chosen & OPT_STATUS)
    {
        print_status();
    }
    if (!good)
    {
        printf("Error: the DSP program didn't read back correctly.\n");
        return EXIT_CARD;
    }
    printf("Ready: S/PDIF on, analog %s, game sound %s.\n",
           chosen & OPT_DIGITAL ? "muted" : "on",
           chosen & OPT_NOBOOST ? "unchanged" : "+6 dB");
    return EXIT_OK;
}
