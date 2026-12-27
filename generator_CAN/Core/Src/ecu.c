#include "ecu.h"

#include <stdio.h>
#include <string.h>

#define ECU_LINE_SIZE       192U
#define ECU_MAX_TOKENS      10U
#define ECU_CYCLE_MIN_US    1000U
#define ECU_ID_STD_MAX      0x7FFU
#define ECU_ID_EXT_MAX      0x1FFFFFFFU

static const char error_field[] = "a signal is <start>|<bits>@<1 or 0><+ or ->, e.g. 8|16@1+";
static const char error_fit[] = "the signal does not fit in the message";
static const char error_message[] = "no such message, define it first with ecu msg";
static const char error_time[] = "a time is e.g. 500us, 20ms or 1s, up to 60s";
static const char error_value[] = "the value does not fit in the signal";
static const char error_times[] = "the number of times must be 1 or more";
static const char error_id[] = "the ID is hex, 0 to 1fffffff, x at the end = 29-bit";
static const char error_own_id[] = "the ECU can't react to an ID that it sends itself";
static const char error_fd[] = "a CAN FD message needs 'can fd ...' first";
static const char error_running[] = "the ECU is not running";

static const char usage_ecu[] =
    "ecu clear|msg|cycle|counter|copy|set|answer|diag|start|stop|restart|fault|status";
static const char usage_msg[] = "ecu msg <0..15> <hex id> classic|fd|brs <hex data or ->";
static const char usage_cycle[] = "ecu cycle <msg> <time, 1ms or more>|off";
static const char usage_counter[] = "ecu counter <msg> <signal>|off";
static const char usage_copy[] = "ecu copy <hex id> <signal> <msg> <signal>";
static const char usage_set[] =
    "ecu set <hex id> <signal> =|!=|<|<=|>|>= <value> <msg> <signal> <value>";
static const char usage_answer[] =
    "ecu answer <hex id> <msg> <time> [<signal> =|!=|<|<=|>|>= <value>]";
static const char usage_restart[] = "ecu restart <time without power>";
static const char usage_fault[] =
    "ecu fault <msg> off|missing [<times>]|late <time> [<times>]|"
    "wrong <signal> <value> [<times>]";

/* ------------------------------------------------------------------------ */
/* Signals                                                                  */
/* ------------------------------------------------------------------------ */

/* Bit numbers as in a DBC: byte * 8 + bit, bit 0 = lowest of its byte. */
static uint32_t Ecu_NextBit(const EcuField *field, uint32_t bit)
{
    if (field->intel != 0U)
    {
        return bit + 1U;
    }
    return ((bit % 8U) == 0U) ? (bit + 15U) : (bit - 1U);
}

static uint8_t Ecu_FieldFits(const EcuField *field, uint32_t length)
{
    uint32_t last;

    if (field->intel != 0U)
    {
        last = field->start + field->length - 1U;
    }
    else
    {
        /* Counted from the highest bit of byte 0. */
        last = ((field->start / 8U) * 8U) + (7U - (field->start % 8U)) +
               field->length - 1U;
    }
    return (last < (length * 8U)) ? 1U : 0U;
}

static uint64_t Ecu_Get(const uint8_t *data, const EcuField *field)
{
    uint64_t value = 0U;
    uint32_t bit = field->start;
    uint32_t i;

    for (i = 0U; i < field->length; i++)
    {
        uint64_t one = (data[bit / 8U] >> (bit % 8U)) & 1U;

        value |= one << ((field->intel != 0U) ? i : (field->length - 1U - i));
        bit = Ecu_NextBit(field, bit);
    }

    if ((field->is_signed != 0U) && (field->length < 64U) &&
        (((value >> (field->length - 1U)) & 1U) != 0U))
    {
        value |= ~0ULL << field->length;
    }
    return value;
}

