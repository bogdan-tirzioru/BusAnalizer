/*
 * PC test of Core/Src/ecu.c (no board needed):
 *
 *   gcc -Wall -Wextra -Werror -I../Core/Inc -o /tmp/test_ecu \
 *       test_ecu.c ../Core/Src/ecu.c ../Core/Src/diag.c ../Core/Src/traffic.c && /tmp/test_ecu
 */
#include "ecu.h"

#include <stdio.h>
#include <string.h>

#define MS 1000000ULL

static int failures = 0;
static Ecu ecu;
static const char *error;

#define CHECK(cond) \
    do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static EcuCommand RunAt(const char *line, uint64_t now)
{
    uint32_t off_us;

    return Ecu_Parse(&ecu, line, 1U, now, &off_us, &error);
}

/* Commands that must be accepted. */
static void Load(const char *const *lines)
{
    Ecu_Clear(&ecu);
    for (; *lines != NULL; lines++)
    {
        if (RunAt(*lines, 0U) != ECU_CMD_OK)
        {
            printf("FAIL: '%s': %s\n", *lines, error);
            failures++;
        }
    }
}

static void Receive(uint32_t id, const char *data, uint8_t length, uint64_t now)
{
    TrafficFrame f;

    memset(&f, 0, sizeof(f));
    f.id = id;
    f.extended = (id > 0x7FFU) ? 1U : 0U;
    f.length = length;
    memcpy(f.data, data, length);
    Ecu_OnFrame(&ecu, &f, now);
}

/* Time in ms (0.1 ms steps) at which the next frame is sent, or -1. */
static double Next(double from_ms, double to_ms, TrafficFrame *f)
{
    uint64_t t;

    for (t = (uint64_t)(from_ms * 1e6); t <= (uint64_t)(to_ms * 1e6); t += MS / 10U)
    {
        Ecu_Poll(&ecu, t);
        if (Ecu_NextFrame(&ecu, t, f) != 0U)
        {
            return (double)t / 1e6;
        }
    }
    return -1.0;
}

static int Data(const TrafficFrame *f, const char *data, uint8_t length)
{
    return (f->length == length) && (memcmp(f->data, data, length) == 0);
}

