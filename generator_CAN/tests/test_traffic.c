/*
 * PC test of Core/Src/traffic.c (no board needed):
 *
 *   gcc -Wall -Wextra -Werror -I../Core/Inc -o /tmp/test_traffic \
 *       test_traffic.c ../Core/Src/traffic.c && /tmp/test_traffic
 *
 * test_traffic frames <n> [<command> ...]
 *   prints the first n frames of a plan; hil/test_can_plan.py in the
 *   BusAnalizerII repository compares them with its own prediction.
 */
#include "traffic.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond) \
    do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static TrafficCommand Run(TrafficConfig *c, const char *line)
{
    const char *usage;
    return Traffic_Parse(line, c, &usage);
}

static void Defaults(TrafficConfig *c, uint8_t fd)
{
    memset(c, 0, sizeof(*c));
    Traffic_DefaultPace(c);
    Traffic_DefaultPlan(c, fd);
}

static void TestLegacyFrame(void)
{
    TrafficConfig c;
    TrafficFrame f;
    uint32_t i;

    Defaults(&c, 1U);
    Traffic_BuildFrame(&c, 0x00063C5FU, &f);
    CHECK((f.id == 0x100U) && !f.extended && f.fd && f.brs && (f.length == 64U));
    CHECK((f.data[0] == 0x5FU) && (f.data[1] == 0x3CU) && (f.data[2] == 6U) && !f.data[3]);
    for (i = 4U; i < 64U; i++) CHECK(f.data[i] == (uint8_t)(0x5FU + i));

    Defaults(&c, 0U);
    Traffic_BuildFrame(&c, 7U, &f);
    CHECK(!f.fd && !f.brs && (f.length == 8U) && (f.data[7] == 14U));
}

static void TestParse(void)
{
    static const char *const bad[] =
    {
        "rate", "rate 0", "rate 20001", "rate x", "gap", "gap 20", "gap 20m",
        "gap 61s", "gap 5ms 1ms", "gap 1ms 2ms 3ms", "burst 5", "burst 0 1ms",
        "count", "count 4294967296", "id", "id 20000000", "id 200 100", "id g",
        "len 9", "len 65", "len 64 8", "len", "frame", "frame x", "data",
        "data 100", "data xx", "id mix", "id mix 800", "id mix 5 4",
        "id mix 0 1 1fffffff", "esi", "esi x", "disturb",
        "disturb 0", "disturb 5 0", "disturb x",
        "disturb shift", "disturb shift 1001", "disturb shift -1", "gap 9999999999us"
    };
    TrafficConfig c, before;
    size_t i;

    Defaults(&c, 1U);
    before = c;
    for (i = 0U; i < (sizeof(bad) / sizeof(bad[0])); i++)
    {
        if ((Run(&c, bad[i]) != TRAFFIC_CMD_INVALID) ||
            (memcmp(&c, &before, sizeof(c)) != 0))
        {
            printf("FAIL: accepted '%s'\n", bad[i]);
            failures++;
        }
    }

    CHECK(Run(&c, "foo") == TRAFFIC_CMD_UNKNOWN);
    CHECK(Run(&c, "") == TRAFFIC_CMD_UNKNOWN);
    CHECK(Run(&c, "start") == TRAFFIC_CMD_START);
    CHECK(Run(&c, "stop") == TRAFFIC_CMD_STOP);

    CHECK(Run(&c, "gap 20ms") == TRAFFIC_CMD_PACE);
    CHECK((c.pace == TRAFFIC_PACE_BURST) && (c.burst_frames == 1U));
    CHECK((c.gap_min_us == 20000U) && (c.gap_max_us == 20000U));
    CHECK(Run(&c, "burst 10 500us 1s") == TRAFFIC_CMD_PACE);
    CHECK((c.burst_frames == 10U) && (c.gap_min_us == 500U) && (c.gap_max_us == 1000000U));

    CHECK((Run(&c, "id 7ff") == TRAFFIC_CMD_PLAN) && !c.id_extended);
    CHECK((Run(&c, "id 0x800") == TRAFFIC_CMD_PLAN) && c.id_extended);
    CHECK((Run(&c, "id ext 12") == TRAFFIC_CMD_PLAN) && c.id_extended);

    Defaults(&c, 0U);
    CHECK(Run(&c, "frame brs") == TRAFFIC_CMD_INVALID);
    CHECK(Run(&c, "frame fd") == TRAFFIC_CMD_INVALID);
    CHECK(Run(&c, "esi on") == TRAFFIC_CMD_INVALID);
    CHECK((Run(&c, "frame remote") == TRAFFIC_CMD_PLAN) && (c.frame == TRAFFIC_FRAME_REMOTE));
    CHECK(Run(&c, "len 12") == TRAFFIC_CMD_INVALID);
    CHECK((Run(&c, "len all") == TRAFFIC_CMD_PLAN) && (c.len_last == 8U));
}