static void Ecu_Put(uint8_t *data, const EcuField *field, uint64_t value)
{
    uint32_t bit = field->start;
    uint32_t i;

    for (i = 0U; i < field->length; i++)
    {
        uint8_t mask = (uint8_t)(1U << (bit % 8U));

        if (((value >> ((field->intel != 0U) ? i : (field->length - 1U - i))) & 1U) != 0U)
        {
            data[bit / 8U] |= mask;
        }
        else
        {
            data[bit / 8U] &= (uint8_t)~mask;
        }
        bit = Ecu_NextBit(field, bit);
    }
}

static uint8_t Ecu_Compare(uint64_t a, EcuOperator op, uint64_t b, uint8_t is_signed)
{
    uint8_t less = (is_signed != 0U) ? ((int64_t)a < (int64_t)b) : (a < b);

    switch (op)
    {
    case ECU_OP_EQ: return (a == b) ? 1U : 0U;
    case ECU_OP_NE: return (a != b) ? 1U : 0U;
    case ECU_OP_LT: return less;
    case ECU_OP_LE: return ((less != 0U) || (a == b)) ? 1U : 0U;
    case ECU_OP_GT: return ((less == 0U) && (a != b)) ? 1U : 0U;
    case ECU_OP_GE: return (less == 0U) ? 1U : 0U;
    default:        return 1U;
    }
}

/* ------------------------------------------------------------------------ */
/* Parsing                                                                  */
/* ------------------------------------------------------------------------ */

/* Cuts the line at the spaces. Returns 0 when there are too many words. */
static uint32_t Ecu_Split(char *line, char *tokens[ECU_MAX_TOKENS])
{
    uint32_t count = 0U;

    while (*line != '\0')
    {
        if (*line == ' ')
        {
            *line++ = '\0';
            continue;
        }
        if (count >= ECU_MAX_TOKENS)
        {
            return 0U;
        }
        tokens[count++] = line;
        while ((*line != '\0') && (*line != ' '))
        {
            line++;
        }
    }
    return count;
}

/* Decimal digits, at most max. Moves *text behind them. */
static uint8_t Ecu_ReadDecimal(const char **text, uint64_t max, uint64_t *value)
{
    const char *start = *text;

    *value = 0U;
    while ((**text >= '0') && (**text <= '9'))
    {
        uint32_t digit = (uint32_t)(**text - '0');

        if ((digit > max) || (*value > ((max - digit) / 10U)))
        {
            return 0U;
        }
        *value = (*value * 10U) + digit;
        (*text)++;
    }
    return (*text != start) ? 1U : 0U;
}

static uint8_t Ecu_ParseCount(const char *text, uint32_t max, uint32_t *value)
{
    uint64_t parsed;

    if ((Ecu_ReadDecimal(&text, max, &parsed) == 0U) || (*text != '\0'))
    {
        return 0U;
    }
    *value = (uint32_t)parsed;
    return 1U;
}

static uint8_t Ecu_ParseField(const char *text, EcuField *field)
{
    uint64_t start;
    uint64_t length;

    if ((Ecu_ReadDecimal(&text, 511U, &start) == 0U) || (*text++ != '|') ||
        (Ecu_ReadDecimal(&text, 64U, &length) == 0U) || (length == 0U) ||
        (*text++ != '@') ||
        ((text[0] != '0') && (text[0] != '1')) ||
        ((text[1] != '+') && (text[1] != '-')) || (text[2] != '\0'))
    {
        return 0U;
    }

    field->start = (uint16_t)start;
    field->length = (uint8_t)length;
    field->intel = (text[0] == '1') ? 1U : 0U;
    field->is_signed = (text[1] == '-') ? 1U : 0U;
    return 1U;
}

/* Raw value of a signal, decimal. Negative only for a signed signal. */
static uint8_t Ecu_ParseValue(const char *text, const EcuField *field, uint64_t *value)
{
    uint8_t negative = (*text == '-') ? 1U : 0U;
    uint64_t max = (field->length == 64U) ? ~0ULL : ((1ULL << field->length) - 1U);

    if (field->is_signed != 0U)
    {
        max = (max >> 1U) + negative;
    }
    else if (negative != 0U)
    {
        return 0U;
    }

    text += negative;
    if ((Ecu_ReadDecimal(&text, max, value) == 0U) || (*text != '\0'))
    {
        return 0U;
    }
    if (negative != 0U)
    {
        *value = 0U - *value;
    }
    return 1U;
}

