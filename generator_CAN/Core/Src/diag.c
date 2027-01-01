#include "diag.h"

#include <string.h>

#define MS                  1000000ULL
#define DIAG_TIMEOUT_NS     (1000U * MS)   /* N_Cr and N_Bs                 */
#define DIAG_SESSION_NS     (5000U * MS)   /* S3                            */
#define DIAG_PENDING_NS     (500U * MS)    /* "wait" is repeated            */
#define DIAG_RESET_NS       (100U * MS)
#define DIAG_PADDING        0xCCU

/* negative answers */
#define NO_SERVICE          0x11U
#define NO_SUBFUNCTION      0x12U
#define WRONG_LENGTH        0x13U
#define TOO_LONG            0x14U
#define WRONG_ORDER         0x24U
#define OUT_OF_RANGE        0x31U
#define LOCKED              0x33U
#define WRONG_KEY           0x35U
#define WRONG_BLOCK         0x73U
#define NOT_IN_SESSION      0x7FU

#define ROUTINE_ERASE       0xFF00U
#define ROUTINE_CHECK       0x0202U
#define SESSION_DID         0xF186U

static const uint8_t diag_seed[4] = { 0x12U, 0x34U, 0x56U, 0x78U };

static const char usage_diag[] = "ecu diag ids|xcp|data|code|mem|fault ...";
static const char usage_ids[] = "ecu diag ids <hex request> <hex answer> classic|fd|brs, or off";
static const char usage_xcp[] = "ecu diag xcp <hex request> <hex answer>, or off";
static const char usage_data[] = "ecu diag data <hex number> <hex data, 1..64 bytes>|off [writable]";
static const char usage_code[] = "ecu diag code <hex code, 3 bytes> <hex status>|off";
static const char usage_mem[] = "ecu diag mem <hex address> <hex data>";
static const char usage_fault[] = "ecu diag fault off, or <hex service> refuse <hex code>|silent|"
                                  "late <time>|slow <time> [<times>]";
static const char error_first[] = "enter ecu diag ids first";
static const char error_ids[] = "two different IDs, both 11-bit or both 29-bit";
static const char error_fd[] = "CAN FD needs 'can fd ...' first";
static const char error_full[] = "no room for more of these";
static const char error_memory[] = "memory is 20000000 to 200003ff and 8000000 to 8003fff";

/* ------------------------------------------------------------------------ */
/* Helpers                                                                  */
/* ------------------------------------------------------------------------ */

static uint32_t Diag_Big(const uint8_t *data, uint32_t length)
{
    uint32_t value = 0U;

    while (length-- != 0U)
    {
        value = (value << 8) | *data++;
    }
    return value;
}