static void TestInvalid(void)
{
    static const char *const table[] =
    {
        "ecu msg 0 200 classic 00000000", "ecu msg 1 7fx fd 000102030405060708090a0b",
        "ecu counter 1 88|8@1+", "ecu copy 100 0|16@1+ 0 8|16@1+", NULL
    };
    static const char *const bad[] =
    {
        "ecu", "ecu x", "ecu start now", "ecu msg 16 100 classic 00", "ecu msg 2 800xx classic 00",
        "ecu msg 2 20000000 classic 00", "ecu msg 2 g classic 00", "ecu msg 2 300 can 00",
        "ecu msg 2 300 classic 0", "ecu msg 2 300 classic 0g", "ecu msg 2 300 classic",
        "ecu msg 2 300 classic 000000000000000000", "ecu msg 2 300 fd 000000000000000000",
        "ecu msg 2 100 classic 00",           /* a rule reacts to it        */
        "ecu msg 0 200 classic 0000",         /* the rule no longer fits    */
        "ecu msg 1 7fx fd 00",                /* the counter no longer fits */
        "ecu cycle 0 999us", "ecu cycle 0 5", "ecu cycle 2 5ms", "ecu cycle 0",
        "ecu counter 0 32|1@1+", "ecu counter 0 0|0@1+", "ecu counter 0 0|65@1+",
        "ecu counter 0 0|8@2+", "ecu counter 0 0|8@1", "ecu counter 0 24|9@0+",
        "ecu copy 200 0|8@1+ 0 0|8@1+",       /* an ID of the ECU itself    */
        "ecu copy 100 0|9@1+ 0 0|8@1+", "ecu copy 100 0|8@1+ 2 0|8@1+",
        "ecu set 100 0|8@1+ == 1 0 0|8@1+ 1", "ecu set 100 0|8@1+ = 256 0 0|8@1+ 1",
        "ecu set 100 0|8@1+ = -1 0 0|8@1+ 1", "ecu set 100 0|8@1- = 128 0 0|8@1+ 1",
        "ecu set 100 0|8@1- = -129 0 0|8@1+ 1", "ecu set 100 0|1@1+ = 5 0 0|8@1+ 1",
        "ecu set 100 0|8@1+ = 1 0 0|8@1+",
        "ecu answer 100 0", "ecu answer 100 0 5", "ecu answer 100 0 61s",
        "ecu answer 100 0 5ms 0|8@1+ =", "ecu fault 0", "ecu fault 0 missing 0",
        "ecu fault 0 late", "ecu fault 0 late 5ms 1 1", "ecu fault 0 wrong 0|8@1+ 256",
        "ecu fault 0 wrong 32|8@1+ 1", "ecu fault 2 missing", "ecu restart", "ecu restart 5ms",
        "ecu msg 2 300 classic 00 1 2 3 4 5 6 7 8 9"
    };
    static Ecu before;
    char line[400];
    size_t i;

    Load(table);
    before = ecu;
    for (i = 0U; i < (sizeof(bad) / sizeof(bad[0])); i++)
    {
        if ((RunAt(bad[i], 0U) != ECU_CMD_INVALID) || (error == NULL) || (error[0] == '\0') ||
            (memcmp(&ecu, &before, sizeof(ecu)) != 0))
        {
            printf("FAIL: accepted '%s'\n", bad[i]);
            failures++;
        }
    }
    memset(line, 'a', sizeof(line));
    line[sizeof(line) - 1U] = '\0';
    CHECK(RunAt(line, 0U) == ECU_CMD_INVALID);

    /* Longest line there is: 64 data bytes. */
    strcpy(line, "ecu msg 15 1fffffffx brs ");
    for (i = 0U; i < 64U; i++) strcat(line, "a5");
    CHECK(RunAt(line, 0U) == ECU_CMD_OK);
    CHECK((ecu.messages[15].frame.dlc == 15U) && (ecu.messages[15].frame.data[63] == 0xA5U));

    for (i = ecu.rule_count; i < ECU_RULES; i++) CHECK(RunAt("ecu answer 100 0 0us", 0U) == ECU_CMD_OK);
    CHECK(RunAt("ecu answer 100 0 0us", 0U) == ECU_CMD_INVALID);

    {
        uint32_t off_us;

        /* CAN FD messages on a classic bus. */
        CHECK(Ecu_Parse(&ecu, "ecu start", 0U, 0U, &off_us, &error) == ECU_CMD_INVALID);
        CHECK(Ecu_Parse(&ecu, "ecu msg 3 300 fd 00", 0U, 0U, &off_us, &error) == ECU_CMD_INVALID);
        CHECK(Ecu_Parse(&ecu, "ecu start", 1U, 0U, &off_us, &error) == ECU_CMD_START);
        CHECK(Ecu_Parse(&ecu, "ecu clear", 1U, 0U, &off_us, &error) == ECU_CMD_OK);
        CHECK(Ecu_Parse(&ecu, "ecu start", 1U, 0U, &off_us, &error) == ECU_CMD_INVALID);
    }
}

/* The engine of python/examples/network.dbc in BusAnalizerII. */
static void TestAnswer(void)
{
    static const char *const table[] =
    {
        "ecu msg 0 200 classic 00000000",
        "ecu copy 100 0|16@1+ 0 8|16@1+",
        "ecu set 100 0|16@1+ = 0 0 0|2@1+ 0",
        "ecu set 100 0|16@1+ > 0 0 0|2@1+ 2",
        "ecu answer 100 0 5ms",
        NULL
    };
    TrafficFrame f;

    Load(table);
    Ecu_Start(&ecu, 0U);
    CHECK(Next(0, 50, &f) < 0);

    Receive(0x100U, "\xE0\x2E\0\0\0\0\0\0", 8U, 50U * MS);
    CHECK(Next(50, 100, &f) == 55.0);
    CHECK((f.id == 0x200U) && !f.extended && !f.fd && (f.dlc == 4U) && Data(&f, "\x02\xE0\x2E\0", 4U));
    CHECK(Next(55, 100, &f) < 0);

    /* Two requests within the delay: each answer has its own value. */
    Receive(0x100U, "\x01\x00", 2U, 100U * MS);
    Receive(0x100U, "\x00\x00", 2U, 102U * MS);
    CHECK((Next(100, 200, &f) == 105.0) && Data(&f, "\x02\x01\0\0", 4U));
    CHECK((Next(105, 200, &f) == 107.0) && Data(&f, "\0\0\0\0", 4U));

    /* Not for the ECU, its own frame, too short, remote. */
    Receive(0x101U, "\x01\x00", 2U, 200U * MS);
    Receive(0x200U, "\x01\x00", 2U, 200U * MS);
    CHECK(Next(200, 220, &f) < 0);
    Receive(0x100U, "\x07", 1U, 220U * MS);
    CHECK((ecu.statistics.too_short == 3U) && (ecu.statistics.on_bus == 1U));
    CHECK((Next(220, 300, &f) == 225.0) && Data(&f, "\0\0\0\0", 4U));
    CHECK((ecu.statistics.received == 5U) && (ecu.statistics.answers == 4U));
    memset(&f, 0, sizeof(f));
    f.id = 0x100U;
    f.remote = 1U;
    Ecu_OnFrame(&ecu, &f, 300U * MS);
    CHECK(Next(300, 320, &f) < 0);
}