static int32_t Ecu_HexDigit(char ch)
{
    if ((ch >= '0') && (ch <= '9'))
    {
        return ch - '0';
    }
    return ((ch >= 'a') && (ch <= 'f')) ? (ch - 'a' + 10) : -1;
}

static uint8_t Ecu_ParseId(const char *text, uint32_t *id, uint8_t *extended)
{
    const char *start = text;

    *id = 0U;
    while (Ecu_HexDigit(*text) >= 0)
    {
        if (*id > (ECU_ID_EXT_MAX >> 4U))
        {
            return 0U;
        }
        *id = (*id << 4U) | (uint32_t)Ecu_HexDigit(*text);
        text++;
    }
    if (text == start)
    {
        return 0U;
    }

    *extended = (*id > ECU_ID_STD_MAX) ? 1U : 0U;
    if (*text == 'x')
    {
        *extended = 1U;
        text++;
    }
    return (*text == '\0') ? 1U : 0U;
}

static uint8_t Ecu_ParseOperator(const char *text, EcuOperator *op)
{
    static const char *const names[] = { "", "=", "!=", "<", "<=", ">", ">=" };
    uint32_t i;

    for (i = 1U; i < (sizeof(names) / sizeof(names[0])); i++)
    {
        if (strcmp(text, names[i]) == 0)
        {
            *op = (EcuOperator)i;
            return 1U;
        }
    }
    return 0U;
}

/* A message that was defined, or NULL. */
static EcuMessage *Ecu_ParseMessage(Ecu *ecu, const char *text, uint8_t *number)
{
    uint32_t value;

    if ((Ecu_ParseCount(text, ECU_MESSAGES - 1U, &value) == 0U) ||
        (ecu->messages[value].used == 0U))
    {
        return NULL;
    }
    *number = (uint8_t)value;
    return &ecu->messages[value];
}

/* The commands below return NULL when all is well, else what is wrong. They
 * change the table only when all is well. */

static const char *Ecu_ParseTarget(Ecu *ecu, const char *message, const char *field,
                                   uint8_t *number, EcuField *target)
{
    const EcuMessage *found = Ecu_ParseMessage(ecu, message, number);

    if (found == NULL)
    {
        return error_message;
    }
    if (Ecu_ParseField(field, target) == 0U)
    {
        return error_field;
    }
    return (Ecu_FieldFits(target, found->frame.length) != 0U) ? NULL : error_fit;
}

static const char *Ecu_CommandMessage(Ecu *ecu, char **arg, uint32_t count, uint8_t bus_fd)
{
    TrafficFrame frame;
    EcuMessage *message;
    const char *text;
    uint32_t number;
    uint32_t i;

    if ((count != 4U) || (Ecu_ParseCount(arg[0], ECU_MESSAGES - 1U, &number) == 0U))
    {
        return usage_msg;
    }

    memset(&frame, 0, sizeof(frame));
    if (Ecu_ParseId(arg[1], &frame.id, &frame.extended) == 0U)
    {
        return error_id;
    }

    if ((strcmp(arg[2], "fd") == 0) || (strcmp(arg[2], "brs") == 0))
    {
        frame.fd = 1U;
        frame.brs = (arg[2][0] == 'b') ? 1U : 0U;
        if (bus_fd == 0U)
        {
            return error_fd;
        }
    }
    else if (strcmp(arg[2], "classic") != 0)
    {
        return usage_msg;
    }

    if (strcmp(arg[3], "-") != 0)
    {
        for (text = arg[3]; *text != '\0'; text += 2)
        {
            if ((frame.length >= 64U) || (Ecu_HexDigit(text[0]) < 0) ||
                (Ecu_HexDigit(text[1]) < 0))
            {
                return usage_msg;
            }
            frame.data[frame.length++] =
                (uint8_t)((Ecu_HexDigit(text[0]) << 4) | Ecu_HexDigit(text[1]));
        }
    }
    if ((Traffic_LengthToDlc(frame.length, &frame.dlc) == 0U) ||
        ((frame.fd == 0U) && (frame.length > 8U)))
    {
        return "data: 0-8 bytes, with CAN FD also 12 16 20 24 32 48 64";
    }

    message = &ecu->messages[number];
    for (i = 0U; i < ecu->rule_count; i++)
    {
        const EcuRule *rule = &ecu->rules[i];

        if ((rule->id == frame.id) && (rule->extended == frame.extended))
        {
            return error_own_id;
        }
        if ((rule->message == number) && (rule->kind != ECU_RULE_ANSWER) &&
            (Ecu_FieldFits(&rule->target, frame.length) == 0U))
        {
            return error_fit;
        }
    }
    if ((message->used != 0U) &&
        (((message->has_counter != 0U) &&
          (Ecu_FieldFits(&message->counter, frame.length) == 0U)) ||
         ((message->fault.kind == ECU_FAULT_WRONG) &&
          (Ecu_FieldFits(&message->fault.field, frame.length) == 0U))))
    {
        return error_fit;
    }

    message->used = 1U;
    message->frame = frame;
    memcpy(message->initial, frame.data, sizeof(message->initial));
    return NULL;
}

