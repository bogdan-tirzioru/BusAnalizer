#include "traffic.h"

#include <stdio.h>
#include <string.h>

#define TRAFFIC_MAX_TOKENS        5U
#define TRAFFIC_TOKEN_SIZE        16U

#define TRAFFIC_STRESS_MAX_FPS    4300U
#define TRAFFIC_RATE_MAX_FPS      20000U
#define TRAFFIC_BURST_MAX         100000U
#define TRAFFIC_DISTURB_SHIFT_MAX_NS 1000U
#define TRAFFIC_GAP_MAX_US        60000000U
#define TRAFFIC_CATCH_UP_FRAMES   32U      /* one FDCAN TX FIFO */
#define TRAFFIC_RANDOM_SEED       0x2545F491U
#define TRAFFIC_REMOTE_SEARCH     256U     /* frames to look ahead after a loss */
#define TRAFFIC_NS_PER_S          1000000000ULL

#define TRAFFIC_ID_STD_MAX        0x7FFU
#define TRAFFIC_ID_EXT_MAX        0x1FFFFFFFU

#define TRAFFIC_DLC_8             8U
#define TRAFFIC_DLC_64            15U

static const uint8_t dlc_to_length[16] =
{
    0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 12U, 16U, 20U, 24U, 32U, 48U, 64U
};

static const char usage_rate[]  = "rate <1..20000 frame/s>";
static const char usage_gap[]   = "gap <time> [<max time>], e.g. gap 20ms";
static const char usage_burst[] = "burst <frames> <time> [<max time>]";
static const char usage_count[] = "count <frames>, 0 = no limit";
static const char usage_id[]    = "id [ext] <hex> [<last hex>] or id mix <hex> [<last hex> [<29-bit hex>]]";
static const char usage_len[]   =
    "len <bytes> [<last bytes>] or len all (CAN FD: 0-8 12 16 20 24 32 48 64)";
static const char usage_frame[] = "frame classic|remote|mix, FD bus also fd|brs";
static const char usage_esi[]   = "esi off|on|mix (CAN FD bus only)";
static const char usage_disturb[] = "disturb <every n-th frame> [<how many>], disturb shift <0..1000 ns> or disturb off";
static const char usage_data[]  = "data count|random|<hex byte>";

uint32_t Traffic_DlcToLength(uint32_t dlc)
{
    return dlc_to_length[dlc & 15U];
}

uint8_t Traffic_LengthToDlc(uint32_t length, uint8_t *dlc)
{
    uint8_t i;

    for (i = 0U; i < 16U; i++)
    {
        if (dlc_to_length[i] == length)
        {
            *dlc = i;
            return 1U;
        }
    }
    return 0U;
}

/* ------------------------------------------------------------------------ */
/* Parsing                                                                  */
/* ------------------------------------------------------------------------ */

/* Returns the number of tokens, or 0 when a token or the line is too long. */
static uint32_t Traffic_Split(const char *line,
                              char tokens[TRAFFIC_MAX_TOKENS][TRAFFIC_TOKEN_SIZE])
{
    uint32_t count = 0U;
    uint32_t length;

    while (*line != '\0')
    {
        if (*line == ' ')
        {
            line++;
            continue;
        }

        if (count >= TRAFFIC_MAX_TOKENS)
        {
            return 0U;
        }

        length = 0U;
        while ((*line != '\0') && (*line != ' '))
        {
            if (length >= (TRAFFIC_TOKEN_SIZE - 1U))
            {
                return 0U;
            }
            tokens[count][length++] = *line++;
        }
        tokens[count][length] = '\0';
        count++;
    }

    return count;
}

/* Reads digits up to the first other character. Returns that position, or
 * NULL when there is no digit or the value exceeds max. */
static const char *Traffic_ReadNumber(const char *text,
                                      uint32_t base,
                                      uint32_t max,
                                      uint32_t *value)
{
    uint64_t parsed = 0U;
    const char *start = text;

    while (*text != '\0')
    {
        uint32_t digit;

        if ((*text >= '0') && (*text <= '9'))
        {
            digit = (uint32_t)(*text - '0');
        }
        else if ((base == 16U) && (*text >= 'a') && (*text <= 'f'))
        {
            digit = (uint32_t)(*text - 'a') + 10U;
        }
        else
        {
            break;
        }

        parsed = (parsed * base) + digit;
        if (parsed > max)
        {
            return NULL;
        }
        text++;
    }

    if (text == start)
    {
        return NULL;
    }

    *value = (uint32_t)parsed;
    return text;
}

