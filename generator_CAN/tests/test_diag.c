/*
 * PC test of Core/Src/diag.c (no board needed):
 *
 *   gcc -Wall -Wextra -Werror -I../Core/Inc -o /tmp/test_diag test_diag.c \
 *       ../Core/Src/diag.c ../Core/Src/ecu.c ../Core/Src/traffic.c && /tmp/test_diag
 *
 * With BA1_REPO set, the tests of the Python package of BusAnalizerII use this
 * code as well, with a complete tester (update, XCP and more).
 */
#include "ecu.h"

#include <stdio.h>
#include <string.h>

#define MS 1000000ULL

static int failures = 0;
static Ecu ecu;
static uint64_t now;
static const char *error;
static uint8_t answer[5000];

#define CHECK(cond) \
    do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static EcuCommand Run(const char *line)
{
    uint32_t off_us;

    return Ecu_Parse(&ecu, line, 1U, now, &off_us, &error);
}

static void Load(const char *const *lines)
{
    Ecu_Clear(&ecu);
    for (; *lines != NULL; lines++)
    {
        if (Run(*lines) != ECU_CMD_OK)
        {
            printf("FAIL: '%s': %s\n", *lines, error);
            failures++;
        }
    }
    CHECK(Run("ecu start") == ECU_CMD_START);
    Ecu_Start(&ecu, now);
}

static void Frame(uint32_t id, const uint8_t *data, uint32_t length)
{
    TrafficFrame f;

    memset(&f, 0, sizeof(f));
    f.id = id;
    f.length = (uint8_t)length;
    memcpy(f.data, data, length);
    Ecu_OnFrame(&ecu, &f, now);
}

/* A tester for CAN FD: length of the answer, 0 = none within 1 s. */
static uint32_t Ask(const void *request, uint32_t length)
{
    static const uint8_t go_on[3] = { 0x30U, 0U, 0U };
    const uint8_t *data = request;
    uint8_t out[64];
    TrafficFrame f;
    uint32_t done;
    uint32_t want = 0U;
    uint32_t have = 0U;
    uint64_t end;
    uint8_t number = 1U;

    memset(out, 0xCC, sizeof(out));
    if (length <= 62U)
    {
        out[0] = 0U;
        out[1] = (uint8_t)length;
        memcpy(&out[2], data, length);
        Frame(0x7E0U, out, 64U);
    }
    else
    {
        out[0] = (uint8_t)(0x10U | (length >> 8));
        out[1] = (uint8_t)length;
        memcpy(&out[2], data, 62U);
        Frame(0x7E0U, out, 64U);
        CHECK((Ecu_NextFrame(&ecu, now, &f) != 0U) && (f.data[0] == 0x30U) && (f.length == 8U));
        for (done = 62U; done < length; done += 63U)
        {
            uint32_t part = ((length - done) < 63U) ? (length - done) : 63U;

            out[0] = 0x20U | (number++ & 15U);
            memcpy(&out[1], &data[done], part);
            Frame(0x7E0U, out, 64U);
        }
    }

    for (end = now + 1000U * MS; now < end; now += MS / 10U)
    {
        uint32_t header = 2U;

        if (Ecu_NextFrame(&ecu, now, &f) == 0U)
        {
            continue;
        }
        CHECK((f.id == 0x7E8U) && (f.fd != 0U) && (f.brs != 0U));
        if ((f.data[0] >> 4) == 0U)
        {
            header = (f.data[0] == 0U) ? 2U : 1U;
            want = f.data[header - 1U];
            memcpy(answer, &f.data[header], want);
            return want;
        }
        if ((f.data[0] >> 4) == 1U)
        {
            want = ((f.data[0] & 15U) * 256U) + f.data[1];
            have = 0U;
        }
        else
        {
            CHECK((f.data[0] >> 4) == 2U);
            header = 1U;
        }
        memcpy(&answer[have], &f.data[header], f.length - header);
        have += f.length - header;
        if (have >= want)
        {
            return want;
        }
        if (header == 2U)
        {
            Frame(0x7E0U, go_on, 3U);
        }
    }
    return 0U;
}

static int Is(const void *request, uint32_t length, const char *expected, uint32_t size)
{
    uint32_t got = Ask(request, length);

    return (got == size) && (memcmp(answer, expected, size) == 0);
}
#define ASK(request, expected) \
    CHECK(Is(request, sizeof(request) - 1U, expected, sizeof(expected) - 1U))