static const char *Ecu_CommandCycle(Ecu *ecu, char **arg, uint32_t count, uint64_t now_ns)
{
    EcuMessage *message;
    uint8_t number;
    uint32_t cycle_us = 0U;

    if (count != 2U)
    {
        return usage_cycle;
    }
    message = Ecu_ParseMessage(ecu, arg[0], &number);
    if (message == NULL)
    {
        return error_message;
    }
    if ((strcmp(arg[1], "off") != 0) &&
        ((Traffic_ParseTime(arg[1], &cycle_us) == 0U) || (cycle_us < ECU_CYCLE_MIN_US)))
    {
        return usage_cycle;
    }

    message->cycle_us = cycle_us;
    message->due_ns = now_ns;
    return NULL;
}

static const char *Ecu_CommandCounter(Ecu *ecu, char **arg, uint32_t count)
{
    EcuField field;
    uint8_t number;
    const char *error;

    if (count != 2U)
    {
        return usage_counter;
    }
    if (strcmp(arg[1], "off") == 0)
    {
        if (Ecu_ParseMessage(ecu, arg[0], &number) == NULL)
        {
            return error_message;
        }
        ecu->messages[number].has_counter = 0U;
        return NULL;
    }

    error = Ecu_ParseTarget(ecu, arg[0], arg[1], &number, &field);
    if (error == NULL)
    {
        ecu->messages[number].counter = field;
        ecu->messages[number].has_counter = 1U;
    }
    return error;
}

static const char *Ecu_ParseCondition(char **arg, EcuRule *rule)
{
    if (Ecu_ParseField(arg[0], &rule->source) == 0U)
    {
        return error_field;
    }
    if (Ecu_ParseOperator(arg[1], &rule->op) == 0U)
    {
        return "compare with = != < <= > >=";
    }
    return (Ecu_ParseValue(arg[2], &rule->source, &rule->compare) != 0U) ?
           NULL : error_value;
}