static uint8_t Traffic_ParseNumber(const char *text,
                                   uint32_t base,
                                   uint32_t max,
                                   uint32_t *value)
{
    const char *end;

    if ((base == 16U) && (text[0] == '0') && (text[1] == 'x'))
    {
        text += 2;
    }

    end = Traffic_ReadNumber(text, base, max, value);
    return ((end != NULL) && (*end == '\0')) ? 1U : 0U;
}

uint8_t Traffic_ParseTime(const char *text, uint32_t *us)
{
    uint32_t value;
    uint32_t scale;
    const char *unit = Traffic_ReadNumber(text, 10U, TRAFFIC_GAP_MAX_US, &value);

    if (unit == NULL)
    {
        return 0U;
    }

    if (strcmp(unit, "us") == 0)
    {
        scale = 1U;
    }
    else if (strcmp(unit, "ms") == 0)
    {
        scale = 1000U;
    }
    else if (strcmp(unit, "s") == 0)
    {
        scale = 1000000U;
    }
    else
    {
        return 0U;
    }

    if (value > (TRAFFIC_GAP_MAX_US / scale))
    {
        return 0U;
    }

    *us = value * scale;
    return 1U;
}

static uint8_t Traffic_ParseLength(const char *text, uint8_t max_dlc, uint8_t *dlc)
{
    uint32_t bytes;
    uint8_t i;

    if (Traffic_ParseNumber(text, 10U, 64U, &bytes) == 0U)
    {
        return 0U;
    }

    for (i = 0U; i <= max_dlc; i++)
    {
        if (dlc_to_length[i] == bytes)
        {
            *dlc = i;
            return 1U;
        }
    }
    return 0U;
}

/* tokens[first] = time, optional tokens[first + 1] = longest time */
static uint8_t Traffic_ParseGap(char tokens[][TRAFFIC_TOKEN_SIZE],
                                uint32_t count,
                                uint32_t first,
                                TrafficConfig *config)
{
    if ((count != (first + 1U)) && (count != (first + 2U)))
    {
        return 0U;
    }

    if (Traffic_ParseTime(tokens[first], &config->gap_min_us) == 0U)
    {
        return 0U;
    }

    config->gap_max_us = config->gap_min_us;
    if (count == (first + 2U))
    {
        if ((Traffic_ParseTime(tokens[first + 1U], &config->gap_max_us) == 0U) ||
            (config->gap_max_us < config->gap_min_us))
        {
            return 0U;
        }
    }

    config->pace = TRAFFIC_PACE_BURST;
    return 1U;
}

/* id mix <first> [<last> [<first 29-bit ID>]] */
static uint8_t Traffic_ParseIdMix(char tokens[][TRAFFIC_TOKEN_SIZE],
                                  uint32_t count,
                                  TrafficConfig *config)
{
    if ((count < 3U) || (count > 5U) ||
        (Traffic_ParseNumber(tokens[2], 16U, TRAFFIC_ID_STD_MAX,
                             &config->id_first) == 0U))
    {
        return 0U;
    }

    config->id_last = config->id_first;
    if ((count >= 4U) &&
        ((Traffic_ParseNumber(tokens[3], 16U, TRAFFIC_ID_STD_MAX,
                              &config->id_last) == 0U) ||
         (config->id_last < config->id_first)))
    {
        return 0U;
    }

    config->id_ext_first = config->id_first;
    if ((count == 5U) &&
        (Traffic_ParseNumber(tokens[4], 16U,
                             TRAFFIC_ID_EXT_MAX - (config->id_last - config->id_first),
                             &config->id_ext_first) == 0U))
    {
        return 0U;
    }

    config->id_extended = 0U;
    config->id_mix = 1U;
    return 1U;
}