static void TestCombinations(void)
{
    /* 16 lengths x 3 types x 2 IDs: each combination once per 96 frames. */
    static uint8_t seen[2][3][16];
    TrafficConfig c;
    TrafficFrame f;
    uint32_t i, k, n = 0U;

    Defaults(&c, 1U);
    (void)Run(&c, "len all");
    (void)Run(&c, "frame mix");
    (void)Run(&c, "id 100 101");
    for (i = 0U; i < 96U; i++)
    {
        Traffic_BuildFrame(&c, i, &f);
        k = f.brs ? 2U : f.fd;
        CHECK(f.fd || (f.length <= 8U));
        seen[f.id - 0x100U][k][i % 16U] = 1U;
        CHECK(Traffic_CounterFromData(f.data, f.length, i) == i);
    }
    for (i = 0U; i < sizeof(seen); i++) n += ((uint8_t *)seen)[i];
    CHECK(n == 96U);
}

static void TestRemote(void)
{
    TrafficConfig c;
    TrafficFrame f;
    uint32_t i;

    /* On an FD bus the default 64 bytes shrink to a request for 8. */
    Defaults(&c, 1U);
    (void)Run(&c, "frame remote");
    Traffic_BuildFrame(&c, 5U, &f);
    CHECK(f.remote && !f.fd && !f.brs && (f.dlc == 8U) && (f.length == 0U));
    CHECK(Traffic_MaxLength(&c) == 8U);

    /* Classic bus, mix: all lengths as data, then the same as remote. */
    Defaults(&c, 0U);
    (void)Run(&c, "len all");
    (void)Run(&c, "frame mix");
    (void)Run(&c, "id 100 102");
    for (i = 0U; i < 54U; i++)
    {
        Traffic_BuildFrame(&c, i, &f);
        CHECK(!f.fd && (f.remote == ((i / 9U) % 2U)) && (f.dlc == (i % 9U)));
        CHECK(f.id == (0x100U + ((i / 18U) % 3U)));
        if (f.remote)
        {
            CHECK(Traffic_CounterFromRemote(&c, f.id, 0U, f.dlc, i) == i);
            if (i >= 12U) /* three frames lost before this one */
                CHECK(Traffic_CounterFromRemote(&c, f.id, 0U, f.dlc, i - 3U) == i);
        }
    }
    CHECK(Traffic_CounterFromRemote(&c, 0x200U, 0U, 1U, 77U) == 77U);
}

static void TestIdMixEsiDisturb(void)
{
    TrafficConfig c;
    TrafficFrame f;
    char text[224];
    uint32_t i, n;

    Defaults(&c, 1U);
    (void)Run(&c, "id mix 7f0 7ff 18da0000");
    (void)Run(&c, "esi mix");
    for (i = 0U; i < 128U; i++)
    {
        Traffic_BuildFrame(&c, i, &f);
        n = (i / 4U) % 16U;
        CHECK(f.esi == (i % 2U));
        CHECK(f.extended == ((i / 2U) % 2U));
        CHECK(f.id == ((f.extended ? 0x18DA0000U : 0x7F0U) + n));
    }
    CHECK(Traffic_Describe(&c, TRAFFIC_RUNNING, text, sizeof(text)) < (int)sizeof(text));
    CHECK(strstr(text, "id=mix:7F0-7FF+18DA0000 ") != NULL);

    CHECK((Run(&c, "id 5") == TRAFFIC_CMD_PLAN) && !c.id_mix);
    (void)Run(&c, "esi on");
    (void)Run(&c, "frame classic");
    Traffic_BuildFrame(&c, 0U, &f);
    CHECK(!f.esi && !f.extended);

    CHECK(!Traffic_IsDisturbed(&c, 0U));
    (void)Run(&c, "disturb 10 3");
    for (i = 0U, n = 0U; i < 1000U; i++) n += Traffic_IsDisturbed(&c, i);
    CHECK((n == 3U) && Traffic_IsDisturbed(&c, 9U) && Traffic_IsDisturbed(&c, 29U));
    (void)Run(&c, "disturb 1");
    CHECK(Traffic_IsDisturbed(&c, 0U) && Traffic_IsDisturbed(&c, 999U));
    CHECK(Run(&c, "disturb shift 200") == TRAFFIC_CMD_PLAN);
    CHECK((c.disturb_shift_ns == 200U) && (c.disturb_every == 1U));
    (void)Run(&c, "disturb off");
    CHECK(c.disturb_shift_ns == 200U);
    Traffic_DefaultPlan(&c, 1U);
    CHECK(c.disturb_shift_ns == 0U);
    CHECK(!Traffic_IsDisturbed(&c, 9U));

    (void)Run(&c, "disturb 4294967295 4294967295");
    (void)Run(&c, "disturb shift 1000");
    (void)Run(&c, "burst 100000 60000000us 60000000us");
    (void)Run(&c, "count 4294967295");
    (void)Run(&c, "id mix 700 7ff 1ffffe00");
    CHECK(Traffic_Describe(&c, TRAFFIC_RUNNING, text, sizeof(text)) < (int)sizeof(text));
}