static uint32_t Diag_Little(const uint8_t *data)
{
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

static void Diag_PutBig(uint8_t *data, uint32_t value, uint32_t length)
{
    while (length != 0U)
    {
        length--;
        data[length] = (uint8_t)value;
        value >>= 8;
    }
}

/* NULL: there is no such memory. */
static uint8_t *Diag_Memory(Diag *diag, uint32_t address, uint32_t size)
{
    if ((address >= DIAG_RAM_ADDRESS) && (size <= DIAG_RAM_SIZE) &&
        ((address - DIAG_RAM_ADDRESS) <= (DIAG_RAM_SIZE - size)))
    {
        return &diag->ram[address - DIAG_RAM_ADDRESS];
    }
    if ((address >= DIAG_FLASH_ADDRESS) && (size <= DIAG_FLASH_SIZE) &&
        ((address - DIAG_FLASH_ADDRESS) <= (DIAG_FLASH_SIZE - size)))
    {
        return &diag->flash[address - DIAG_FLASH_ADDRESS];
    }
    return NULL;
}

static uint8_t Diag_KeyFits(const uint8_t *key, uint32_t length)
{
    uint32_t i;

    if (length != sizeof(diag_seed))
    {
        return 0U;
    }
    for (i = 0U; i < sizeof(diag_seed); i++)
    {
        if (key[i] != (diag_seed[i] ^ 0x5AU))
        {
            return 0U;
        }
    }
    return 1U;
}

/* As zlib.crc32() in Python. */
static uint32_t Diag_Crc32(const uint8_t *data, uint32_t length)
{
    uint32_t crc = 0xFFFFFFFFU;
    uint32_t bit;

    while (length-- != 0U)
    {
        crc ^= *data++;
        for (bit = 0U; bit < 8U; bit++)
        {
            crc = (crc >> 1) ^ (((crc & 1U) != 0U) ? 0xEDB88320U : 0U);
        }
    }
    return ~crc;
}

static DiagData *Diag_FindData(Diag *diag, uint32_t number)
{
    uint32_t i;

    for (i = 0U; i < DIAG_DATA; i++)
    {
        if ((diag->data[i].length != 0U) && (diag->data[i].number == number))
        {
            return &diag->data[i];
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------------ */
/* Commands                                                                 */
/* ------------------------------------------------------------------------ */

static uint8_t Diag_HexDigit(char c, uint32_t *digit)
{
    if ((c >= '0') && (c <= '9'))
    {
        *digit = (uint32_t)(c - '0');
        return 1U;
    }
    if ((c >= 'a') && (c <= 'f'))
    {
        *digit = (uint32_t)(c - 'a') + 10U;
        return 1U;
    }
    return 0U;
}

static uint8_t Diag_ParseHex(const char *text, uint32_t max, uint32_t *value)
{
    uint32_t digit;
    uint32_t digits = 0U;

    *value = 0U;
    for (; *text != '\0'; text++)
    {
        if ((++digits > 8U) || (Diag_HexDigit(*text, &digit) == 0U))
        {
            return 0U;
        }
        *value = (*value << 4) | digit;
    }
    return ((digits != 0U) && (*value <= max)) ? 1U : 0U;
}

/* An x at the end or a value above 7ff: 29-bit. */
static uint8_t Diag_ParseId(char *text, uint32_t *id, uint8_t *extended)
{
    size_t length = strlen(text);

    *extended = 0U;
    if ((length > 1U) && (text[length - 1U] == 'x'))
    {
        text[length - 1U] = '\0';
        *extended = 1U;
    }
    if (Diag_ParseHex(text, 0x1FFFFFFFU, id) == 0U)
    {
        return 0U;
    }
    if (*id > 0x7FFU)
    {
        *extended = 1U;
    }
    return 1U;
}

/* Number of bytes, 0 = not hex or too long. */
static uint32_t Diag_ParseBytes(const char *text, uint8_t *data, uint32_t max)
{
    uint32_t length = 0U;
    uint32_t high;
    uint32_t low;

    while (*text != '\0')
    {
        if ((length >= max) || (Diag_HexDigit(text[0], &high) == 0U) ||
            (Diag_HexDigit(text[1], &low) == 0U))
        {
            return 0U;
        }
        data[length++] = (uint8_t)((high << 4) | low);
        text += 2;
    }
    return length;
}

static const char *Diag_ParsePair(char **arg, uint32_t *request, uint32_t *answer,
                                  uint8_t *extended, const char *usage)
{
    uint8_t other;

    if ((Diag_ParseId(arg[0], request, extended) == 0U) ||
        (Diag_ParseId(arg[1], answer, &other) == 0U))
    {
        return usage;
    }
    return ((*request == *answer) || (*extended != other)) ? error_ids : NULL;
}

/* Begins with empty data and memory. */
static const char *Diag_CommandIds(Diag *diag, char **arg, uint32_t count, uint8_t bus_fd)
{
    uint32_t request;
    uint32_t answer;
    uint8_t extended;
    uint8_t brs;
    const char *error;

    if ((count == 1U) && (strcmp(arg[0], "off") == 0))
    {
        diag->enabled = 0U;
        return NULL;
    }
    if (count != 3U)
    {
        return usage_ids;
    }
    error = Diag_ParsePair(arg, &request, &answer, &extended, usage_ids);
    if (error != NULL)
    {
        return error;
    }
    brs = (strcmp(arg[2], "brs") == 0) ? 1U : 0U;
    if ((brs == 0U) && (strcmp(arg[2], "fd") != 0) && (strcmp(arg[2], "classic") != 0))
    {
        return usage_ids;
    }
    if ((arg[2][0] != 'c') && (bus_fd == 0U))
    {
        return error_fd;
    }

    memset(diag, 0, sizeof(*diag));
    memset(diag->flash, 0xFF, sizeof(diag->flash));
    diag->request_id = request;
    diag->answer_id = answer;
    diag->extended = extended;
    diag->fd = (arg[2][0] != 'c') ? 1U : 0U;
    diag->brs = brs;
    diag->enabled = 1U;
    Diag_Start(diag);
    return NULL;
}

static const char *Diag_CommandXcp(Diag *diag, char **arg, uint32_t count)
{
    uint32_t request;
    uint32_t answer;
    uint8_t extended;
    const char *error;

    if ((count == 1U) && (strcmp(arg[0], "off") == 0))
    {
        diag->xcp_enabled = 0U;
        return NULL;
    }
    if (count != 2U)
    {
        return usage_xcp;
    }
    error = Diag_ParsePair(arg, &request, &answer, &extended, usage_xcp);
    if (error == NULL)
    {
        diag->xcp_request_id = request;
        diag->xcp_answer_id = answer;
        diag->xcp_extended = extended;
        diag->xcp_connected = 0U;
        diag->xcp_length = 0U;
        diag->xcp_enabled = 1U;
    }
    return error;
}

static const char *Diag_CommandData(Diag *diag, char **arg, uint32_t count)
{
    uint8_t value[DIAG_DATA_LENGTH];
    uint32_t length;
    uint32_t number;
    DiagData *entry;
    uint32_t i;

    if ((count < 2U) || (count > 3U) || (Diag_ParseHex(arg[0], 0xFFFFU, &number) == 0U) ||
        ((count == 3U) && (strcmp(arg[2], "writable") != 0)))
    {
        return usage_data;
    }
    entry = Diag_FindData(diag, number);
    if ((strcmp(arg[1], "off") == 0) && (count == 2U))
    {
        if (entry != NULL)
        {
            entry->length = 0U;
        }
        return NULL;
    }
    length = Diag_ParseBytes(arg[1], value, sizeof(value));
    if (length == 0U)
    {
        return usage_data;
    }
    for (i = 0U; (entry == NULL) && (i < DIAG_DATA); i++)
    {
        if (diag->data[i].length == 0U)
        {
            entry = &diag->data[i];
        }
    }
    if (entry == NULL)
    {
        return error_full;
    }
    entry->number = (uint16_t)number;
    entry->length = (uint8_t)length;
    entry->writable = (count == 3U) ? 1U : 0U;
    memcpy(entry->value, value, length);
    return NULL;
}

static const char *Diag_CommandCode(Diag *diag, char **arg, uint32_t count)
{
    DiagCode *entry = NULL;
    uint32_t code;
    uint32_t status = 0U;
    uint8_t off;
    uint32_t i;

    if ((count != 2U) || (Diag_ParseHex(arg[0], 0xFFFFFFU, &code) == 0U))
    {
        return usage_code;
    }
    off = (strcmp(arg[1], "off") == 0) ? 1U : 0U;
    if ((off == 0U) && (Diag_ParseHex(arg[1], 0xFFU, &status) == 0U))
    {
        return usage_code;
    }
    for (i = 0U; i < DIAG_CODES; i++)
    {
        if ((diag->codes[i].used != 0U) && (diag->codes[i].code == code))
        {
            entry = &diag->codes[i];
        }
    }
    for (i = 0U; (off == 0U) && (entry == NULL) && (i < DIAG_CODES); i++)
    {
        if (diag->codes[i].used == 0U)
        {
            entry = &diag->codes[i];
        }
    }
    if (entry != NULL)
    {
        entry->code = code;
        entry->status = (uint8_t)status;
        entry->used = (off != 0U) ? 0U : 1U;
    }
    return ((entry == NULL) && (off == 0U)) ? error_full : NULL;
}

static const char *Diag_CommandMemory(Diag *diag, char **arg, uint32_t count)
{
    uint8_t value[DIAG_DATA_LENGTH];
    uint8_t *target;
    uint32_t address;
    uint32_t length;

    if ((count != 2U) || (Diag_ParseHex(arg[0], 0xFFFFFFFFU, &address) == 0U))
    {
        return usage_mem;
    }
    length = Diag_ParseBytes(arg[1], value, sizeof(value));
    if (length == 0U)
    {
        return usage_mem;
    }
    target = Diag_Memory(diag, address, length);
    if (target == NULL)
    {
        return error_memory;
    }
    memcpy(target, value, length);
    return NULL;
}

static uint8_t Diag_ParseTimes(const char *text, uint32_t *times)
{
    *times = 0U;
    for (; (*text >= '0') && (*text <= '9') && (*times < 100000000U); text++)
    {
        *times = (*times * 10U) + (uint32_t)(*text - '0');
    }
    return ((*text == '\0') && (*times != 0U)) ? 1U : 0U;
}

static const char *Diag_CommandFault(Diag *diag, char **arg, uint32_t count)
{
    DiagFault fault;
    uint32_t service;
    uint32_t code = 0U;
    uint32_t used = 3U;
    uint32_t i;

    if ((count == 1U) && (strcmp(arg[0], "off") == 0))
    {
        memset(diag->faults, 0, sizeof(diag->faults));
        return NULL;
    }
    if ((count < 2U) || (Diag_ParseHex(arg[0], 0xFFU, &service) == 0U))
    {
        return usage_fault;
    }
    memset(&fault, 0, sizeof(fault));
    fault.service = (uint8_t)service;
    if (strcmp(arg[1], "silent") == 0)
    {
        fault.kind = DIAG_FAULT_SILENT;
        used = 2U;
    }
    else if ((count >= 3U) && (strcmp(arg[1], "refuse") == 0) &&
             (Diag_ParseHex(arg[2], 0xFFU, &code) != 0U))
    {
        fault.kind = DIAG_FAULT_REFUSE;
        fault.code = (uint8_t)code;
    }
    else if ((count >= 3U) && (strcmp(arg[1], "late") == 0) &&
             (Traffic_ParseTime(arg[2], &fault.late_us) != 0U))
    {
        fault.kind = DIAG_FAULT_LATE;
    }
    else if ((count >= 3U) && (strcmp(arg[1], "slow") == 0) &&
             (Traffic_ParseTime(arg[2], &fault.late_us) != 0U))
    {
        fault.kind = DIAG_FAULT_SLOW;
    }
    else
    {
        return usage_fault;
    }
    if (count == (used + 1U))
    {
        fault.limited = 1U;
        if (Diag_ParseTimes(arg[used], &fault.left) == 0U)
        {
            return usage_fault;
        }
    }
    else if (count != used)
    {
        return usage_fault;
    }

    /* In the order of the commands: one that is used up makes room. */
    for (i = 0U; i < DIAG_FAULTS; i++)
    {
        if (diag->faults[i].kind == DIAG_FAULT_NONE)
        {
            diag->faults[i] = fault;
            return NULL;
        }
    }
    return error_full;
}

const char *Diag_Command(Diag *diag, char **arg, uint32_t count, uint8_t bus_fd)
{
    const char *what = (count != 0U) ? arg[0] : "";

    if (strcmp(what, "ids") == 0)
    {
        return Diag_CommandIds(diag, &arg[1], count - 1U, bus_fd);
    }
    if ((count != 0U) && (diag->enabled == 0U))
    {
        return error_first;
    }
    if (strcmp(what, "xcp") == 0)
    {
        return Diag_CommandXcp(diag, &arg[1], count - 1U);
    }
    if (strcmp(what, "data") == 0)
    {
        return Diag_CommandData(diag, &arg[1], count - 1U);
    }
    if (strcmp(what, "code") == 0)
    {
        return Diag_CommandCode(diag, &arg[1], count - 1U);
    }
    if (strcmp(what, "mem") == 0)
    {
        return Diag_CommandMemory(diag, &arg[1], count - 1U);
    }
    if (strcmp(what, "fault") == 0)
    {
        return Diag_CommandFault(diag, &arg[1], count - 1U);
    }
    return usage_diag;
}

/* ------------------------------------------------------------------------ */
/* UDS. Each service writes its answer without the first byte to out and    */
/* returns 0, or the code of a negative answer.                             */
/* ------------------------------------------------------------------------ */

typedef struct
{
    const uint8_t *data;       /* the request with its service byte */
    uint32_t length;
    uint8_t sub;               /* second byte without the "quiet" bit */
    uint8_t *out;
    uint32_t out_length;
} DiagCall;

static void Diag_Put(DiagCall *call, const uint8_t *data, uint32_t length)
{
    memcpy(&call->out[call->out_length], data, length);
    call->out_length += length;
}

static void Diag_PutByte(DiagCall *call, uint32_t value)
{
    call->out[call->out_length++] = (uint8_t)value;
}

/* Address and size, written as in 0x34: format byte, address, size. */
static uint8_t Diag_ParsePlace(const uint8_t *data, uint32_t length,
                               uint32_t *address, uint32_t *size)
{
    uint32_t size_bytes;
    uint32_t address_bytes;

    if (length == 0U)
    {
        return WRONG_LENGTH;
    }
    size_bytes = data[0] >> 4;
    address_bytes = data[0] & 15U;
    if ((size_bytes == 0U) || (address_bytes == 0U) ||
        (length < (1U + size_bytes + address_bytes)))
    {
        return WRONG_LENGTH;
    }
    if ((size_bytes > 4U) || (address_bytes > 4U))
    {
        return OUT_OF_RANGE;
    }
    *address = Diag_Big(&data[1], address_bytes);
    *size = Diag_Big(&data[1U + address_bytes], size_bytes);
    return 0U;
}

static uint8_t Diag_Session(Diag *diag, DiagCall *call)
{
    static const uint8_t timing[4] = { 0x00U, 0x32U, 0x01U, 0xF4U };

    if (call->length != 2U)
    {
        return WRONG_LENGTH;
    }
    if ((call->sub < 1U) || (call->sub > 3U))
    {
        return NO_SUBFUNCTION;
    }
    diag->session = call->sub;
    diag->unlocked = 0U;
    diag->loading = 0U;
    diag->loaded = 0U;
    Diag_PutByte(call, call->sub);
    Diag_Put(call, timing, sizeof(timing));
    return 0U;
}

static uint8_t Diag_Reset(Diag *diag, DiagCall *call)
{
    if (call->length != 2U)
    {
        return WRONG_LENGTH;
    }
    if ((call->sub < 1U) || (call->sub > 3U))
    {
        return NO_SUBFUNCTION;
    }
    diag->reset_wanted = 1U;
    Diag_PutByte(call, call->sub);
    return 0U;
}

static uint8_t Diag_ClearCodes(Diag *diag, DiagCall *call)
{
    uint32_t group;
    uint32_t found = 0U;
    uint32_t i;

    if (call->length != 4U)
    {
        return WRONG_LENGTH;
    }
    group = Diag_Big(&call->data[1], 3U);
    for (i = 0U; i < DIAG_CODES; i++)
    {
        if ((diag->codes[i].used != 0U) &&
            ((group == 0xFFFFFFU) || (group == diag->codes[i].code)))
        {
            diag->codes[i].used = 0U;
            found++;
        }
    }
    return ((found == 0U) && (group != 0xFFFFFFU)) ? OUT_OF_RANGE : 0U;
}

static uint8_t Diag_ReadCodes(Diag *diag, DiagCall *call)
{
    uint8_t what;
    uint32_t found = 0U;
    uint32_t i;

    if (call->length < 2U)
    {
        return WRONG_LENGTH;
    }
    what = call->data[1];
    if ((what != 1U) && (what != 2U) && (what != 10U))
    {
        return NO_SUBFUNCTION;
    }
    if ((what != 10U) && (call->length != 3U))
    {
        return WRONG_LENGTH;
    }
    Diag_PutByte(call, what);
    Diag_PutByte(call, 0xFFU);
    for (i = 0U; i < DIAG_CODES; i++)
    {
        const DiagCode *entry = &diag->codes[i];

        if ((entry->used == 0U) ||
            ((what != 10U) && ((entry->status & call->data[2]) == 0U)))
        {
            continue;
        }
        found++;
        if (what != 1U)
        {
            Diag_PutBig(&call->out[call->out_length], entry->code, 3U);
            call->out_length += 3U;
            Diag_PutByte(call, entry->status);
        }
    }
    if (what == 1U)
    {
        Diag_PutByte(call, 1U);
        Diag_PutByte(call, found >> 8);
        Diag_PutByte(call, found);
    }
    return 0U;
}

static uint8_t Diag_ReadData(Diag *diag, DiagCall *call)
{
    uint32_t i;

    if ((call->length < 3U) || ((call->length % 2U) == 0U))
    {
        return WRONG_LENGTH;
    }
    for (i = 1U; i < call->length; i += 2U)
    {
        uint32_t number = Diag_Big(&call->data[i], 2U);
        const DiagData *entry = Diag_FindData(diag, number);

        if ((call->out_length + 2U + DIAG_DATA_LENGTH) > (DIAG_MESSAGE - 1U))
        {
            return TOO_LONG;
        }
        if (number == SESSION_DID)
        {
            Diag_Put(call, &call->data[i], 2U);
            Diag_PutByte(call, diag->session);
        }
        else if (entry != NULL)
        {
            Diag_Put(call, &call->data[i], 2U);
            Diag_Put(call, entry->value, entry->length);
        }
    }
    return (call->out_length == 0U) ? OUT_OF_RANGE : 0U;
}

static uint8_t Diag_WriteData(Diag *diag, DiagCall *call)
{
    DiagData *entry;

    if (call->length < 4U)
    {
        return WRONG_LENGTH;
    }
    entry = Diag_FindData(diag, Diag_Big(&call->data[1], 2U));
    if ((entry == NULL) || (entry->writable == 0U))
    {
        return OUT_OF_RANGE;
    }
    if (diag->session == 1U)
    {
        return NOT_IN_SESSION;
    }
    if ((call->length - 3U) != entry->length)
    {
        return WRONG_LENGTH;
    }
    memcpy(entry->value, &call->data[3], entry->length);
    Diag_Put(call, &call->data[1], 2U);
    return 0U;
}

static uint8_t Diag_ReadMemory(Diag *diag, DiagCall *call)
{
    uint32_t address;
    uint32_t size;
    uint8_t error = Diag_ParsePlace(&call->data[1], call->length - 1U, &address, &size);
    const uint8_t *source;

    if (error != 0U)
    {
        return error;
    }
    source = Diag_Memory(diag, address, size);
    if (source == NULL)
    {
        return OUT_OF_RANGE;
    }
    if (size > (DIAG_MESSAGE - 1U))
    {
        return TOO_LONG;
    }
    Diag_Put(call, source, size);
    return 0U;
}

static uint8_t Diag_Unlock(Diag *diag, DiagCall *call)
{
    static const uint8_t open[4] = { 0U, 0U, 0U, 0U };

    if (diag->session == 1U)
    {
        return NOT_IN_SESSION;
    }
    Diag_PutByte(call, call->sub);
    if ((call->sub & 1U) != 0U)
    {
        Diag_Put(call, (diag->unlocked != 0U) ? open : diag_seed, sizeof(open));
        return 0U;
    }
    if (Diag_KeyFits(&call->data[2], call->length - 2U) == 0U)
    {
        return WRONG_KEY;
    }
    diag->unlocked = 1U;
    return 0U;
}

static uint8_t Diag_Switch(Diag *diag, DiagCall *call)
{
    if (diag->session == 1U)
    {
        return NOT_IN_SESSION;
    }
    Diag_PutByte(call, call->sub);
    return 0U;
}

static uint8_t Diag_TesterPresent(DiagCall *call)
{
    if (call->length != 2U)
    {
        return WRONG_LENGTH;
    }
    if (call->sub != 0U)
    {
        return NO_SUBFUNCTION;
    }
    Diag_PutByte(call, 0U);
    return 0U;
}

/* Its update: erase, load, check. */
static uint8_t Diag_MayUpdate(const Diag *diag)
{
    if (diag->session != 2U)
    {
        return NOT_IN_SESSION;
    }
    return (diag->unlocked == 0U) ? LOCKED : 0U;
}

static uint8_t Diag_Routine(Diag *diag, DiagCall *call)
{
    uint8_t error = Diag_MayUpdate(diag);
    uint32_t number;
    uint32_t address;
    uint32_t size;
    uint8_t *target;

    if (error != 0U)
    {
        return error;
    }
    if (call->length < 4U)
    {
        return WRONG_LENGTH;
    }
    if (call->sub != 1U)
    {
        return NO_SUBFUNCTION;
    }
    number = Diag_Big(&call->data[2], 2U);
    Diag_PutByte(call, call->sub);
    Diag_Put(call, &call->data[2], 2U);

    if (number == ROUTINE_ERASE)
    {
        error = Diag_ParsePlace(&call->data[4], call->length - 4U, &address, &size);
        if (error != 0U)
        {
            return error;
        }
        target = Diag_Memory(diag, address, size);
        if (target == NULL)
        {
            return OUT_OF_RANGE;
        }
        memset(target, 0xFF, size);
        diag->loading = 0U;
        diag->loaded = 0U;
        Diag_PutByte(call, 0U);
        return 0U;
    }
    if (number == ROUTINE_CHECK)
    {
        uint8_t good;

        if (diag->loaded == 0U)
        {
            return WRONG_ORDER;
        }
        size = diag->load_end - diag->load_start;
        good = ((call->length == 8U) &&
                (Diag_Crc32(Diag_Memory(diag, diag->load_start, size), size) ==
                 Diag_Big(&call->data[4], 4U))) ? 1U : 0U;
        if ((good != 0U) && (diag->loaded == 1U))
        {
            diag->updates++;
            diag->loaded = 2U;  /* verified; repeated checks are idempotent */
        }
        Diag_PutByte(call, (good != 0U) ? 0U : 1U);
        return 0U;
    }
    return OUT_OF_RANGE;
}

static uint8_t Diag_LoadBegin(Diag *diag, DiagCall *call)
{
    uint8_t error = Diag_MayUpdate(diag);
    uint32_t address;
    uint32_t size;

    if (error != 0U)
    {
        return error;
    }
    if (call->length < 3U)
    {
        return WRONG_LENGTH;
    }
    error = Diag_ParsePlace(&call->data[2], call->length - 2U, &address, &size);
    if (error != 0U)
    {
        return error;
    }
    if ((size == 0U) || (Diag_Memory(diag, address, size) == NULL))
    {
        return OUT_OF_RANGE;
    }
    diag->load_start = address;
    diag->load_address = address;
    diag->load_end = address + size;
    diag->load_block = 1U;
    diag->loading = 1U;
    diag->loaded = 0U;
    Diag_PutByte(call, 0x20U);
    Diag_PutByte(call, DIAG_BLOCK >> 8);
    Diag_PutByte(call, DIAG_BLOCK & 0xFFU);
    return 0U;
}

static uint8_t Diag_LoadBlock(Diag *diag, DiagCall *call)
{
    uint32_t size;
    uint8_t error = Diag_MayUpdate(diag);

    if (error != 0U)
    {
        return error;
    }
    if (call->length < 3U)
    {
        return WRONG_LENGTH;
    }
    if (diag->loading == 0U)
    {
        return WRONG_ORDER;
    }
    size = call->length - 2U;
    Diag_PutByte(call, call->data[1]);
    if ((diag->load_block > 1U) &&
        (call->data[1] == (uint8_t)(diag->load_block - 1U)))
    {
        return 0U;             /* sent again, stored already */
    }
    if (call->data[1] != (uint8_t)diag->load_block)
    {
        return WRONG_BLOCK;
    }
    if ((call->length > DIAG_BLOCK) || (size > (diag->load_end - diag->load_address)))
    {
        return OUT_OF_RANGE;
    }
    memcpy(Diag_Memory(diag, diag->load_address, size), &call->data[2], size);
    diag->load_address += size;
    diag->load_block++;
    return 0U;
}

static uint8_t Diag_LoadEnd(Diag *diag, const DiagCall *call)
{
    uint8_t error = Diag_MayUpdate(diag);
    if (error != 0U)
    {
        return error;
    }
    if (call->length != 1U)
    {
        return WRONG_LENGTH;
    }
    if ((diag->loading == 0U) || (diag->load_address != diag->load_end))
    {
        return WRONG_ORDER;
    }
    diag->loading = 0U;
    diag->loaded = 1U;
    return 0U;
}

static uint8_t Diag_Serve(Diag *diag, DiagCall *call)
{
    switch (call->data[0])
    {
    case 0x10U: return Diag_Session(diag, call);
    case 0x11U: return Diag_Reset(diag, call);
    case 0x14U: return Diag_ClearCodes(diag, call);
    case 0x19U: return Diag_ReadCodes(diag, call);
    case 0x22U: return Diag_ReadData(diag, call);
    case 0x23U: return Diag_ReadMemory(diag, call);
    case 0x27U: return Diag_Unlock(diag, call);
    case 0x28U:
    case 0x85U: return Diag_Switch(diag, call);
    case 0x2EU: return Diag_WriteData(diag, call);
    case 0x31U: return Diag_Routine(diag, call);
    case 0x34U: return Diag_LoadBegin(diag, call);
    case 0x36U: return Diag_LoadBlock(diag, call);
    case 0x37U: return Diag_LoadEnd(diag, call);
    case 0x3EU: return Diag_TesterPresent(call);
    default:    return NO_SERVICE;
    }
}

static uint8_t Diag_HasSubfunction(uint8_t service)
{
    return ((service == 0x10U) || (service == 0x11U) || (service == 0x27U) ||
            (service == 0x28U) || (service == 0x31U) || (service == 0x3EU) ||
            (service == 0x85U)) ? 1U : 0U;
}

/* The next fault for this service, counted down. */
static DiagFault Diag_TakeFault(Diag *diag, uint8_t service)
{
    DiagFault none;
    uint32_t i;

    for (i = 0U; i < DIAG_FAULTS; i++)
    {
        DiagFault *entry = &diag->faults[i];

        if ((entry->kind != DIAG_FAULT_NONE) && (entry->service == service))
        {
            DiagFault fault = *entry;

            if ((entry->limited != 0U) && (--entry->left == 0U))
            {
                memmove(entry, entry + 1, (DIAG_FAULTS - 1U - i) * sizeof(*entry));
                memset(&diag->faults[DIAG_FAULTS - 1U], 0, sizeof(*entry));
            }
            return fault;
        }
    }
    memset(&none, 0, sizeof(none));
    return none;
}

/* A complete request is in rx. */
static void Diag_Answer(Diag *diag, uint32_t length, uint64_t now_ns)
{
    DiagCall call;
    DiagFault fault;
    uint8_t service = diag->rx[0];
    uint8_t has_sub = Diag_HasSubfunction(service);
    uint8_t quiet = 0U;
    uint8_t error = 0U;

    diag->requests++;
    diag->last_ns = now_ns;
    fault = Diag_TakeFault(diag, service);
    if (fault.kind == DIAG_FAULT_SILENT)
    {
        return;
    }

    memset(&call, 0, sizeof(call));
    call.data = diag->rx;
    call.length = length;
    call.out = &diag->tx[1];
    if (fault.kind == DIAG_FAULT_REFUSE)
    {
        error = fault.code;
    }
    else if ((has_sub != 0U) && (length < 2U))
    {
        error = WRONG_LENGTH;
    }
    else
    {
        if (has_sub != 0U)
        {
            quiet = diag->rx[1] & 0x80U;
            call.sub = diag->rx[1] & 0x7FU;
        }
        error = Diag_Serve(diag, &call);
    }

    if (error != 0U)
    {
        diag->tx[0] = 0x7FU;
        diag->tx[1] = service;
        diag->tx[2] = error;
        diag->tx_length = 3U;
    }
    else if ((quiet != 0U) && (fault.kind == DIAG_FAULT_NONE))
    {
        if (diag->reset_wanted != 0U)
        {
            Diag_Start(diag);
            diag->silent_until_ns = now_ns + DIAG_RESET_NS;
        }
        return;
    }
    else
    {
        diag->tx[0] = (uint8_t)(service + 0x40U);
        diag->tx_length = 1U + call.out_length;
    }
    diag->tx_done = 0U;
    diag->tx_wait = 0U;
    diag->tx_due_ns = now_ns + ((uint64_t)fault.late_us * 1000U);
    diag->busy_service = (fault.kind == DIAG_FAULT_LATE) ? service : 0U;
    diag->busy_due_ns = now_ns;
}

/* ------------------------------------------------------------------------ */
/* ISO-TP                                                                   */
/* ------------------------------------------------------------------------ */

static void Diag_OnFlowControl(Diag *diag, const TrafficFrame *frame, uint64_t now_ns)
{
    uint32_t gap = frame->data[2];

    if ((diag->tx_length == 0U) || (diag->tx_wait == 0U) || (frame->length < 3U))
    {
        return;
    }
    if (frame->data[0] == 0x31U)
    {
        diag->tx_limit_ns = now_ns + DIAG_TIMEOUT_NS;
        return;
    }
    if (frame->data[0] != 0x30U)
    {
        diag->tx_length = 0U;      /* the tester has no room */
        return;
    }
    diag->tx_wait = 0U;
    diag->tx_block = frame->data[1];
    diag->tx_due_ns = now_ns;
    if ((gap >= 0xF1U) && (gap <= 0xF9U))
    {
        diag->tx_gap_ns = (gap - 0xF0U) * 100000U;
    }
    else
    {
        diag->tx_gap_ns = ((gap <= 0x7FU) ? gap : 0x7FU) * 1000000U;
    }
}

static void Diag_OnRequestFrame(Diag *diag, const TrafficFrame *frame, uint64_t now_ns)
{
    const uint8_t *data = frame->data;
    uint32_t length;
    uint32_t header;

    if (frame->length == 0U)
    {
        return;
    }
    if ((data[0] >> 4) == 3U)
    {
        Diag_OnFlowControl(diag, frame, now_ns);
        return;
    }
    if (diag->tx_length != 0U)
    {
        return;                    /* still busy with the last request */
    }

    switch (data[0] >> 4)
    {
    case 0U:
        header = ((data[0] == 0U) && (frame->length > 8U)) ? 2U : 1U;
        length = (header == 2U) ? data[1] : data[0];
        if ((length != 0U) && ((length + header) <= frame->length))
        {
            memcpy(diag->rx, &data[header], length);
            diag->rx_length = 0U;
            Diag_Answer(diag, length, now_ns);
        }
        break;

    case 1U:
        length = ((uint32_t)(data[0] & 15U) << 8) | ((frame->length > 1U) ? data[1] : 0U);
        diag->rx_length = 0U;
        if (length == 0U)
        {
            diag->flow = 0x32U;    /* more than 4095 bytes */
        }
        else if ((frame->length >= 8U) && (length > (frame->length - 2U)))
        {
            memcpy(diag->rx, &data[2], frame->length - 2U);
            diag->rx_have = frame->length - 2U;
            diag->rx_length = length;
            diag->rx_sequence = 1U;
            diag->rx_limit_ns = now_ns + DIAG_TIMEOUT_NS;
            diag->flow = 0x30U;
        }
        break;

    case 2U:
        if (diag->rx_length == 0U)
        {
            break;
        }
        if (((data[0] & 15U) != diag->rx_sequence) || (now_ns > diag->rx_limit_ns))
        {
            diag->rx_length = 0U;  /* a frame is missing: drop the request */
            break;
        }
        length = diag->rx_length - diag->rx_have;
        if (length > (frame->length - 1U))
        {
            length = frame->length - 1U;
        }
        memcpy(&diag->rx[diag->rx_have], &data[1], length);
        diag->rx_have += length;
        diag->rx_sequence = (diag->rx_sequence + 1U) & 15U;
        diag->rx_limit_ns = now_ns + DIAG_TIMEOUT_NS;
        if (diag->rx_have == diag->rx_length)
        {
            length = diag->rx_length;
            diag->rx_length = 0U;
            Diag_Answer(diag, length, now_ns);
        }
        break;

    default:
        break;
    }
}

/* Fills up to a length that CAN has, at least 8 bytes for ISO-TP. */
static void Diag_Finish(const Diag *diag, TrafficFrame *frame, uint32_t length,
                        uint32_t least, uint8_t filler)
{
    uint8_t dlc;

    while ((length < least) || (Traffic_LengthToDlc(length, &dlc) == 0U))
    {
        frame->data[length++] = filler;
    }
    frame->dlc = dlc;
    frame->length = (uint8_t)length;
    frame->fd = diag->fd;
    frame->brs = diag->brs;
}

static void Diag_SendPart(Diag *diag, uint64_t now_ns, TrafficFrame *frame)
{
    uint32_t room = (diag->fd != 0U) ? 64U : 8U;
    uint32_t left = diag->tx_length - diag->tx_done;
    uint32_t header;
    uint32_t part;

    if (diag->tx_done != 0U)
    {
        frame->data[0] = (uint8_t)(0x20U | diag->tx_sequence);
        diag->tx_sequence = (diag->tx_sequence + 1U) & 15U;
        header = 1U;
        diag->tx_due_ns = now_ns + diag->tx_gap_ns;
        if ((diag->tx_block != 0U) && (--diag->tx_block == 0U))
        {
            diag->tx_wait = 1U;
        }
    }
    else if (left <= 7U)
    {
        frame->data[0] = (uint8_t)left;
        header = 1U;
    }
    else if (left <= (room - 2U))
    {
        frame->data[0] = 0U;
        frame->data[1] = (uint8_t)left;
        header = 2U;
    }
    else
    {
        frame->data[0] = (uint8_t)(0x10U | (left >> 8));
        frame->data[1] = (uint8_t)left;
        header = 2U;
        diag->tx_sequence = 1U;
        diag->tx_wait = 1U;
    }
    part = (left < (room - header)) ? left : (room - header);
    memcpy(&frame->data[header], &diag->tx[diag->tx_done], part);
    diag->tx_done += part;
    diag->tx_limit_ns = now_ns + DIAG_TIMEOUT_NS;
    Diag_Finish(diag, frame, header + part, 8U, DIAG_PADDING);
    if (diag->tx_done == diag->tx_length)
    {
        diag->tx_length = 0U;
        diag->last_ns = now_ns;
        if (diag->reset_wanted != 0U)
        {
            Diag_Start(diag);
            diag->silent_until_ns = now_ns + DIAG_RESET_NS;
        }
    }
}

/* ------------------------------------------------------------------------ */
/* XCP                                                                      */
/* ------------------------------------------------------------------------ */

static void Diag_XcpError(Diag *diag, uint8_t code)
{
    diag->xcp_answer[0] = 0xFEU;
    diag->xcp_answer[1] = code;
    diag->xcp_length = 2U;
}

static void Diag_OnXcpFrame(Diag *diag, const TrafficFrame *frame)
{
    const uint8_t *data = frame->data;       /* zeros behind its end */
    uint8_t *answer = diag->xcp_answer;
    uint32_t most = (diag->fd != 0U) ? 64U : 8U;
    uint8_t *memory;

    if ((frame->length == 0U) || (diag->xcp_length != 0U) ||
        ((data[0] != 0xFFU) && (diag->xcp_connected == 0U)))
    {
        return;
    }
    memset(answer, 0, sizeof(diag->xcp_answer));
    answer[0] = 0xFFU;
    diag->xcp_length = 1U;

    switch (data[0])
    {
    case 0xFFU:                              /* CONNECT: calibration, seed and key */
        diag->xcp_connected = 1U;
        diag->xcp_locked = 1U;
        answer[1] = 0x05U;
        answer[2] = 0x80U;
        answer[3] = (uint8_t)most;
        answer[4] = (uint8_t)most;
        answer[6] = 1U;
        answer[7] = 1U;
        diag->xcp_length = 8U;
        break;

    case 0xFEU:                              /* DISCONNECT */
        diag->xcp_connected = 0U;
        break;

    case 0xFDU:                              /* GET_STATUS */
        answer[2] = diag->xcp_locked;
        diag->xcp_length = 6U;
        break;

    case 0xFCU:                              /* SYNCH */
        break;

    case 0xF8U:                              /* GET_SEED */
        answer[1] = (diag->xcp_locked != 0U) ? 4U : 0U;
        memcpy(&answer[2], diag_seed, sizeof(diag_seed));
        diag->xcp_length = 6U;
        break;

    case 0xF7U:                              /* UNLOCK */
        if ((data[1] > 6U) || (Diag_KeyFits(&data[2], data[1]) == 0U))
        {
            diag->xcp_connected = 0U;
            Diag_XcpError(diag, 0x25U);
            break;
        }
        diag->xcp_locked = 0U;
        diag->xcp_length = 2U;
        break;

    case 0xF6U:                              /* SET_MTA */
        diag->xcp_address = Diag_Little(&data[4]);
        break;

    case 0xF4U:                              /* SHORT_UPLOAD */
    case 0xF5U:                              /* UPLOAD */
        if (data[0] == 0xF4U)
        {
            diag->xcp_address = Diag_Little(&data[4]);
        }
        if ((data[1] == 0U) || (data[1] > (most - 1U)))
        {
            Diag_XcpError(diag, 0x22U);
            break;
        }
        memory = Diag_Memory(diag, diag->xcp_address, data[1]);
        if (memory == NULL)
        {
            Diag_XcpError(diag, 0x24U);
            break;
        }
        memcpy(&answer[1], memory, data[1]);
        diag->xcp_address += data[1];
        diag->xcp_length = (uint8_t)(1U + data[1]);
        break;

    case 0xF0U:                              /* DOWNLOAD */
        if (diag->xcp_locked != 0U)
        {
            Diag_XcpError(diag, 0x25U);
            break;
        }
        if ((data[1] == 0U) || (data[1] > (most - 2U)) || (frame->length < (2U + data[1])))
        {
            Diag_XcpError(diag, 0x22U);
            break;
        }
        memory = Diag_Memory(diag, diag->xcp_address, data[1]);
        if (memory == NULL)
        {
            Diag_XcpError(diag, 0x24U);
            break;
        }
        memcpy(memory, &data[2], data[1]);
        diag->xcp_address += data[1];
        break;

    case 0xEBU:                              /* SET_CAL_PAGE */
        diag->xcp_page = data[3];
        break;

    case 0xEAU:                              /* GET_CAL_PAGE */
        answer[3] = diag->xcp_page;
        diag->xcp_length = 4U;
        break;

    default:
        Diag_XcpError(diag, 0x20U);
        break;
    }
}

/* ------------------------------------------------------------------------ */
/* Running                                                                  */
/* ------------------------------------------------------------------------ */

void Diag_Start(Diag *diag)
{
    diag->session = 1U;
    diag->unlocked = 0U;
    diag->loading = 0U;
    diag->loaded = 0U;
    diag->reset_wanted = 0U;
    diag->silent_until_ns = 0U;
    diag->rx_length = 0U;
    diag->tx_length = 0U;
    diag->busy_service = 0U;
    diag->flow = 0U;
    diag->xcp_connected = 0U;
    diag->xcp_length = 0U;
}

uint8_t Diag_IsOwn(const Diag *diag, const TrafficFrame *frame)
{
    if ((diag->enabled == 0U) || (frame->remote != 0U))
    {
        return 0U;
    }
    return (((frame->id == diag->answer_id) && (frame->extended == diag->extended)) ||
            ((diag->xcp_enabled != 0U) && (frame->id == diag->xcp_answer_id) &&
             (frame->extended == diag->xcp_extended))) ? 1U : 0U;
}

uint8_t Diag_OnFrame(Diag *diag, const TrafficFrame *frame, uint64_t now_ns)
{
    uint8_t request;

    if ((diag->enabled == 0U) || (frame->remote != 0U))
    {
        return 0U;
    }
    request = ((frame->id == diag->request_id) &&
               (frame->extended == diag->extended)) ? 1U : 0U;
    if ((request == 0U) &&
        ((diag->xcp_enabled == 0U) || (frame->id != diag->xcp_request_id) ||
         (frame->extended != diag->xcp_extended)))
    {
        return 0U;
    }
    if (now_ns < diag->silent_until_ns)
    {
        return 1U;
    }
    if (request != 0U)
    {
        if (now_ns > diag->rx_limit_ns)
        {
            diag->rx_length = 0U;            /* the rest never came */
        }
        if ((diag->session != 1U) && (diag->tx_length == 0U) && (diag->rx_length == 0U) &&
            ((now_ns - diag->last_ns) > DIAG_SESSION_NS))
        {
            diag->session = 1U;
            diag->unlocked = 0U;
            diag->loading = 0U;
            diag->loaded = 0U;
        }
        Diag_OnRequestFrame(diag, frame, now_ns);
    }
    else
    {
        Diag_OnXcpFrame(diag, frame);
    }
    return 1U;
}

uint8_t Diag_NextFrame(Diag *diag, uint64_t now_ns, TrafficFrame *frame)
{
    if (diag->enabled == 0U)
    {
        return 0U;
    }
    memset(frame, 0, sizeof(*frame));

    if ((diag->xcp_enabled != 0U) && (diag->xcp_length != 0U))
    {
        frame->id = diag->xcp_answer_id;
        frame->extended = diag->xcp_extended;
        memcpy(frame->data, diag->xcp_answer, diag->xcp_length);
        Diag_Finish(diag, frame, diag->xcp_length, 1U, 0U);
        diag->xcp_length = 0U;
        return 1U;
    }

    frame->id = diag->answer_id;
    frame->extended = diag->extended;
    if (diag->flow != 0U)
    {
        frame->data[0] = diag->flow;         /* all at once, no pauses */
        diag->flow = 0U;
        Diag_Finish(diag, frame, 3U, 8U, DIAG_PADDING);
        return 1U;
    }
    if (diag->tx_length == 0U)
    {
        return 0U;
    }
    if (diag->tx_wait != 0U)
    {
        if (now_ns > diag->tx_limit_ns)
        {
            diag->tx_length = 0U;            /* the tester has gone */
        }
        return 0U;
    }
    if (now_ns >= diag->tx_due_ns)
    {
        diag->busy_service = 0U;
        Diag_SendPart(diag, now_ns, frame);
        return 1U;
    }
    if ((diag->busy_service != 0U) && (now_ns >= diag->busy_due_ns))
    {
        diag->busy_due_ns += DIAG_PENDING_NS;
        frame->data[0] = 3U;
        frame->data[1] = 0x7FU;
        frame->data[2] = diag->busy_service;
        frame->data[3] = 0x78U;
        Diag_Finish(diag, frame, 4U, 8U, DIAG_PADDING);
        return 1U;
    }
    return 0U;
}