static uint8_t Traffic_ParseDisturb(char tokens[][TRAFFIC_TOKEN_SIZE],
                                    uint32_t count,
                                    TrafficConfig *config)
{
    if ((count == 3U) && (strcmp(tokens[1], "shift") == 0))
    {
        return Traffic_ParseNumber(tokens[2], 10U, TRAFFIC_DISTURB_SHIFT_MAX_NS,
                                   &config->disturb_shift_ns);
    }

    config->disturb_every = 0U;
    config->disturb_total = 0U;

    if ((count == 2U) && (strcmp(tokens[1], "off") == 0))
    {
        return 1U;
    }

    if (((count != 2U) && (count != 3U)) ||
        (Traffic_ParseNumber(tokens[1], 10U, 0xFFFFFFFFU,
                             &config->disturb_every) == 0U) ||
        (config->disturb_every == 0U))
    {
        return 0U;
    }

    return ((count == 2U) ||
            ((Traffic_ParseNumber(tokens[2], 10U, 0xFFFFFFFFU,
                                  &config->disturb_total) != 0U) &&
             (config->disturb_total != 0U))) ? 1U : 0U;
}

static uint8_t Traffic_ParseEsi(const char *text, TrafficConfig *config)
{
    if (strcmp(text, "off") == 0)
    {
        config->esi = TRAFFIC_ESI_OFF;
        return 1U;
    }

    if (config->bus_fd == 0U)
    {
        return 0U;
    }

    if (strcmp(text, "on") == 0)
    {
        config->esi = TRAFFIC_ESI_ON;
        return 1U;
    }

    if (strcmp(text, "mix") == 0)
    {
        config->esi = TRAFFIC_ESI_MIX;
        return 1U;
    }
    return 0U;
}

static uint8_t Traffic_ParseId(char tokens[][TRAFFIC_TOKEN_SIZE],
                               uint32_t count,
                               TrafficConfig *config)
{
    uint32_t arg = 1U;
    uint8_t extended = 0U;

    if ((count > arg) && (strcmp(tokens[arg], "mix") == 0))
    {
        return Traffic_ParseIdMix(tokens, count, config);
    }

    if ((count > arg) && (strcmp(tokens[arg], "ext") == 0))
    {
        extended = 1U;
        arg++;
    }

    if ((count != (arg + 1U)) && (count != (arg + 2U)))
    {
        return 0U;
    }

    if (Traffic_ParseNumber(tokens[arg], 16U, TRAFFIC_ID_EXT_MAX,
                            &config->id_first) == 0U)
    {
        return 0U;
    }

    config->id_last = config->id_first;
    if (count == (arg + 2U))
    {
        if ((Traffic_ParseNumber(tokens[arg + 1U], 16U, TRAFFIC_ID_EXT_MAX,
                                 &config->id_last) == 0U) ||
            (config->id_last < config->id_first))
        {
            return 0U;
        }
    }

    config->id_mix = 0U;
    config->id_extended =
        ((extended != 0U) || (config->id_last > TRAFFIC_ID_STD_MAX)) ? 1U : 0U;
    return 1U;
}

static uint8_t Traffic_ParseLen(char tokens[][TRAFFIC_TOKEN_SIZE],
                                uint32_t count,
                                TrafficConfig *config)
{
    uint8_t max_dlc = (config->bus_fd != 0U) ? TRAFFIC_DLC_64 : TRAFFIC_DLC_8;

    if ((count == 2U) && (strcmp(tokens[1], "all") == 0))
    {
        config->len_first = 0U;
        config->len_last = max_dlc;
        return 1U;
    }

    if ((count != 2U) && (count != 3U))
    {
        return 0U;
    }

    if (Traffic_ParseLength(tokens[1], max_dlc, &config->len_first) == 0U)
    {
        return 0U;
    }

    config->len_last = config->len_first;
    if (count == 3U)
    {
        if ((Traffic_ParseLength(tokens[2], max_dlc, &config->len_last) == 0U) ||
            (config->len_last < config->len_first))
        {
            return 0U;
        }
    }
    return 1U;
}

static uint8_t Traffic_ParseFrame(const char *text, TrafficConfig *config)
{
    if (strcmp(text, "classic") == 0)
    {
        config->frame = TRAFFIC_FRAME_CLASSIC;
        return 1U;
    }

    if (strcmp(text, "remote") == 0)
    {
        config->frame = TRAFFIC_FRAME_REMOTE;
        return 1U;
    }

    if (strcmp(text, "mix") == 0)
    {
        config->frame = TRAFFIC_FRAME_MIX;
        return 1U;
    }

    if (config->bus_fd == 0U)
    {
        return 0U;
    }

    if (strcmp(text, "fd") == 0)
    {
        config->frame = TRAFFIC_FRAME_FD;
    }
    else if (strcmp(text, "brs") == 0)
    {
        config->frame = TRAFFIC_FRAME_BRS;
    }
    else
    {
        return 0U;
    }
    return 1U;
}

