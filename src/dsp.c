/**
 * The DSP program that mixes the sound and feeds the outputs.
 *
 * The program is first put together in memory. dsp_load() then writes all
 * 1024 instruction slots, so nothing of the previous program survives, and
 * reads them back to check them.
 *
 * Section numbers in comments refer to FACTS.md.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      dsp.c
 */

#include "dsp.h"
#include "card.h"
#include "common.h"
#include <stdio.h>

/* Registers (sections 3 and 5) */
#define REG_DSP_CONTROL     0x53
#define DSP_STOP            0x00020000UL
#define DSP_RUN             0UL

#define REG_GPR             0x400
#define REG_MICROCODE       0x600
#define SLOTS               1024

/* Opcodes: R = ... */
#define OP_MUL_ADD          0x0     /* A + X * Y */
#define OP_MUL_SUB          0x1     /* A - X * Y */
#define OP_SUM              0x6     /* A + X + Y */
#define OP_SKIP             0xF     /* only used to do nothing */

/* Operands. Each left address is followed by the one for the right side. */
#define IN_PCM              0x000
#define IN_MIDI             0x004
#define IN_CD               0x042
#define IN_ANALOG           0x04A   /* analog mix of the AC97 codec (section 9) */

#define OUT_SPDIF           0x060
#define OUT_HEADPHONE       0x064
#define OUT_DIGITAL_REAR    0x066
#define OUT_ANALOG          0x068
#define OUT_ANALOG_REAR     0x06E

#define ZERO                0x0C0   /* the constant 0 */
#define LARGEST             0x0CF   /* the constant 0x7FFFFFFF */

/* DSP registers in use, with their starting values */
enum
{
    MIX_LEFT,
    MIX_RIGHT,
    LATE_RIGHT,
    SINE,
    COSINE,
    TONE_STEP,
    PCM_PART,
    CD_PART,
    MIDI_PART,
    ANALOG_PART,
    GAIN_ALL,
    GAIN_CD,
    GPR_COUNT
};

#define GPR(n)              (REG_GPR + (n))

/* Levels are in 1/10000, so that two volumes in percent can be multiplied. */
#define FULL_LEVEL          (FULL_VOLUME * FULL_VOLUME)
#define GAIN_PER_LEVEL      214748UL    /* 0x7FFFFFFF / FULL_LEVEL */

/**
 * Starting values of the DSP registers in use, in the order of the enum above.
 * dsp_load() sets the gains.
 */
static const u32 gpr_start[GPR_COUNT] =
{
    0x00000000UL,   /* MIX_LEFT */
    0x00000000UL,   /* MIX_RIGHT */
    0x00000000UL,   /* LATE_RIGHT */
    0x00000000UL,   /* SINE */
    0x10000000UL,   /* COSINE: tone level, 1/8 of full scale */
    0x075F0A5CUL,   /* TONE_STEP: 440 Hz (section 6) */
    0x00000000UL,   /* PCM_PART */
    0x00000000UL,   /* CD_PART */
    0x00000000UL,   /* MIDI_PART */
    0x00000000UL,   /* ANALOG_PART */
    0x00000000UL,   /* GAIN_ALL */
    0x00000000UL    /* GAIN_CD */
};

struct instruction
{
    u16 op, r, a, x, y;     /* opcode, result and operands (section 5) */
};

/** The instruction for all slots that the program doesn't need. */
static const struct instruction do_nothing = { OP_SKIP, ZERO, ZERO, LARGEST, ZERO };

/**
 * The DSP program that is being put together, starting at slot 0. The longest one
 * has 23 instructions.
 */
static struct instruction program[24];

/** Number of instructions in #program. */
static int program_length;

/* --- Putting the program together ----------------------------------------- */

/**
 * Appends an instruction to #program. See the OP_ defines for what it calculates.
 *
 * @param [in] op  the opcode
 * @param [in] r   the address for the result
 * @param [in] a   the address of operand A
 * @param [in] x   the address of operand X
 * @param [in] y   the address of operand Y
 */
static void add(u16 op, u16 r, u16 a, u16 x, u16 y)
{
    struct instruction *next = &program[program_length++];

    next->op = op;
    next->r  = r;
    next->a  = a;
    next->x  = x;
    next->y  = y;
}

/**
 * Appends an instruction that copies a value.
 *
 * @param [in] to    the address to copy to
 * @param [in] from  the address to copy from
 */