static const char *Ecu_CommandRule(Ecu *ecu, EcuRuleKind kind, char **arg, uint32_t count)
{
    EcuRule rule;
    const char *error = NULL;
    uint32_t i;

    memset(&rule, 0, sizeof(rule));
    rule.kind = kind;

    if ((kind == ECU_RULE_COPY) && (count != 4U))
    {
        return usage_copy;
    }
    if ((kind == ECU_RULE_SET) && (count != 7U))
    {
        return usage_set;
    }
    if ((kind == ECU_RULE_ANSWER) && (count != 3U) && (count != 6U))
    {
        return usage_answer;
    }

    if (Ecu_ParseId(arg[0], &rule.id, &rule.extended) == 0U)
    {
        return error_id;
    }
    for (i = 0U; i < ECU_MESSAGES; i++)
    {
        if ((ecu->messages[i].used != 0U) && (ecu->messages[i].frame.id == rule.id) &&
            (ecu->messages[i].frame.extended == rule.extended))
        {
            return error_own_id;
        }
    }

    if (kind == ECU_RULE_COPY)
    {
        if (Ecu_ParseField(arg[1], &rule.source) == 0U)
        {
            return error_field;
        }
        error = Ecu_ParseTarget(ecu, arg[2], arg[3], &rule.message, &rule.target);
        if ((error == NULL) && (rule.source.length > rule.target.length))
        {
            error = "the received signal has more bits than the sent one";
        }
    }
    else if (kind == ECU_RULE_SET)
    {
        error = Ecu_ParseCondition(&arg[1], &rule);
        if (error == NULL)
        {
            error = Ecu_ParseTarget(ecu, arg[4], arg[5], &rule.message, &rule.target);
        }
        if ((error == NULL) && (Ecu_ParseValue(arg[6], &rule.target, &rule.value) == 0U))
        {
            error = error_value;
        }
    }
    else
    {
        if (Ecu_ParseMessage(ecu, arg[1], &rule.message) == NULL)
        {
            return error_message;
        }
        if (Traffic_ParseTime(arg[2], &rule.delay_us) == 0U)
        {
            return error_time;
        }
        if (count == 6U)
        {
            error = Ecu_ParseCondition(&arg[3], &rule);
        }
    }

    if (error != NULL)
    {
        return error;
    }
    if (ecu->rule_count >= ECU_RULES)
    {
        return "the table is full, 32 rules";
    }
    ecu->rules[ecu->rule_count++] = rule;
    return NULL;
}

static const char *Ecu_CommandFault(Ecu *ecu, char **arg, uint32_t count)
{
    EcuMessage *message;
    EcuFault fault;
    uint8_t number;
    uint32_t used;

    if (count < 2U)
    {
        return usage_fault;
    }
    message = Ecu_ParseMessage(ecu, arg[0], &number);
    if (message == NULL)
    {
        return error_message;
    }

    memset(&fault, 0, sizeof(fault));
    if ((strcmp(arg[1], "off") == 0) && (count == 2U))
    {
        message->fault = fault;
        return NULL;
    }

    if (strcmp(arg[1], "missing") == 0)
    {
        fault.kind = ECU_FAULT_MISSING;
        used = 2U;
    }
    else if ((strcmp(arg[1], "late") == 0) && (count >= 3U))
    {
        fault.kind = ECU_FAULT_LATE;
        used = 3U;
        if (Traffic_ParseTime(arg[2], &fault.late_us) == 0U)
        {
            return error_time;
        }
    }
    else if ((strcmp(arg[1], "wrong") == 0) && (count >= 4U))
    {
        const char *error = Ecu_ParseTarget(ecu, arg[0], arg[2], &number, &fault.field);

        fault.kind = ECU_FAULT_WRONG;
        used = 4U;
        if (error != NULL)
        {
            return error;
        }
        if (Ecu_ParseValue(arg[3], &fault.field, &fault.value) == 0U)
        {
            return error_value;
        }
    }
    else
    {
        return usage_fault;
    }

    if (count > (used + 1U))
    {
        return usage_fault;
    }
    if (count == (used + 1U))
    {
        fault.limited = 1U;
        if ((Ecu_ParseCount(arg[used], 0xFFFFFFFFU, &fault.left) == 0U) ||
            (fault.left == 0U))
        {
            return error_times;
        }
    }
    message->fault = fault;
    return NULL;
}

static const char *Ecu_CheckStart(const Ecu *ecu, uint8_t bus_fd)
{
    uint32_t used = 0U;
    uint32_t i;

    for (i = 0U; i < ECU_MESSAGES; i++)
    {
        used += ecu->messages[i].used;
        if ((ecu->messages[i].used != 0U) && (ecu->messages[i].frame.fd != 0U) &&
            (bus_fd == 0U))
        {
            return error_fd;
        }
    }
    if ((ecu->diag.enabled != 0U) && (ecu->diag.fd != 0U) && (bus_fd == 0U))
    {
        return error_fd;
    }
    return ((used != 0U) || (ecu->diag.enabled != 0U)) ? NULL : error_message;
}