static uint8_t Traffic_ParseData(const char *text, TrafficConfig *config)
{
    uint32_t value;

    if (strcmp(text, "count") == 0)
    {
        config->data = TRAFFIC_DATA_COUNT;
        return 1U;
    }

    if (strcmp(text, "random") == 0)
    {
        config->data = TRAFFIC_DATA_RANDOM;
        return 1U;
    }

    if (Traffic_ParseNumber(text, 16U, 0xFFU, &value) == 0U)
    {
        return 0U;
    }

    config->data = TRAFFIC_DATA_FIXED;
    config->data_byte = (uint8_t)value;
    return 1U;
}

TrafficCommand Traffic_Parse(const char *line,
                             TrafficConfig *config,
                             const char **usage)
{
    char tokens[TRAFFIC_MAX_TOKENS][TRAFFIC_TOKEN_SIZE];
    TrafficConfig next = *config;
    TrafficCommand result;
    uint32_t count = Traffic_Split(line, tokens);
    uint8_t ok = 0U;

    *usage = "";

    if (count == 0U)
    {
        return TRAFFIC_CMD_UNKNOWN;
    }

    if ((count == 1U) && (strcmp(tokens[0], "start") == 0))
    {
        return TRAFFIC_CMD_START;
    }

    if ((count == 1U) && (strcmp(tokens[0], "stop") == 0))
    {
        return TRAFFIC_CMD_STOP;
    }

    if (strcmp(tokens[0], "rate") == 0)
    {
        *usage = usage_rate;
        result = TRAFFIC_CMD_PACE;
        ok = ((count == 2U) &&
              (Traffic_ParseNumber(tokens[1], 10U, TRAFFIC_RATE_MAX_FPS,
                                   &next.rate_fps) != 0U) &&
              (next.rate_fps != 0U)) ? 1U : 0U;
        next.pace = TRAFFIC_PACE_RATE;
    }
    else if (strcmp(tokens[0], "gap") == 0)
    {
        *usage = usage_gap;
        result = TRAFFIC_CMD_PACE;
        ok = Traffic_ParseGap(tokens, count, 1U, &next);
        next.burst_frames = 1U;
    }
    else if (strcmp(tokens[0], "burst") == 0)
    {
        *usage = usage_burst;
        result = TRAFFIC_CMD_PACE;
        ok = ((count >= 3U) &&
              (Traffic_ParseNumber(tokens[1], 10U, TRAFFIC_BURST_MAX,
                                   &next.burst_frames) != 0U) &&
              (next.burst_frames != 0U) &&
              (Traffic_ParseGap(tokens, count, 2U, &next) != 0U)) ? 1U : 0U;
    }
    else if (strcmp(tokens[0], "count") == 0)
    {
        *usage = usage_count;
        result = TRAFFIC_CMD_PLAN;
        ok = (count == 2U) ?
             Traffic_ParseNumber(tokens[1], 10U, 0xFFFFFFFFU, &next.count) : 0U;
    }
    else if (strcmp(tokens[0], "id") == 0)
    {
        *usage = usage_id;
        result = TRAFFIC_CMD_PLAN;
        ok = Traffic_ParseId(tokens, count, &next);
    }
    else if (strcmp(tokens[0], "len") == 0)
    {
        *usage = usage_len;
        result = TRAFFIC_CMD_PLAN;
        ok = Traffic_ParseLen(tokens, count, &next);
    }
    else if (strcmp(tokens[0], "frame") == 0)
    {
        *usage = usage_frame;
        result = TRAFFIC_CMD_PLAN;
        ok = (count == 2U) ? Traffic_ParseFrame(tokens[1], &next) : 0U;
    }
    else if (strcmp(tokens[0], "esi") == 0)
    {
        *usage = usage_esi;
        result = TRAFFIC_CMD_PLAN;
        ok = (count == 2U) ? Traffic_ParseEsi(tokens[1], &next) : 0U;
    }
    else if (strcmp(tokens[0], "disturb") == 0)
    {
        *usage = usage_disturb;
        result = TRAFFIC_CMD_PLAN;
        ok = Traffic_ParseDisturb(tokens, count, &next);
    }
    else if (strcmp(tokens[0], "data") == 0)
    {
        *usage = usage_data;
        result = TRAFFIC_CMD_PLAN;
        ok = (count == 2U) ? Traffic_ParseData(tokens[1], &next) : 0U;
    }
    else
    {
        return TRAFFIC_CMD_UNKNOWN;
    }

    if (ok == 0U)
    {
        return TRAFFIC_CMD_INVALID;
    }

    *config = next;
    return result;
}