static const char *const table[] =
{
    "ecu diag ids 7e0 7e8 brs",
    "ecu diag data f195 312e342e32",
    "ecu diag data 0100 0001 writable",
    "ecu diag code c07300 09",
    "ecu diag code 012345 08",
    "ecu diag xcp 7d0 7d8",
    "ecu diag mem 20000080 4d4f544f52",
    NULL
};

static void TestCommands(void)
{
    static const char *const bad[] =
    {
        "ecu diag", "ecu diag nothing", "ecu diag ids 7e0 7e0 fd", "ecu diag ids 7e0 18da00f1 fd",
        "ecu diag ids 7e0 7e8", "ecu diag ids 7e0 7e8 fast", "ecu diag ids 7e0 20000000 fd",
        "ecu diag data f195", "ecu diag data f195 1", "ecu diag data f195 11 often",
        "ecu diag data 1f195 11", "ecu diag code c0730 100", "ecu diag code c07300",
        "ecu diag mem 200003ff 0011", "ecu diag mem 0 00", "ecu diag mem 8004000 00",
        "ecu diag xcp 7d0", "ecu diag fault 22", "ecu diag fault 22 refuse",
        "ecu diag fault 22 late 5", "ecu diag fault 22 silent 0",
        "ecu diag fault 122 silent", "ecu diag fault 22 refuse 31 1 1", NULL
    };
    const char *const *line;
    char text[40];
    int i;

    Ecu_Clear(&ecu);
    CHECK(Run("ecu diag data f195 00") == ECU_CMD_INVALID);
    CHECK(Run("ecu start") == ECU_CMD_INVALID);
    Load(table);
    for (line = bad; *line != NULL; line++)
    {
        if (Run(*line) != ECU_CMD_INVALID)
        {
            printf("FAIL: '%s' was accepted\n", *line);
            failures++;
        }
    }
    for (i = 0; i < 14; i++)
    {
        (void)snprintf(text, sizeof(text), "ecu diag data %x 00", i);
        CHECK(Run(text) == ECU_CMD_OK);
    }
    CHECK(Run("ecu diag data 20 00") == ECU_CMD_INVALID);
    CHECK(Run("ecu diag data 5 off") == ECU_CMD_OK);
    CHECK(Run("ecu diag data 20 00") == ECU_CMD_OK);
}

static void TestServices(void)
{
    Load(table);
    ASK("\x22\xF1\x95", "\x62\xF1\x95" "1.4.2");
    ASK("\x22\xF1\x95\xF1\x86", "\x62\xF1\x95" "1.4.2\xF1\x86\x01");
    ASK("\x22\x12\x34", "\x7F\x22\x31");
    ASK("\x22\x12", "\x7F\x22\x13");
    ASK("\x99", "\x7F\x99\x11");
    ASK("\x10", "\x7F\x10\x13");
    ASK("\x19\x02\x01", "\x59\x02\xFF\xC0\x73\x00\x09");
    ASK("\x19\x01\xFF", "\x59\x01\xFF\x01\x00\x02");
    ASK("\x14\x11\x11\x11", "\x7F\x14\x31");
    ASK("\x14\xC0\x73\x00", "\x54");
    ASK("\x14\xFF\xFF\xFF", "\x54");
    ASK("\x19\x0A", "\x59\x0A\xFF");

    ASK("\x2E\x01\x00\x12\x34", "\x7F\x2E\x7F");
    ASK("\x10\x03", "\x50\x03\x00\x32\x01\xF4");
    ASK("\x2E\x01\x00\x12", "\x7F\x2E\x13");
    ASK("\x2E\xF1\x95\x12", "\x7F\x2E\x31");
    ASK("\x2E\x01\x00\x12\x34", "\x6E\x01\x00");
    ASK("\x22\x01\x00", "\x62\x01\x00\x12\x34");

    /* Without an answer, and the session ends after 5 s of silence. */
    CHECK(Ask("\x3E\x80", 2U) == 0U);
    ASK("\x22\xF1\x86", "\x62\xF1\x86\x03");
    now += 5100U * MS;
    ASK("\x22\xF1\x86", "\x62\xF1\x86\x01");

    /* Unlocking */
    ASK("\x10\x02", "\x50\x02\x00\x32\x01\xF4");
    ASK("\x34\x00\x44\x08\x00\x00\x00\x00\x00\x00\x10", "\x7F\x34\x33");
    ASK("\x27\x01", "\x67\x01\x12\x34\x56\x78");
    ASK("\x27\x02\x00\x00\x00\x00", "\x7F\x27\x35");
    ASK("\x27\x02\x48\x6E\x0C\x22", "\x67\x02");
    ASK("\x27\x01", "\x67\x01\x00\x00\x00\x00");

    /* A reset: silent for 100 ms, then the default session. */
    ASK("\x11\x01", "\x51\x01");
    Frame(0x7E0U, (const uint8_t *)"\x02\x3E\x00", 3U);
    now += 101U * MS;
    ASK("\x22\xF1\x86", "\x62\xF1\x86\x01");
}