EcuCommand Ecu_Parse(Ecu *ecu, const char *line, uint8_t bus_fd, uint64_t now_ns,
                     uint32_t *off_us, const char **error)
{
    char text[ECU_LINE_SIZE];
    char *tokens[ECU_MAX_TOKENS];
    char **arg = &tokens[2];
    uint32_t count;
    EcuCommand result = ECU_CMD_OK;

    *error = usage_ecu;
    if (strlen(line) >= sizeof(text))
    {
        return ECU_CMD_INVALID;
    }
    strcpy(text, line);
    count = Ecu_Split(text, tokens);
    if ((count < 2U) || (strcmp(tokens[0], "ecu") != 0))
    {
        return ECU_CMD_INVALID;
    }
    count -= 2U;

    if (strcmp(tokens[1], "msg") == 0)
    {
        *error = Ecu_CommandMessage(ecu, arg, count, bus_fd);
    }
    else if (strcmp(tokens[1], "cycle") == 0)
    {
        *error = Ecu_CommandCycle(ecu, arg, count, now_ns);
    }
    else if (strcmp(tokens[1], "counter") == 0)
    {
        *error = Ecu_CommandCounter(ecu, arg, count);
    }
    else if (strcmp(tokens[1], "copy") == 0)
    {
        *error = Ecu_CommandRule(ecu, ECU_RULE_COPY, arg, count);
    }
    else if (strcmp(tokens[1], "set") == 0)
    {
        *error = Ecu_CommandRule(ecu, ECU_RULE_SET, arg, count);
    }
    else if (strcmp(tokens[1], "answer") == 0)
    {
        *error = Ecu_CommandRule(ecu, ECU_RULE_ANSWER, arg, count);
    }
    else if (strcmp(tokens[1], "fault") == 0)
    {
        *error = Ecu_CommandFault(ecu, arg, count);
    }
    else if (strcmp(tokens[1], "diag") == 0)
    {
        *error = Diag_Command(&ecu->diag, arg, count, bus_fd);
    }
    else if (strcmp(tokens[1], "restart") == 0)
    {
        result = ECU_CMD_RESTART;
        *error = ((count == 1U) && (Traffic_ParseTime(arg[0], off_us) != 0U)) ?
                 NULL : usage_restart;
        if ((*error == NULL) && (ecu->state != ECU_RUNNING))
        {
            *error = error_running;
        }
    }
    else if (count != 0U)
    {
        return ECU_CMD_INVALID;
    }
    else if (strcmp(tokens[1], "start") == 0)
    {
        result = ECU_CMD_START;
        *error = Ecu_CheckStart(ecu, bus_fd);
    }
    else if (strcmp(tokens[1], "stop") == 0)
    {
        result = ECU_CMD_STOP;
        *error = NULL;
    }
    else if (strcmp(tokens[1], "status") == 0)
    {
        result = ECU_CMD_STATUS;
        *error = NULL;
    }
    else if (strcmp(tokens[1], "clear") == 0)
    {
        *error = (ecu->state == ECU_OFF) ? NULL : "stop the ECU first";
        if (*error == NULL)
        {
            Ecu_Clear(ecu);
        }
    }
    else
    {
        return ECU_CMD_INVALID;
    }

    return (*error == NULL) ? result : ECU_CMD_INVALID;
}

/* ------------------------------------------------------------------------ */
/* Running                                                                  */
/* ------------------------------------------------------------------------ */

static void Ecu_DropPending(Ecu *ecu)
{
    uint32_t i;

    for (i = 0U; i < ECU_PENDING; i++)
    {
        ecu->pending[i].used = 0U;
    }
    ecu->pending_count = 0U;
}

void Ecu_Clear(Ecu *ecu)
{
    memset(ecu, 0, sizeof(*ecu));
}

