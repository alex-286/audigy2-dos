/**
 * Reads SF2 soundfonts.
 *
 * The tables of a large soundfont don't fit into the data segment, so only a small part of
 * each table is in memory.
 *
 * @copyright Copyright (c) 2026 Alexander Schmidt
 *            SPDX-License-Identifier: MIT
 * @file      sf2.c
 */

#include "sf2.h"
#include <stddef.h>
#include <string.h>

#define ALL_VALUES      0x7F00  /* a range from 0 to 127 */
#define NO_TIME         (-12000)
#define COMPRESSED      3       /* main version of soundfonts with compressed samples (SF3) */
#define ROM_SAMPLE      0x8000  /* type of samples in the ROM of a card */
#define LONGEST_RECORD  46
#define WINDOW_SIZE     512

/** A chunk of the file: name and size */
struct chunk
{
    char name[4];
    u32  size;
};

/** The names of the tables and the sizes of their records, in the order of sf2_table */
static const struct
{
    char name[5];
    u8   size;
} sf2_names[SF2_TABLES] =
{
    { "phdr", 38 }, { "pbag", 4 }, { "pgen", 4 }, { "inst", 22 }, { "ibag", 4 }, { "igen", 4 },
    { "shdr", 46 }
};

/** The record that read_record() has read last. */
static u8 record[LONGEST_RECORD];

/** A part of each table, so that not every record needs an access to the file. */
static struct
{
    u16 first;              /* number of the first record in #data */
    u16 count;              /* of records, 0 if there are none */
    u8  data[WINDOW_SIZE];
} windows[SF2_TABLES];

/**
 * Reads from the file.
 *
 * @param [in]  sf2       the soundfont
 * @param [in]  position  the position in the file
 * @param [out] buffer    the data
 * @param [in]  size      the number of bytes
 * @return 1 if it worked, otherwise 0
 */
static int read_at(struct sf2_file *sf2, u32 position, void *buffer, u16 size)
{
    return fseek(sf2->file, position, SEEK_SET) == 0 && fread(buffer, 1, size, sf2->file) == size;
}

/**
 * Reads a record of a table to #record.
 *
 * @param [in] sf2     the soundfont
 * @param [in] table   the table
 * @param [in] number  the number of the record
 * @return 1 if it worked, otherwise 0
 */
static int read_record(struct sf2_file *sf2, enum sf2_table table, u16 number)
{
    u8 size  = sf2_names[table].size;
    u16 rest = sf2->count[table] - number;

    if (number >= sf2->count[table])
    {
        return 0;
    }
    if (number < windows[table].first || number - windows[table].first >= windows[table].count)
    {
        u16 count = rest < WINDOW_SIZE / size ? rest : WINDOW_SIZE / size;

        windows[table].count = 0;
        if (!read_at(sf2, sf2->position[table] + (u32)number * size, windows[table].data,
                     count * size))
        {
            return 0;
        }
        windows[table].first = number;
        windows[table].count = count;
    }
    memcpy(record, &windows[table].data[(number - windows[table].first) * size], size);
    return 1;
}

/**
 * Returns a 16 bit number from #record.
 *
 * @param [in] offset  its position
 * @return the number
 */
static u16 word_at(int offset)
{
    return *(const u16 *)&record[offset];
}

/**
 * Returns a 32 bit number from #record.
 *
 * @param [in] offset  its position
 * @return the number
 */
static u32 dword_at(int offset)
{
    return *(const u32 *)&record[offset];
}

/**
 * Finds the tables and the samples in the file.
 *
 * @param [in,out] sf2   the soundfont
 * @param [in]     end   the size of the file
 * @return NULL, or what is wrong
 */
static const char *find_chunks(struct sf2_file *sf2, u32 end)
{
    struct chunk chunk;
    char type[4];
    u32 position = 12;
    u16 version;
    int i;

    if (!read_at(sf2, 0, &chunk, sizeof(chunk)) || memcmp(chunk.name, "RIFF", 4) != 0 ||
        !read_at(sf2, 8, type, 4) || memcmp(type, "sfbk", 4) != 0)
    {
        return "this isn't an SF2 soundfont";
    }
    while (position + sizeof(chunk) <= end)
    {
        if (!read_at(sf2, position, &chunk, sizeof(chunk)))
        {
            return "can't read the file";
        }
        position += sizeof(chunk);
        if (memcmp(chunk.name, "LIST", 4) == 0)
        {
            position += 4;      /* go on with the chunks in the list */
            continue;
        }
        if (chunk.size > end - position)
        {
            return "the file is incomplete";
        }
        if (memcmp(chunk.name, "ifil", 4) == 0 &&
            read_at(sf2, position, &version, sizeof(version)) && version >= COMPRESSED)
        {
            return "compressed soundfonts (SF3) don't work";
        }
        if (memcmp(chunk.name, "smpl", 4) == 0)
        {
            sf2->data      = position;
            sf2->data_size = chunk.size / 2;
        }
        for (i = 0; i < SF2_TABLES; i++)
        {
            if (memcmp(chunk.name, sf2_names[i].name, 4) == 0)
            {
                u32 count = chunk.size / sf2_names[i].size;

                if (count > 0xFFFFUL)
                {
                    return "the soundfont has too many zones";
                }
                sf2->position[i] = position;
                sf2->count[i]    = (u16)count;
            }
        }
        position += chunk.size + (chunk.size & 1);
    }
    for (i = 0; i < SF2_TABLES; i++)
    {
        if (sf2->count[i] < 2)
        {
            return "a table is missing";
        }
    }
    return sf2->data ? NULL : "the samples are missing";
}