static void TestLong(void)
{
    static uint8_t block[0x402];
    TrafficFrame f;
    uint32_t i;

    Load(table);
    ASK("\x10\x02", "\x50\x02\x00\x32\x01\xF4");
    ASK("\x27\x02\x48\x6E\x0C\x22", "\x67\x02");
    ASK("\x31\x01\xFF\x00\x44\x08\x00\x00\x00\x00\x00\x08\x00", "\x71\x01\xFF\x00\x00");
    ASK("\x31\x01\x02\x02\x00\x00\x00\x00", "\x7F\x31\x24");
    ASK("\x34\x00\x44\x08\x00\x3F\x00\x00\x00\x08\x00", "\x7F\x34\x31");
    ASK("\x34\x00\x44\x08\x00\x00\x00\x00\x00\x08\x00", "\x74\x20\x04\x02");
    block[0] = 0x36U;
    for (i = 2U; i < sizeof(block); i++)
    {
        block[i] = (uint8_t)(i * 7U);
    }
    block[1] = 1U;
    CHECK(Is(block, sizeof(block), "\x76\x01", 2U));
    CHECK(Is(block, sizeof(block), "\x76\x01", 2U));       /* repeated */
    ASK("\x37", "\x7F\x37\x24");
    block[1] = 3U;
    CHECK(Is(block, sizeof(block), "\x7F\x36\x73", 3U));
    block[1] = 2U;
    CHECK(Is(block, sizeof(block), "\x76\x02", 2U));
    block[1] = 3U;
    CHECK(Is(block, sizeof(block), "\x7F\x36\x31", 3U));   /* too much */
    ASK("\x37", "\x77");
    CHECK(Ask("\x23\x24\x08\x00\x00\x00\x08\x00", 8U) == 0x801U);
    CHECK((memcmp(&answer[1], &block[2], 0x400U) == 0) &&
          (memcmp(&answer[0x401], &block[2], 0x400U) == 0));
    ASK("\x23\x24\x08\x00\x00\x00\x20\x00", "\x7F\x23\x14");
    ASK("\x31\x01\x02\x02\x00\x00\x00\x00", "\x71\x01\x02\x02\x01");
    CHECK(ecu.diag.updates == 0U);

    /* A frame of the request is missing: no answer, the next one works. */
    Frame(0x7E0U, block, 0U);
    block[0] = 0x10U;
    block[1] = 200U;
    Frame(0x7E0U, block, 64U);
    CHECK((Ecu_NextFrame(&ecu, now, &f) != 0U) && (f.data[0] == 0x30U));
    block[0] = 0x22U;
    Frame(0x7E0U, block, 64U);
    CHECK(Ecu_NextFrame(&ecu, now, &f) == 0U);
    ASK("\x3E\x00", "\x7E\x00");

    /* Longer than 4095 bytes */
    Frame(0x7E0U, (const uint8_t *)"\x10\x00\x00\x00\x20\x00\x00\x00", 8U);
    CHECK((Ecu_NextFrame(&ecu, now, &f) != 0U) && (f.data[0] == 0x32U));
}