static void add_copy(u16 to, u16 from)
{
    add(OP_SUM, to, from, ZERO, ZERO);
}

/**
 * Appends the instruction that makes a sound quieter. At full level, there is
 * nothing to do and nothing is appended.
 *
 * @param [in] from   the address of the sound
 * @param [in] to     the address for the quieter sound
 * @param [in] gain   the address of the gain that belongs to the level
 * @param [in] level  the level, 0 to FULL_LEVEL
 * @return the address where the sound is now: from at full level, otherwise to
 */
static u16 add_quieter(u16 from, u16 to, u16 gain, u16 level)
{
    if (level == FULL_LEVEL)
    {
        return from;
    }
    add(OP_MUL_ADD, to, ZERO, gain, from);
    return to;
}

/**
 * Appends the instructions that mix game sound, CD, MIDI and the analog inputs
 * into MIX_LEFT and MIX_RIGHT.
 *
 * The volume is applied before mixing, so a lower volume also prevents
 * distortion when the sum would be too loud.
 *
 * @param [in] features   DSP_BOOST makes the game sound 6 dB louder, DSP_ANALOG_IN adds the
 *                        analog inputs. Other flags are ignored
 * @param [in] all_level  the level of everything except the CD, 0 to FULL_LEVEL
 * @param [in] cd_level   the level of the digital CD input, 0 to FULL_LEVEL
 */
static void add_game_sound(unsigned features, u16 all_level, u16 cd_level)
{
    int side;

    for (side = 0; side < 2; side++)
    {
        u16 mix    = GPR(MIX_LEFT + side);
        u16 pcm    = add_quieter(IN_PCM + side, GPR(PCM_PART), GPR(GAIN_ALL), all_level);
        u16 cd     = add_quieter(IN_CD + side, GPR(CD_PART), GPR(GAIN_CD), cd_level);
        u16 midi   = add_quieter(IN_MIDI + side, GPR(MIDI_PART), GPR(GAIN_ALL), all_level);
        u16 analog = ZERO;

        if (features & DSP_ANALOG_IN)
        {
            analog = add_quieter(IN_ANALOG + side, GPR(ANALOG_PART), GPR(GAIN_ALL), all_level);
        }

        /* +6 dB: the game sound is added twice */
        add(OP_SUM, mix, cd, pcm, features & DSP_BOOST ? pcm : ZERO);
        add(OP_SUM, mix, mix, midi, analog);
    }
}

/**
 * Appends the instructions that generate a sine wave (section 6) and put it into
 * MIX_LEFT and MIX_RIGHT.
 *
 * @param [in] features  DSP_TONE_LEFT and DSP_TONE_RIGHT select the sides with the tone,
 *                       the other side is silent. Other flags are ignored
 * @param [in] level     the level of the tone, 0 to FULL_LEVEL
 */
static void add_test_tone(unsigned features, u16 level)
{
    u16 tone;

    add(OP_MUL_ADD, GPR(SINE),   GPR(SINE),   GPR(COSINE), GPR(TONE_STEP));
    add(OP_MUL_SUB, GPR(COSINE), GPR(COSINE), GPR(SINE),   GPR(TONE_STEP));
    tone = add_quieter(GPR(SINE), GPR(PCM_PART), GPR(GAIN_ALL), level);
    add_copy(GPR(MIX_LEFT),  features & DSP_TONE_LEFT  ? tone : ZERO);
    add_copy(GPR(MIX_RIGHT), features & DSP_TONE_RIGHT ? tone : ZERO);
}

/**
 * Appends the instructions that send MIX_LEFT and MIX_RIGHT to all outputs.
 *
 * @param [in] features  DSP_ALIGN sends the right S/PDIF channel one sample later,
 *                       other flags are ignored
 */
static void add_outputs(unsigned features)
{
    static const u16 outputs[] =
    {
        OUT_ANALOG, OUT_ANALOG_REAR, OUT_HEADPHONE, OUT_DIGITAL_REAR, OUT_SPDIF
    };
    int i;

    for (i = 0; i < ARRAY_SIZE(outputs); i++)
    {
        add_copy(outputs[i], GPR(MIX_LEFT));
        if (outputs[i] == OUT_SPDIF && (features & DSP_ALIGN))
        {
            /* Send the previous sample, then keep this one for next time. */
            add_copy(outputs[i] + 1, GPR(LATE_RIGHT));
            add_copy(GPR(LATE_RIGHT), GPR(MIX_RIGHT));
        }
        else
        {
            add_copy(outputs[i] + 1, GPR(MIX_RIGHT));
        }
    }
}