const char *sf2_open(struct sf2_file *sf2, const char *name)
{
    const char *error = "can't read the file";
    long size;

    memset(sf2, 0, sizeof(*sf2));
    memset(windows, 0, sizeof(windows));
    sf2->file = fopen(name, "rb");
    if (!sf2->file)
    {
        return "can't open the file";
    }
    if (fseek(sf2->file, 0, SEEK_END) == 0 && (size = ftell(sf2->file)) >= 0)
    {
        error = find_chunks(sf2, size);
    }
    if (error)
    {
        sf2_close(sf2);
    }
    return error;
}

void sf2_close(struct sf2_file *sf2)
{
    fclose(sf2->file);
}

int sf2_find_preset(struct sf2_file *sf2, u16 bank, u16 program, char *name)
{
    int i, k;

    /* The last preset only marks the end. */
    for (i = 0; i < sf2->count[SF2_PRESETS] - 1; i++)
    {
        if (!read_record(sf2, SF2_PRESETS, i))
        {
            return -1;
        }
        if (word_at(20) == program && word_at(22) == bank)
        {
            /* Control characters would disturb the screen. */
            for (k = 0; k < 20 && record[k]; k++)
            {
                name[k] = record[k] >= ' ' && record[k] <= '~' ? record[k] : '?';
            }
            name[k] = '\0';
            return i;
        }
    }
    return -1;
}

int sf2_read_preset(struct sf2_file *sf2, int preset, u16 *bank, u16 *program)
{
    /* The last preset only marks the end. */
    if (preset >= sf2->count[SF2_PRESETS] - 1 || !read_record(sf2, SF2_PRESETS, preset))
    {
        return 0;
    }
    *program = word_at(20);
    *bank    = word_at(22);
    return 1;
}

/**
 * Sets all settings to the values that the specification gives them.
 *
 * @param [out] value  the settings
 */
static void set_defaults(s16 value[SF2_SETTINGS])
{
    static const u8 times[] =
    {
        SF2_LFO1_DELAY, SF2_LFO2_DELAY, SF2_MOD_DELAY, SF2_MOD_ATTACK, SF2_MOD_HOLD,
        SF2_MOD_DECAY, SF2_MOD_RELEASE, SF2_VOLUME_DELAY, SF2_VOLUME_ATTACK, SF2_VOLUME_HOLD,
        SF2_VOLUME_DECAY, SF2_VOLUME_RELEASE
    };
    int i;

    memset(value, 0, SF2_SETTINGS * sizeof(value[0]));
    for (i = 0; i < ARRAY_SIZE(times); i++)
    {
        value[times[i]] = NO_TIME;
    }
    value[SF2_CUTOFF]         = 13500;
    value[SF2_KEY]            = -1;
    value[SF2_VELOCITY]       = -1;
    value[SF2_SCALE_TUNING]   = 100;
    value[SF2_ROOT_KEY]       = -1;
    value[SF2_KEY_RANGE]      = ALL_VALUES;
    value[SF2_VELOCITY_RANGE] = ALL_VALUES;
}

/**
 * Checks whether a preset adds a setting to the one of its instruments. The others only
 * exist in instruments.
 *
 * @param [in] setting  the number of the setting
 * @return 1 if it does, otherwise 0
 */
static int is_added(int setting)
{
    switch (setting)
    {
        case SF2_START_OFFSET:
        case SF2_END_OFFSET:
        case SF2_LOOP_START_OFFSET:
        case SF2_LOOP_END_OFFSET:
        case SF2_START_COARSE:
        case SF2_END_COARSE:
        case SF2_LOOP_START_COARSE:
        case SF2_LOOP_END_COARSE:
        case SF2_INSTRUMENT:
        case SF2_KEY_RANGE:
        case SF2_VELOCITY_RANGE:
        case SF2_KEY:
        case SF2_VELOCITY:
        case SF2_SAMPLE:
        case SF2_SAMPLE_MODE:
        case SF2_EXCLUSIVE:
        case SF2_ROOT_KEY:
            return 0;
        default:
            return 1;
    }
}