/* An update counts once, with all its data, and ends with its session. */
static void TestUpdate(void)
{
    /* CRC-32 of 01 02 03 04, and of four bytes FF */
    static const char good[] = "\x31\x01\x02\x02\xB6\x3C\xFB\xCD";
    static const char empty[] = "\x31\x01\x02\x02\xFF\xFF\xFF\xFF";

    Load(table);
    ASK("\x10\x02", "\x50\x02\x00\x32\x01\xF4");
    ASK("\x27\x02\x48\x6E\x0C\x22", "\x67\x02");
    ASK("\x31\x01\xFF\x00\x44\x08\x00\x00\x00\x00\x00\x00\x04", "\x71\x01\xFF\x00\x00");
    ASK("\x34\x00\x44\x08\x00\x00\x00\x00\x00\x00\x04", "\x74\x20\x04\x02");
    ASK(empty, "\x7F\x31\x24");                             /* no data yet */
    ASK("\x36\x01\x01\x02\x03\x04", "\x76\x01");
    ASK(good, "\x7F\x31\x24");                              /* not ended */
    ASK("\x37", "\x77");
    ASK(good, "\x71\x01\x02\x02\x00");
    ASK(good, "\x71\x01\x02\x02\x00");
    CHECK(ecu.diag.updates == 1U);

    ASK("\x34\x00\x44\x08\x00\x00\x00\x00\x00\x00\x04", "\x74\x20\x04\x02");
    ASK("\x10\x01", "\x50\x01\x00\x32\x01\xF4");
    ASK("\x36\x01\x09\x09\x09\x09", "\x7F\x36\x7F");
    ASK("\x37", "\x7F\x37\x7F");
    ASK("\x10\x02", "\x50\x02\x00\x32\x01\xF4");
    ASK("\x36\x01\x09\x09\x09\x09", "\x7F\x36\x33");
    ASK("\x27\x02\x48\x6E\x0C\x22", "\x67\x02");
    ASK("\x36\x01\x09\x09\x09\x09", "\x7F\x36\x24");
    ASK("\x23\x24\x08\x00\x00\x00\x00\x04", "\x63\x01\x02\x03\x04");

    ASK("\x34\x00\x44\x08\x00\x00\x00\x00\x00\x00\x04", "\x74\x20\x04\x02");
    now += 6000U * MS;                                       /* the session ends */
    ASK("\x36\x01\x09\x09\x09\x09", "\x7F\x36\x7F");
    CHECK(ecu.diag.loading == 0U);
}

/* Classic CAN, and pauses and blocks as the tester asks for them. */
static void TestFlow(void)
{
    static const char *const classic[] =
    {
        "ecu diag ids 7e0 7e8 classic", "ecu diag data 1 000102030405060708090a0b0c0d0e0f1011",
        "ecu msg 0 200 classic 00", "ecu cycle 0 1ms", NULL
    };
    TrafficFrame f;
    uint32_t i;
    uint32_t cyclic = 0U;
    uint64_t last = 0U;

    now = 0U;
    Load(classic);
    Frame(0x7E0U, (const uint8_t *)"\x03\x22\x00\x01\xCC\xCC\xCC\xCC", 8U);
    CHECK((Ecu_NextFrame(&ecu, now, &f) != 0U) && (f.length == 8U) && (f.fd == 0U));
    CHECK(memcmp(f.data, "\x10\x15\x62\x00\x01\x00\x01\x02", 8U) == 0);
    CHECK(Ecu_NextFrame(&ecu, now, &f) == 0U);
    Frame(0x7E0U, (const uint8_t *)"\x31\x00\x00", 3U);              /* wait */
    now += 900U * MS;
    Frame(0x7E0U, (const uint8_t *)"\x30\x02\x14", 3U);              /* 2 frames, 20 ms */
    for (i = 1U; i <= 2U; i++)
    {
        while (Ecu_NextFrame(&ecu, now, &f) == 0U)
        {
            Ecu_Poll(&ecu, now);
            now += MS / 10U;
            cyclic += ((Ecu_NextFrame(&ecu, now, &f) != 0U) && (f.id == 0x200U)) ? 1U : 0U;
            if ((f.id == 0x7E8U) && (f.data[0] == (0x20U | i)))
            {
                break;
            }
        }
        CHECK((f.id == 0x7E8U) && (f.data[0] == (0x20U | i)) && (f.length == 8U));
        CHECK((i == 1U) || ((now - last) >= (20U * MS)));
        last = now;
        f.id = 0U;
    }
    CHECK(cyclic >= 19U);
    CHECK(f.data[2] == 0x0BU);
    CHECK(ecu.diag.tx_length != 0U);
    now += 1001U * MS;                                               /* no flow control */
    CHECK(Ecu_NextFrame(&ecu, now, &f) == 0U);
    CHECK(ecu.diag.tx_length == 0U);
}