void Ecu_Start(Ecu *ecu, uint64_t now_ns)
{
    uint32_t i;

    if (ecu->state != ECU_RESTARTING)
    {
        memset(&ecu->statistics, 0, sizeof(ecu->statistics));
    }
    Ecu_DropPending(ecu);
    for (i = 0U; i < ECU_MESSAGES; i++)
    {
        memcpy(ecu->messages[i].frame.data, ecu->messages[i].initial,
               sizeof(ecu->messages[i].initial));
        ecu->messages[i].due_ns = now_ns;
    }
    Diag_Start(&ecu->diag);
    ecu->state = ECU_RUNNING;
}

void Ecu_Stop(Ecu *ecu)
{
    Ecu_DropPending(ecu);
    ecu->state = ECU_OFF;
}

void Ecu_SwitchOff(Ecu *ecu, uint64_t now_ns, uint32_t off_us)
{
    Ecu_DropPending(ecu);
    ecu->statistics.restarts++;
    ecu->restart_ns = now_ns + ((uint64_t)off_us * 1000U);
    ecu->state = ECU_RESTARTING;
}

uint8_t Ecu_RestartDue(const Ecu *ecu, uint64_t now_ns)
{
    return ((ecu->state == ECU_RESTARTING) && (now_ns >= ecu->restart_ns)) ? 1U : 0U;
}

/* Send the message as it is now, at due_ns. Later changes don't affect it. */
static void Ecu_Queue(Ecu *ecu, EcuMessage *message, uint64_t due_ns)
{
    TrafficFrame frame = message->frame;
    EcuFault *fault = &message->fault;
    EcuFaultKind kind = fault->kind;
    uint32_t i;

    if (message->has_counter != 0U)
    {
        Ecu_Put(message->frame.data, &message->counter,
                Ecu_Get(message->frame.data, &message->counter) + 1U);
    }

    if (kind != ECU_FAULT_NONE)
    {
        ecu->statistics.faults++;
        if ((fault->limited != 0U) && (--fault->left == 0U))
        {
            fault->kind = ECU_FAULT_NONE;
        }
    }
    if (kind == ECU_FAULT_MISSING)
    {
        return;
    }
    if (kind == ECU_FAULT_LATE)
    {
        due_ns += (uint64_t)fault->late_us * 1000U;
    }
    if (kind == ECU_FAULT_WRONG)
    {
        Ecu_Put(frame.data, &fault->field, fault->value);
    }

    for (i = 0U; i < ECU_PENDING; i++)
    {
        if (ecu->pending[i].used == 0U)
        {
            ecu->pending[i].used = 1U;
            ecu->pending[i].due_ns = due_ns;
            ecu->pending[i].order = ecu->pending_order++;
            ecu->pending[i].frame = frame;
            ecu->pending_count++;
            return;
        }
    }
    ecu->statistics.dropped++;
}

void Ecu_OnFrame(Ecu *ecu, const TrafficFrame *frame, uint64_t now_ns)
{
    uint32_t i;

    if (ecu->state != ECU_RUNNING)
    {
        return;
    }

    for (i = 0U; i < ECU_MESSAGES; i++)
    {
        const EcuMessage *message = &ecu->messages[i];

        if ((message->used != 0U) && (frame->remote == 0U) &&
            (message->frame.id == frame->id) &&
            (message->frame.extended == frame->extended))
        {
            ecu->statistics.on_bus++;
            return;
        }
    }

    if (Diag_IsOwn(&ecu->diag, frame) != 0U)
    {
        ecu->statistics.on_bus++;
        return;
    }

    ecu->statistics.received++;
    if ((frame->remote != 0U) || (Diag_OnFrame(&ecu->diag, frame, now_ns) != 0U))
    {
        return;
    }

    /* In the order of the table: an answer has what the rules before it set. */
    for (i = 0U; i < ecu->rule_count; i++)
    {
        const EcuRule *rule = &ecu->rules[i];
        EcuMessage *message = &ecu->messages[rule->message];
        uint64_t value = 0U;

        if ((rule->id != frame->id) || (rule->extended != frame->extended))
        {
            continue;
        }

        if ((rule->kind == ECU_RULE_COPY) || (rule->op != ECU_OP_ALWAYS))
        {
            if (Ecu_FieldFits(&rule->source, frame->length) == 0U)
            {
                ecu->statistics.too_short++;
                continue;
            }
            value = Ecu_Get(frame->data, &rule->source);
        }
        if (Ecu_Compare(value, rule->op, rule->compare, rule->source.is_signed) == 0U)
        {
            continue;
        }

        if (rule->kind == ECU_RULE_COPY)
        {
            Ecu_Put(message->frame.data, &rule->target, value);
        }
        else if (rule->kind == ECU_RULE_SET)
        {
            Ecu_Put(message->frame.data, &rule->target, rule->value);
        }
        else
        {
            ecu->statistics.answers++;
            Ecu_Queue(ecu, message, now_ns + ((uint64_t)rule->delay_us * 1000U));
        }
    }
}