/**
 * Reads the settings of a zone. All others stay as they are.
 *
 * @param [in]     sf2     the soundfont
 * @param [in]     zones   the table of the zone
 * @param [in]     number  the number of the zone
 * @param [in]     last    the setting that ends a zone: the instrument or the sample
 * @param [in,out] value   the settings
 * @return 1 if the zone has the last setting, 0 if not, or -1 if the file is damaged
 */
static int read_zone(struct sf2_file *sf2, enum sf2_table zones, u16 number, int last,
                     s16 value[SF2_SETTINGS])
{
    u16 first, end, i;

    if (!read_record(sf2, zones, number + 1))
    {
        return -1;
    }
    end = word_at(0);
    if (!read_record(sf2, zones, number))
    {
        return -1;
    }
    first = word_at(0);
    for (i = first; i < end; i++)
    {
        /* The table with the settings always follows the one with the zones. */
        if (!read_record(sf2, zones + 1, i))
        {
            return -1;
        }
        if (word_at(0) < SF2_SETTINGS)
        {
            value[word_at(0)] = (s16)word_at(2);
        }
        if (word_at(0) == last)
        {
            return 1;
        }
    }
    return 0;
}

/**
 * Returns the values that are in both of two ranges.
 *
 * @param [in] a  the lowest value in the lower byte, the highest one in the upper byte
 * @param [in] b  the other range
 * @return the common range. If there is none, its lowest value is higher than the highest one.
 */
static s16 common_range(s16 a, s16 b)
{
    u8 low    = (u8)a > (u8)b ? (u8)a : (u8)b;
    u8 high_a = (u8)((u16)a >> 8);
    u8 high_b = (u8)((u16)b >> 8);

    return (s16)((u16)(high_a < high_b ? high_a : high_b) << 8 | low);
}

/**
 * Checks whether a range has no values.
 *
 * @param [in] range  the range
 * @return 1 if it is empty, otherwise 0
 */
static int is_empty(s16 range)
{
    return (u8)range > (u8)((u16)range >> 8);
}

/**
 * Adds an offset to an address in a sample.
 *
 * @param [in] address  the address
 * @param [in] fine     the offset in samples
 * @param [in] coarse   the offset in steps of 32768 samples
 * @param [in] size     the highest result
 * @return the new address
 */
static u32 move_address(u32 address, s16 fine, s16 coarse, u32 size)
{
    long result = (long)address + fine + coarse * 32768L;

    return result < 0 ? 0 : (u32)result > size ? size : (u32)result;
}

/**
 * Reads the description of a sample.
 *
 * @param [in]     sf2   the soundfont
 * @param [in,out] zone  the sound with all its settings, gets the rest
 * @return 1 if the sample can be played, 0 if not, or -1 if the file is damaged
 */
static int read_sample(struct sf2_file *sf2, struct sf2_zone *zone)
{
    const s16 *v = zone->value;

    if (!read_record(sf2, SF2_SAMPLES, v[SF2_SAMPLE]))
    {
        return -1;
    }
    zone->start      = move_address(dword_at(20), v[SF2_START_OFFSET], v[SF2_START_COARSE],
                                    sf2->data_size);
    zone->end        = move_address(dword_at(24), v[SF2_END_OFFSET], v[SF2_END_COARSE],
                                    sf2->data_size);
    zone->loop_start = move_address(dword_at(28), v[SF2_LOOP_START_OFFSET],
                                    v[SF2_LOOP_START_COARSE], sf2->data_size);
    zone->loop_end   = move_address(dword_at(32), v[SF2_LOOP_END_OFFSET],
                                    v[SF2_LOOP_END_COARSE], sf2->data_size);
    zone->rate       = dword_at(36);
    zone->root_key   = record[40] <= 127 ? record[40] : 60;     /* 255: no pitch */
    zone->correction = (s8)record[41];
    return !(word_at(44) & ROM_SAMPLE) && zone->end > zone->start && zone->rate != 0;
}

/**
 * Adds the settings of a preset to those of an instrument.
 *
 * @param [in,out] value  the settings of the instrument
 * @param [in]     add    the settings of the preset
 */
static void add_settings(s16 value[SF2_SETTINGS], const s16 add[SF2_SETTINGS])
{
    int i;

    for (i = 0; i < SF2_SETTINGS; i++)
    {
        long sum = (long)value[i] + add[i];

        if (is_added(i))
        {
            value[i] = (s16)(sum > 32767 ? 32767 : sum < -32768L ? -32768L : sum);
        }
    }
}