/* --- Transfer to and from the DSP ----------------------------------------- */

/**
 * Writes an instruction to the DSP. The DSP must be stopped.
 *
 * @param [in] slot  the slot number, 0 to 1023
 * @param [in] in    the instruction
 */
static void write_slot(u16 slot, const struct instruction *in)
{
    u16 reg = REG_MICROCODE + 2 * slot;

    /* The register with X and Y must be written first. */
    reg_write(CHIP, reg,     (u32)in->x << 12 | in->y);
    reg_write(CHIP, reg + 1, (u32)in->op << 24 | (u32)in->r << 12 | in->a);
}

/**
 * Reads an instruction from the DSP.
 *
 * @param [in]  slot  the slot number, 0 to 1023
 * @param [out] out   the instruction
 */
static void read_slot(u16 slot, struct instruction *out)
{
    u16 reg  = REG_MICROCODE + 2 * slot;
    u32 xy   = reg_read(CHIP, reg);
    u32 opra = reg_read(CHIP, reg + 1);

    out->op = (u16)(opra >> 24) & 0x00F;
    out->r  = (u16)(opra >> 12) & 0x7FF;
    out->a  = (u16)opra         & 0x7FF;
    out->x  = (u16)(xy   >> 12) & 0x7FF;
    out->y  = (u16)xy           & 0x7FF;
}

/**
 * Compares two instructions.
 *
 * @param [in] p  the first instruction
 * @param [in] q  the second instruction
 * @return 1 if they are the same, otherwise 0
 */
static int same(const struct instruction *p, const struct instruction *q)
{
    return p->op == q->op && p->r == q->r && p->a == q->a &&
           p->x == q->x && p->y == q->y;
}

/**
 * Tells what belongs into a slot of the DSP.
 *
 * @param [in] slot  the slot number, 0 to 1023
 * @return the instruction from #program, or #do_nothing after its end
 */
static const struct instruction *wanted(u16 slot)
{
    return slot < program_length ? &program[slot] : &do_nothing;
}

int dsp_load(const struct dsp_setup *setup)
{
    u16 all_level = setup->volume * FULL_VOLUME;
    u16 cd_level  = setup->volume * setup->cd_volume;
    struct instruction check;
    int good = 1;
    u16 i;

    program_length = 0;
    if (setup->features & (DSP_TONE_LEFT | DSP_TONE_RIGHT))
    {
        add_test_tone(setup->features, all_level);
    }
    else
    {
        add_game_sound(setup->features, all_level, cd_level);
    }
    add_outputs(setup->features);

    reg_write(CHIP, REG_DSP_CONTROL, DSP_STOP);
    for (i = 0; i < GPR_COUNT; i++)
    {
        reg_write(CHIP, GPR(i), gpr_start[i]);
    }
    reg_write(CHIP, GPR(GAIN_ALL), all_level * GAIN_PER_LEVEL);
    reg_write(CHIP, GPR(GAIN_CD),  cd_level * GAIN_PER_LEVEL);
    for (i = 0; i < SLOTS; i++)
    {
        write_slot(i, wanted(i));
    }
    for (i = 0; i < SLOTS; i++)
    {
        read_slot(i, &check);
        if (!same(&check, wanted(i)))
        {
            good = 0;
        }
    }
    reg_write(CHIP, REG_DSP_CONTROL, DSP_RUN);
    return good;
}

void dsp_print(void)
{
    enum
    {
        PER_LINE = 3,
        MOST     = 27   /* must fit on one screen */
    };
    struct instruction in;
    int used = 0;
    u16 slot;

    printf("DSP program (slot: opcode R A X Y):");
    for (slot = 0; slot < SLOTS; slot++)
    {
        read_slot(slot, &in);
        if (same(&in, &do_nothing))
        {
            continue;
        }
        if (used < MOST)
        {
            printf("%s%4u: %X %03X %03X %03X %03X", used % PER_LINE ? "  " : "\n",
                   slot, in.op, in.r, in.a, in.x, in.y);
        }
        used++;
    }
    printf("\n%d instructions in use%s\n", used, used > MOST ? ", not all shown" : "");
}