/* ------------------------------------------------------------------------ */
/* Configuration                                                            */
/* ------------------------------------------------------------------------ */

void Traffic_DefaultPace(TrafficConfig *config)
{
    config->pace = TRAFFIC_PACE_STRESS;
    config->stress_percent = 100U;
    config->rate_fps = 100U;
    config->burst_frames = 1U;
    config->gap_min_us = 0U;
    config->gap_max_us = 0U;
}

void Traffic_DefaultPlan(TrafficConfig *config, uint8_t bus_fd)
{
    config->bus_fd = (bus_fd != 0U) ? 1U : 0U;
    config->id_extended = 0U;
    config->id_first = 0x100U;
    config->id_last = 0x100U;
    config->len_first = (bus_fd != 0U) ? TRAFFIC_DLC_64 : TRAFFIC_DLC_8;
    config->len_last = config->len_first;
    config->frame = (bus_fd != 0U) ? TRAFFIC_FRAME_BRS : TRAFFIC_FRAME_CLASSIC;
    config->data = TRAFFIC_DATA_COUNT;
    config->data_byte = 0U;
    config->id_mix = 0U;
    config->id_ext_first = 0U;
    config->esi = TRAFFIC_ESI_OFF;
    config->disturb_every = 0U;
    config->disturb_total = 0U;
    config->disturb_shift_ns = 0U;
    config->count = 0U;
}

uint32_t Traffic_StressFps(uint32_t percent)
{
    if (percent >= 100U)
    {
        return TRAFFIC_STRESS_MAX_FPS;
    }
    return ((TRAFFIC_STRESS_MAX_FPS * percent) + 50U) / 100U;
}

uint32_t Traffic_MaxLength(const TrafficConfig *config)
{
    uint32_t length = dlc_to_length[config->len_last];

    if (((config->frame == TRAFFIC_FRAME_CLASSIC) ||
         (config->frame == TRAFFIC_FRAME_REMOTE)) && (length > 8U))
    {
        length = 8U;
    }
    return length;
}

int Traffic_Describe(const TrafficConfig *config, TrafficState state,
                     char *text, size_t size)
{
    static const char *const state_name[] = { "STOPPED", "RUNNING", "DONE" };
    static const char *const frame_name[] = { "classic", "fd", "brs", "mix", "remote" };
    static const char *const esi_name[] = { "off", "on", "mix" };
    char pace[48];
    char ids[40];
    char data[8];

    if (config->pace == TRAFFIC_PACE_RATE)
    {
        (void)snprintf(pace, sizeof(pace), "rate:%lu/s",
                       (unsigned long)config->rate_fps);
    }
    else if (config->pace == TRAFFIC_PACE_BURST)
    {
        (void)snprintf(pace, sizeof(pace), "burst:%lu,gap:%lu-%luus",
                       (unsigned long)config->burst_frames,
                       (unsigned long)config->gap_min_us,
                       (unsigned long)config->gap_max_us);
    }
    else
    {
        (void)snprintf(pace, sizeof(pace), "stress:%lu%%",
                       (unsigned long)config->stress_percent);
    }

    if (config->data == TRAFFIC_DATA_FIXED)
    {
        (void)snprintf(data, sizeof(data), "%02X", (unsigned)config->data_byte);
    }
    else
    {
        (void)snprintf(data, sizeof(data), "%s",
                       (config->data == TRAFFIC_DATA_RANDOM) ? "random" : "count");
    }

    (void)snprintf(ids, sizeof(ids), "%s:%lX-%lX",
                   (config->id_mix != 0U) ? "mix" :
                   ((config->id_extended != 0U) ? "ext" : "std"),
                   (unsigned long)config->id_first,
                   (unsigned long)config->id_last);
    if (config->id_mix != 0U)
    {
        size_t used = strlen(ids);

        (void)snprintf(&ids[used], sizeof(ids) - used, "+%lX",
                       (unsigned long)config->id_ext_first);
    }

    return snprintf(text, size,
                    "TRAFFIC state=%s pace=%s count=%lu id=%s "
                    "len=%u-%u frame=%s data=%s esi=%s disturb=%lu/%lu shift=%luns\r\n",
                    state_name[state], pace,
                    (unsigned long)config->count,
                    ids,
                    (unsigned)dlc_to_length[config->len_first],
                    (unsigned)dlc_to_length[config->len_last],
                    frame_name[config->frame], data,
                    esi_name[config->esi],
                    (unsigned long)config->disturb_every,
                    (unsigned long)config->disturb_total,
                    (unsigned long)config->disturb_shift_ns);
}