void Ecu_Poll(Ecu *ecu, uint64_t now_ns)
{
    uint32_t i;

    if (ecu->state != ECU_RUNNING)
    {
        return;
    }

    for (i = 0U; i < ECU_MESSAGES; i++)
    {
        EcuMessage *message = &ecu->messages[i];
        uint64_t period = (uint64_t)message->cycle_us * 1000U;

        if ((message->used == 0U) || (period == 0U) || (now_ns < message->due_ns))
        {
            continue;
        }

        Ecu_Queue(ecu, message, message->due_ns);
        message->due_ns += period;
        if (message->due_ns <= now_ns)
        {
            /* Held up for more than a cycle: go on from here, no burst. */
            message->due_ns = now_ns + period;
        }
    }
}

uint8_t Ecu_NextFrame(Ecu *ecu, uint64_t now_ns, TrafficFrame *frame)
{
    EcuPending *next = NULL;
    uint32_t i;

    if (ecu->state != ECU_RUNNING)
    {
        return 0U;
    }

    for (i = 0U; (ecu->pending_count != 0U) && (i < ECU_PENDING); i++)
    {
        EcuPending *entry = &ecu->pending[i];

        if ((entry->used != 0U) && (entry->due_ns <= now_ns) &&
            ((next == NULL) || (entry->due_ns < next->due_ns) ||
             ((entry->due_ns == next->due_ns) &&
              ((int32_t)(entry->order - next->order) < 0))))
        {
            next = entry;
        }
    }
    if (next == NULL)
    {
        /* Messages first: a long answer must not hold up the cycles. */
        if (Diag_NextFrame(&ecu->diag, now_ns, frame) == 0U)
        {
            return 0U;
        }
        ecu->statistics.sent++;
        return 1U;
    }

    *frame = next->frame;
    next->used = 0U;
    ecu->pending_count--;
    ecu->statistics.sent++;
    return 1U;
}

int Ecu_Describe(const Ecu *ecu, uint32_t fifo_lost, char *text, size_t size)
{
    static const char *const state_name[] = { "OFF", "RUNNING", "RESTARTING" };
    const EcuStatistics *s = &ecu->statistics;
    uint32_t messages = 0U;
    uint32_t i;

    for (i = 0U; i < ECU_MESSAGES; i++)
    {
        messages += ecu->messages[i].used;
    }

    return snprintf(text, size,
                    "ECUSTAT state=%s msgs=%lu rules=%lu sent=%lu onBus=%lu rx=%lu "
                    "answers=%lu waiting=%lu faults=%lu restarts=%lu "
                    "short=%lu dropped=%lu fifoLost=%lu "
                    "requests=%lu updates=%lu session=%u\r\n",
                    state_name[ecu->state],
                    (unsigned long)messages, (unsigned long)ecu->rule_count,
                    (unsigned long)s->sent, (unsigned long)s->on_bus,
                    (unsigned long)s->received, (unsigned long)s->answers,
                    (unsigned long)ecu->pending_count,
                    (unsigned long)s->faults, (unsigned long)s->restarts,
                    (unsigned long)s->too_short, (unsigned long)s->dropped,
                    (unsigned long)fifo_lost,
                    (unsigned long)ecu->diag.requests, (unsigned long)ecu->diag.updates,
                    (unsigned int)ecu->diag.session);
}