static void TestShortCounter(void)
{
    const uint8_t two[] = { 0x05U, 0x01U };

    CHECK(Traffic_CounterFromData(two, 2U, 0x000100F0U) == 0x00010105U);
    CHECK(Traffic_CounterFromData(two, 1U, 0x000000FEU) == 0x00000105U);
    CHECK(Traffic_CounterFromData(two, 0U, 1234U) == 1234U);
}

/* Simulated bus: each frame takes frame_ns, 32-entry FIFO, main loop 5 us. */
static uint32_t Simulate(const char *command, uint64_t frame_ns,
                         uint32_t frames, uint64_t *start_ns, uint64_t *end_ns)
{
    TrafficConfig c;
    TrafficPacer p;
    uint64_t now = 0U, busy_until = 0U;
    uint32_t queued = 0U, begun = 0U, done = 0U;

    Defaults(&c, 1U);
    CHECK(Run(&c, command) == TRAFFIC_CMD_PACE);
    Traffic_PacerReset(&p, &c, now);

    while ((done < frames) && (now < 200000000000ULL))
    {
        uint32_t allowed;

        now += 5000U;
        if ((begun > done) && (now >= busy_until)) done++;
        if ((begun == done) && (queued > begun))
        {
            start_ns[begun] = now;
            busy_until = now + frame_ns;
            end_ns[begun++] = busy_until;
        }
        allowed = Traffic_PacerAllowed(&p, &c, now, queued == done);
        while ((allowed-- != 0U) && ((queued - done) < 32U) && (queued < frames))
        {
            Traffic_PacerQueued(&p, &c, now);
            queued++;
        }
    }
    return done;
}

static void TestPacing(void)
{
    static uint64_t s[4000], e[4000];
    uint64_t gap;
    uint64_t low = ~0ULL, high = 0U;
    uint32_t i;

    /* 3000 frame/s, 200 us frames: evenly spaced, no drift. */
    CHECK(Simulate("rate 3000", 200000U, 3001U, s, e) == 3001U);
    CHECK((s[3000] - s[0]) > 999900000ULL && (s[3000] - s[0]) < 1000100000ULL);
    for (i = 1U; i < 3001U; i++)
        CHECK((s[i] - s[i - 1U]) > 320000U && (s[i] - s[i - 1U]) < 347000U);

    /* Idle time counts from the end of the previous frame. */
    CHECK(Simulate("gap 20ms", 200000U, 50U, s, e) == 50U);
    for (i = 1U; i < 50U; i++)
    {
        gap = s[i] - e[i - 1U];
        CHECK((gap >= 20000000U) && (gap <= 20020000U));
    }

    CHECK(Simulate("burst 40 5ms", 200000U, 200U, s, e) == 200U);
    for (i = 1U; i < 200U; i++)
    {
        gap = s[i] - e[i - 1U];
        CHECK(((i % 40U) == 0U) ? (gap >= 5000000U) : (gap <= 10000U));
    }

    CHECK(Simulate("gap 1ms 50ms", 200000U, 500U, s, e) == 500U);
    for (i = 1U; i < 500U; i++)
    {
        gap = s[i] - e[i - 1U];
        CHECK((gap >= 1000000U) && (gap <= 50020000U));
        if (gap < low) low = gap;
        if (gap > high) high = gap;
    }
    CHECK((low < 3000000U) && (high > 48000000U));

    /* Requested rate above the bus: runs at bus speed. */
    CHECK(Simulate("rate 20000", 200000U, 1000U, s, e) == 1000U);
}

static int PrintFrames(int argc, char **argv)
{
    TrafficConfig c;
    TrafficFrame f;
    uint32_t n = (uint32_t)strtoul(argv[2], NULL, 10);
    uint32_t i, k;
    int a;

    Defaults(&c, 1U);
    for (a = 3; a < argc; a++)
    {
        if (strcmp(argv[a], "classic") == 0) Defaults(&c, 0U);
        else if (Run(&c, argv[a]) < TRAFFIC_CMD_PACE) return 2;
    }
    for (i = 0U; i < n; i++)
    {
        Traffic_BuildFrame(&c, i, &f);
        printf("%lX %u %u %u ", (unsigned long)f.id, f.extended, f.fd, f.brs);
        for (k = 0U; k < f.length; k++) printf("%02X", f.data[k]);
        if (f.remote) printf("R%u", f.dlc);
        if (f.esi) printf(" E");
        printf("\n");
    }
    return 0;
}

int main(int argc, char **argv)
{
    if ((argc >= 3) && (strcmp(argv[1], "frames") == 0))
    {
        return PrintFrames(argc, argv);
    }

    TestLegacyFrame();
    TestParse();
    TestCombinations();
    TestRemote();
    TestIdMixEsiDisturb();
    TestShortCounter();
    TestPacing();
    printf(failures ? "%d check(s) FAILED\n" : "traffic.c: all checks passed\n", failures);
    return failures ? 1 : 0;
}