/* ------------------------------------------------------------------------ */
/* Frames                                                                   */
/* ------------------------------------------------------------------------ */

static uint32_t Traffic_Random(uint32_t x)
{
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

void Traffic_BuildFrame(const TrafficConfig *config,
                        uint32_t counter,
                        TrafficFrame *frame)
{
    /* Length changes fastest, then frame type, error passive mark, 11/29-bit
     * and last the ID, so every combination is sent before the pattern
     * repeats. */
    uint32_t index = counter;
    uint32_t len_count = (uint32_t)config->len_last - config->len_first + 1U;
    uint32_t id_count = config->id_last - config->id_first + 1U;
    uint32_t random;
    uint32_t i;
    TrafficFrameKind kind = config->frame;

    frame->dlc = (uint8_t)(config->len_first + (index % len_count));
    index /= len_count;

    if ((kind == TRAFFIC_FRAME_MIX) && (config->bus_fd == 0U))
    {
        kind = ((index % 2U) == 0U) ? TRAFFIC_FRAME_CLASSIC : TRAFFIC_FRAME_REMOTE;
        index /= 2U;
    }
    else if (kind == TRAFFIC_FRAME_MIX)
    {
        kind = (TrafficFrameKind)(index % 3U);
        index /= 3U;
    }

    frame->esi = (config->esi == TRAFFIC_ESI_ON) ? 1U : 0U;
    if (config->esi == TRAFFIC_ESI_MIX)
    {
        frame->esi = (uint8_t)(index % 2U);
        index /= 2U;
    }

    frame->extended = config->id_extended;
    if (config->id_mix != 0U)
    {
        frame->extended = (uint8_t)(index % 2U);
        index /= 2U;
    }

    frame->id = (index % id_count) +
                (((config->id_mix != 0U) && (frame->extended != 0U)) ?
                 config->id_ext_first : config->id_first);
    frame->remote = (kind == TRAFFIC_FRAME_REMOTE) ? 1U : 0U;
    frame->fd = ((kind == TRAFFIC_FRAME_FD) || (kind == TRAFFIC_FRAME_BRS)) ? 1U : 0U;
    frame->brs = (kind == TRAFFIC_FRAME_BRS) ? 1U : 0U;

    if (frame->fd == 0U)
    {
        frame->esi = 0U;   /* classic frames have no such bit */
    }

    if ((frame->fd == 0U) && (frame->dlc > TRAFFIC_DLC_8))
    {
        frame->dlc = TRAFFIC_DLC_8;
    }
    frame->length = dlc_to_length[frame->dlc];

    if (frame->remote != 0U)
    {
        frame->length = 0U;
        memset(frame->data, 0, 8U);
        return;
    }

    for (i = 0U; (i < 4U) && (i < frame->length); i++)
    {
        frame->data[i] = (uint8_t)(counter >> (8U * i));
    }

    /* The seed is never 0, where xorshift would stay at 0. */
    random = (counter ^ TRAFFIC_RANDOM_SEED);
    if (random == 0U)
    {
        random = 1U;
    }

    for (i = 4U; i < frame->length; i++)
    {
        if (config->data == TRAFFIC_DATA_FIXED)
        {
            frame->data[i] = config->data_byte;
        }
        else if (config->data == TRAFFIC_DATA_RANDOM)
        {
            random = Traffic_Random(random);
            frame->data[i] = (uint8_t)(random >> 24);
        }
        else
        {
            frame->data[i] = (uint8_t)(counter + i);
        }
    }
}

uint8_t Traffic_IsDisturbed(const TrafficConfig *config, uint32_t counter)
{
    if ((config->disturb_every == 0U) ||
        ((counter % config->disturb_every) != (config->disturb_every - 1U)))
    {
        return 0U;
    }

    return ((config->disturb_total == 0U) ||
            ((counter / config->disturb_every) < config->disturb_total)) ? 1U : 0U;
}

uint32_t Traffic_CounterFromData(const uint8_t *data,
                                 uint32_t length,
                                 uint32_t expected)
{
    uint32_t bytes = (length < 4U) ? length : 4U;
    uint32_t mask = (bytes == 4U) ? 0xFFFFFFFFU : ((1UL << (8U * bytes)) - 1U);
    uint32_t low = 0U;
    uint32_t i;

    for (i = 0U; i < bytes; i++)
    {
        low |= (uint32_t)data[i] << (8U * i);
    }

    return expected + ((low - expected) & mask);
}

uint32_t Traffic_CounterFromRemote(const TrafficConfig *config,
                                   uint32_t id,
                                   uint8_t extended,
                                   uint32_t dlc,
                                   uint32_t expected)
{
    TrafficFrame frame;
    uint32_t i;

    for (i = 0U; i < TRAFFIC_REMOTE_SEARCH; i++)
    {
        Traffic_BuildFrame(config, expected + i, &frame);
        if ((frame.remote != 0U) && (frame.id == id) &&
            (frame.extended == extended) && (frame.dlc == dlc))
        {
            return expected + i;
        }
    }
    return expected;
}

/* ------------------------------------------------------------------------ */
/* Pacing                                                                   */
/* ------------------------------------------------------------------------ */

static uint64_t Traffic_PeriodNs(const TrafficConfig *config)
{
    uint32_t fps = (config->pace == TRAFFIC_PACE_RATE) ?
                   config->rate_fps : Traffic_StressFps(config->stress_percent);

    return TRAFFIC_NS_PER_S / ((fps != 0U) ? fps : 1U);
}

void Traffic_PacerReset(TrafficPacer *pacer,
                        const TrafficConfig *config,
                        uint64_t now_ns)
{
    pacer->due_ns = now_ns;
    pacer->idle_since_ns = now_ns;
    pacer->gap_us = 0U;
    pacer->burst_left = config->burst_frames;
    pacer->random = TRAFFIC_RANDOM_SEED;
    pacer->idle = 0U;
}

uint32_t Traffic_PacerAllowed(TrafficPacer *pacer,
                              const TrafficConfig *config,
                              uint64_t now_ns,
                              uint8_t tx_idle)
{
    uint64_t late;

    if (config->pace == TRAFFIC_PACE_BURST)
    {
        if (pacer->burst_left != 0U)
        {
            return pacer->burst_left;
        }

        if (tx_idle == 0U)
        {
            return 0U;
        }

        if (pacer->idle == 0U)
        {
            /* The last frame of the burst just left the bus. */
            pacer->idle = 1U;
            pacer->idle_since_ns = now_ns;
            pacer->random = Traffic_Random(pacer->random);
            pacer->gap_us = config->gap_min_us +
                (pacer->random % (config->gap_max_us - config->gap_min_us + 1U));
        }

        if ((now_ns - pacer->idle_since_ns) < ((uint64_t)pacer->gap_us * 1000U))
        {
            return 0U;
        }

        pacer->idle = 0U;
        pacer->burst_left = config->burst_frames;
        return pacer->burst_left;
    }

    if ((config->pace == TRAFFIC_PACE_STRESS) && (config->stress_percent >= 100U))
    {
        return TRAFFIC_CATCH_UP_FRAMES;
    }

    if (now_ns < pacer->due_ns)
    {
        return 0U;
    }

    late = (now_ns - pacer->due_ns) / Traffic_PeriodNs(config);
    return (late >= TRAFFIC_CATCH_UP_FRAMES) ?
           TRAFFIC_CATCH_UP_FRAMES : ((uint32_t)late + 1U);
}

void Traffic_PacerQueued(TrafficPacer *pacer,
                         const TrafficConfig *config,
                         uint64_t now_ns)
{
    uint64_t period;

    if (config->pace == TRAFFIC_PACE_BURST)
    {
        if (pacer->burst_left != 0U)
        {
            pacer->burst_left--;
        }
        return;
    }

    period = Traffic_PeriodNs(config);
    pacer->due_ns += period;

    /* The bus cannot keep up: do not save up more than one FIFO of frames. */
    if ((pacer->due_ns + (TRAFFIC_CATCH_UP_FRAMES * period)) < now_ns)
    {
        pacer->due_ns = now_ns - (TRAFFIC_CATCH_UP_FRAMES * period);
    }
}