static void TestSignals(void)
{
    static const char *const table[] =
    {
        "ecu msg 0 200 classic ffffffffffffffff",
        "ecu copy 100 7|16@0+ 0 0|16@1+",       /* Motorola to Intel         */
        "ecu copy 100 19|12@0- 0 23|16@0-",     /* signed, gets longer       */
        "ecu set 100 19|12@0- < -1 0 40|8@1- -128",
        "ecu set 100 19|12@0- >= -1 0 40|8@1- 127",
        "ecu copy 18ff0001 0|64@1- 0 0|64@1-",
        "ecu answer 100 0 0ms 19|12@0- != 5", "ecu answer 18ff0001 0 0ms",
        NULL
    };
    TrafficFrame f;

    Load(table);
    Ecu_Start(&ecu, 0U);
    Receive(0x100U, "\x12\x34\xAF\xFE", 4U, 0U);   /* 0xFFE = -2 */
    CHECK((Next(0, 0, &f) == 0.0) && Data(&f, "\x34\x12\xFF\xFE\xFF\x80\xFF\xFF", 8U));
    Receive(0x100U, "\x00\x00\x0F\xFF", 4U, 0U);
    CHECK((Next(0, 0, &f) == 0.0) && Data(&f, "\0\0\xFF\xFF\xFF\x7F\xFF\xFF", 8U));
    Receive(0x100U, "\x00\x00\x00\x05", 4U, 0U);
    CHECK(Next(0, 1, &f) < 0);
    Receive(0x18FF0001U, "\x01\x02\x03\x04\x05\x06\x07\x88", 8U, 0U);
    CHECK((Next(0, 0, &f) == 0.0) && Data(&f, "\x01\x02\x03\x04\x05\x06\x07\x88", 8U));
    /* 11-bit ID with the same digits is another message. */
    CHECK(RunAt("ecu msg 1 100x classic 00", 0U) == ECU_CMD_OK);
}

static void TestCycles(void)
{
    static const char *const table[] =
    {
        "ecu msg 0 200 classic 0000", "ecu cycle 0 10ms", "ecu counter 0 0|4@1+",
        "ecu msg 1 201 brs 00", "ecu cycle 1 25ms", NULL
    };
    TrafficFrame f;
    uint32_t n[2] = { 0U, 0U };
    double t = 0.0;

    Load(table);
    Ecu_Start(&ecu, 0U);
    while ((t = Next(t, 999, &f)) >= 0.0)
    {
        uint32_t m = f.id - 0x200U;

        CHECK(t == n[m] * ((m == 0U) ? 10.0 : 25.0));
        CHECK((m == 1U) ? (f.brs && f.fd) : (f.data[0] == (n[0] & 15U)));
        n[m]++;
    }
    CHECK((n[0] == 100U) && (n[1] == 40U));

    /* Held up for 95 ms: one message, no burst. */
    Ecu_Poll(&ecu, 1095U * MS);
    CHECK(Ecu_NextFrame(&ecu, 1095U * MS, &f) && Ecu_NextFrame(&ecu, 1095U * MS, &f));
    CHECK(Next(1095, 1200, &f) == 1105.0);

    /* New data while running keep the cycle. A start begins with the table again. */
    CHECK(RunAt("ecu msg 0 200 classic 7000", 1106U * MS) == ECU_CMD_OK);
    CHECK(RunAt("ecu cycle 1 off", 1106U * MS) == ECU_CMD_OK);
    CHECK((Next(1106, 1200, &f) == 1115.0) && (f.data[0] == 0x70U));
    CHECK((Next(1115.1, 1200, &f) == 1125.0) && (f.data[0] == 0x71U));
    Ecu_Start(&ecu, 2000U * MS);
    CHECK((Next(2000, 2100, &f) == 2000.0) && (f.data[0] == 0x70U));
    Ecu_Stop(&ecu);
    CHECK(Next(2001, 2100, &f) < 0);

    /* Nobody takes the frames: the queue ends, nothing breaks. */
    Ecu_Start(&ecu, 0U);
    for (t = 0.0; t < 1000.0; t += 1.0) Ecu_Poll(&ecu, (uint64_t)t * MS);
    CHECK((ecu.pending_count == ECU_PENDING) && (ecu.statistics.dropped == 100U - ECU_PENDING));
}