/**
 * Lists the sounds of an instrument.
 *
 * @param [in] sf2         the soundfont
 * @param [in] instrument  the number of the instrument
 * @param [in] add         the settings of the preset
 * @param [in] found       is called for each sound, returns 0 to stop, otherwise 1
 * @return 1 if it worked, 0 if #found has stopped it, or -1 if the file is damaged
 */
static int list_instrument(struct sf2_file *sf2, u16 instrument, const s16 add[SF2_SETTINGS],
                           int (*found)(const struct sf2_zone *zone))
{
    static s16 common[SF2_SETTINGS];
    static struct sf2_zone zone;
    s16 *value = zone.value;
    u16 first, end, i;
    int result;

    if (!read_record(sf2, SF2_INSTRUMENTS, instrument + 1))
    {
        return -1;
    }
    end = word_at(20);
    if (!read_record(sf2, SF2_INSTRUMENTS, instrument))
    {
        return -1;
    }
    first = word_at(20);

    set_defaults(common);
    for (i = first; i < end; i++)
    {
        memcpy(value, common, sizeof(common));
        result = read_zone(sf2, SF2_INSTRUMENT_ZONES, i, SF2_SAMPLE, value);
        if (result < 0)
        {
            return -1;
        }
        if (result == 0)
        {
            if (i == first)     /* settings for all zones */
            {
                memcpy(common, value, sizeof(common));
            }
            continue;
        }
        value[SF2_KEY_RANGE]      = common_range(value[SF2_KEY_RANGE], add[SF2_KEY_RANGE]);
        value[SF2_VELOCITY_RANGE] = common_range(value[SF2_VELOCITY_RANGE],
                                                 add[SF2_VELOCITY_RANGE]);
        if (is_empty(value[SF2_KEY_RANGE]) || is_empty(value[SF2_VELOCITY_RANGE]))
        {
            continue;
        }
        add_settings(value, add);
        result = read_sample(sf2, &zone);
        if (result < 0)
        {
            return -1;
        }
        if (result && !found(&zone))
        {
            return 0;
        }
    }
    return 1;
}

int sf2_list_zones(struct sf2_file *sf2, int preset, int (*found)(const struct sf2_zone *zone))
{
    static s16 common[SF2_SETTINGS], value[SF2_SETTINGS];
    u16 first, end, i;
    int result;

    if (!read_record(sf2, SF2_PRESETS, preset + 1))
    {
        return -1;
    }
    end = word_at(24);
    if (!read_record(sf2, SF2_PRESETS, preset))
    {
        return -1;
    }
    first = word_at(24);

    memset(common, 0, sizeof(common));
    common[SF2_KEY_RANGE]      = ALL_VALUES;
    common[SF2_VELOCITY_RANGE] = ALL_VALUES;
    for (i = first; i < end; i++)
    {
        memcpy(value, common, sizeof(value));
        result = read_zone(sf2, SF2_PRESET_ZONES, i, SF2_INSTRUMENT, value);
        if (result < 0)
        {
            return -1;
        }
        if (result == 0)
        {
            if (i == first)     /* settings for all zones */
            {
                memcpy(common, value, sizeof(common));
            }
            continue;
        }
        result = list_instrument(sf2, value[SF2_INSTRUMENT], value, found);
        if (result <= 0)
        {
            return result;
        }
    }
    return 1;
}

/** What sf2_find_zones() searches, for take_zone() */
static struct
{
    u8               key;
    u8               velocity;
    struct sf2_zone *zones;
    int              size;
    int              count;
} search;

/**
 * Copies a sound to the result of sf2_find_zones() if it belongs to the key.
 *
 * @param [in] zone  the sound
 * @return 1 to go on, 0 if there is no more space
 */
static int take_zone(const struct sf2_zone *zone)
{
    if (SF2_IN_RANGE(zone->value[SF2_KEY_RANGE], search.key) &&
        SF2_IN_RANGE(zone->value[SF2_VELOCITY_RANGE], search.velocity))
    {
        search.zones[search.count++] = *zone;
    }
    return search.count < search.size;
}

int sf2_find_zones(struct sf2_file *sf2, int preset, u8 key, u8 velocity,
                   struct sf2_zone *zones, int size)
{
    search.key      = key;
    search.velocity = velocity;
    search.zones    = zones;
    search.size     = size;
    search.count    = 0;
    return sf2_list_zones(sf2, preset, take_zone) < 0 ? -1 : search.count;
}

int sf2_read_samples(struct sf2_file *sf2, u32 start, u16 count, s16 *buffer)
{
    return start + count <= sf2->data_size &&
           read_at(sf2, sf2->data + start * 2, buffer, count * 2);
}