static void TestFaults(void)
{
    TrafficFrame f;
    uint64_t begin;

    Load(table);
    CHECK(Run("ecu diag fault 22 refuse 22 2") == ECU_CMD_OK);
    CHECK(Run("ecu diag fault 22 silent 1") == ECU_CMD_OK);
    ASK("\x22\xF1\x95", "\x7F\x22\x22");
    ASK("\x3E\x00", "\x7E\x00");
    ASK("\x22\xF1\x95", "\x7F\x22\x22");
    CHECK(Ask("\x22\xF1\x95", 3U) == 0U);
    ASK("\x22\xF1\x95", "\x62\xF1\x95" "1.4.2");

    CHECK(Run("ecu diag fault 3e late 700ms 1") == ECU_CMD_OK);
    begin = now;
    ASK("\x3E\x00", "\x7F\x3E\x78");
    CHECK(now == begin);
    now += MS / 10U;
    CHECK(Ecu_NextFrame(&ecu, now, &f) == 0U);
    now = begin + (500U * MS);
    CHECK((Ecu_NextFrame(&ecu, now, &f) != 0U) && (memcmp(f.data, "\x03\x7F\x3E\x78", 4U) == 0));
    now = begin + (699U * MS);
    CHECK(Ecu_NextFrame(&ecu, now, &f) == 0U);
    now = begin + (700U * MS);
    CHECK((Ecu_NextFrame(&ecu, now, &f) != 0U) && (memcmp(f.data, "\x02\x7E\x00", 3U) == 0));

    CHECK(Run("ecu diag fault 3e slow 20ms") == ECU_CMD_OK);
    begin = now;
    ASK("\x3E\x00", "\x7E\x00");
    CHECK((now - begin) == (20U * MS));
    CHECK(Run("ecu diag fault off") == ECU_CMD_OK);
    begin = now;
    ASK("\x3E\x00", "\x7E\x00");
    CHECK(now == begin);
}

static int Xcp(const char *request, uint32_t length, const char *expected, uint32_t size)
{
    TrafficFrame f;

    Frame(0x7D0U, (const uint8_t *)request, length);
    return (Ecu_NextFrame(&ecu, now, &f) != 0U) && (f.id == 0x7D8U) && (f.length == size) &&
           (memcmp(f.data, expected, size) == 0);
}
#define XCP(request, expected) \
    CHECK(Xcp(request, sizeof(request) - 1U, expected, sizeof(expected) - 1U))

static void TestXcp(void)
{
    TrafficFrame f;

    Load(table);
    Frame(0x7D0U, (const uint8_t *)"\xFD", 1U);
    CHECK(Ecu_NextFrame(&ecu, now, &f) == 0U);             /* not connected */
    XCP("\xFF\x00", "\xFF\x05\x80\x40\x40\x00\x01\x01");
    XCP("\xF4\x05\x00\x00\x80\x00\x00\x20", "\xFF" "MOTOR");
    XCP("\xF4\x05\x00\x00\x00\x00\x00\x30", "\xFE\x24");
    XCP("\xF6\x00\x00\x00\x10\x00\x00\x20", "\xFF");
    XCP("\xF0\x02\x11\x22", "\xFE\x25");
    XCP("\xF8\x00\x01", "\xFF\x04\x12\x34\x56\x78");
    XCP("\xF7\x04\x48\x6E\x0C\x22", "\xFF\x00");
    XCP("\xF0\x02\x11\x22", "\xFF");
    XCP("\xF0\x02\x33\x44", "\xFF");
    XCP("\xF0\x05\x33\x44", "\xFE\x22");
    XCP("\xF4\x04\x00\x00\x10\x00\x00\x20", "\xFF\x11\x22\x33\x44");
    XCP("\xEB\x83\x00\x01", "\xFF");
    XCP("\xEA\x01\x00", "\xFF\x00\x00\x01");
    XCP("\xF4\x40\x00\x00\x00\x00\x00\x20", "\xFE\x22");
    XCP("\x01", "\xFE\x20");
    /* 9 bytes do not exist in CAN FD: 12. */
    XCP("\xF4\x08\x00\x00\x10\x00\x00\x20", "\xFF\x11\x22\x33\x44\0\0\0\0\0\0\0");
    XCP("\xF7\x04\x00\x00\x00\x00", "\xFE\x25");
    Frame(0x7D0U, (const uint8_t *)"\xFD", 1U);
    CHECK(Ecu_NextFrame(&ecu, now, &f) == 0U);
}

int main(void)
{
    TestCommands();
    TestServices();
    TestLong();
    TestUpdate();
    TestFlow();
    TestFaults();
    TestXcp();
    printf(failures ? "%d check(s) FAILED\n" : "diag.c: all checks passed\n", failures);
    return failures ? 1 : 0;
}