static void TestFaults(void)
{
    static const char *const table[] =
    {
        "ecu msg 0 200 classic 0000", "ecu counter 0 8|8@1+", "ecu answer 100 0 1ms", NULL
    };
    TrafficFrame f;
    char text[384];

    Load(table);
    Ecu_Start(&ecu, 0U);

    CHECK(RunAt("ecu fault 0 missing 2", 0U) == ECU_CMD_OK);
    Receive(0x100U, "", 0U, 0U);
    Receive(0x100U, "", 0U, 0U);
    Receive(0x100U, "", 0U, 0U);
    CHECK((Next(0, 10, &f) == 1.0) && Data(&f, "\0\x02", 2U));  /* 0 and 1 are missing */
    CHECK(Next(1, 10, &f) < 0);

    CHECK(RunAt("ecu fault 0 late 20ms 1", 0U) == ECU_CMD_OK);
    Receive(0x100U, "", 0U, 10U * MS);
    Receive(0x100U, "", 0U, 10U * MS);
    CHECK((Next(10, 50, &f) == 11.0) && (f.data[1] == 4U));
    CHECK((Next(11, 50, &f) == 31.0) && (f.data[1] == 3U));

    CHECK(RunAt("ecu fault 0 wrong 0|3@1- -3", 0U) == ECU_CMD_OK);
    Receive(0x100U, "", 0U, 50U * MS);
    CHECK((Next(50, 60, &f) == 51.0) && Data(&f, "\x05\x05", 2U));
    CHECK(RunAt("ecu fault 0 off", 0U) == ECU_CMD_OK);
    Receive(0x100U, "", 0U, 60U * MS);
    CHECK((Next(60, 70, &f) == 61.0) && Data(&f, "\0\x06", 2U));
    CHECK(ecu.statistics.faults == 4U);

    /* Sudden restart: an answer on its way is lost, data begin again. */
    Receive(0x100U, "", 0U, 70U * MS);
    CHECK(RunAt("ecu restart 100ms", 70U * MS) == ECU_CMD_RESTART);
    Ecu_SwitchOff(&ecu, 70U * MS, 100000U);
    Receive(0x100U, "", 0U, 80U * MS);
    CHECK((Next(70, 169.9, &f) < 0) && !Ecu_RestartDue(&ecu, 169U * MS));
    CHECK(Ecu_RestartDue(&ecu, 170U * MS));
    Ecu_Start(&ecu, 170U * MS);
    CHECK(!Ecu_RestartDue(&ecu, 171U * MS) && (ecu.statistics.restarts == 1U));
    CHECK(Next(170, 200, &f) < 0);
    Receive(0x100U, "", 0U, 200U * MS);
    CHECK((Next(200, 210, &f) == 201.0) && Data(&f, "\0\0", 2U));

    /* The longest status line fits in one console message. */
    memset(&ecu.statistics, 0xFF, sizeof(ecu.statistics));
    ecu.state = ECU_RESTARTING;
    CHECK(Ecu_Describe(&ecu, 0xFFFFFFFFU, text, sizeof(text)) < (int)sizeof(text));
}

int main(void)
{
    TestInvalid();
    TestAnswer();
    TestSignals();
    TestCycles();
    TestFaults();
    printf(failures ? "%d check(s) FAILED\n" : "ecu.c: all checks passed\n", failures);
    return failures ? 1 : 0;
}
