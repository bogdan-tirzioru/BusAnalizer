#ifndef ECU_H
#define ECU_H

#include "diag.h"
#include "traffic.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Emulated ECU: messages in cycles, reactions to received messages, answers
 * after a set time, and faults on command. What it does is a table that the
 * PC loads with "ecu ..." commands (USAGE.md), so another ECU needs no new
 * firmware.
 *
 * No HAL here: this file also compiles on a PC, see tests/test_ecu.c. The
 * Python package of BusAnalizerII (python/ba2/ecu.py) writes the commands;
 * change both together.
 */

#define ECU_MESSAGES    16U
#define ECU_RULES       32U
#define ECU_PENDING     32U

/* A signal in the data bytes, as in a DBC file: <start>|<length>@<order><sign>.
 * Order 1 = Intel, start is the lowest bit; 0 = Motorola, start is the highest. */
typedef struct
{
    uint16_t start;
    uint8_t length;            /* 1..64 bits */
    uint8_t intel;
    uint8_t is_signed;
} EcuField;

typedef enum
{
    ECU_FAULT_NONE = 0,
    ECU_FAULT_MISSING,         /* the message is not sent           */
    ECU_FAULT_LATE,            /* it is sent this much later        */
    ECU_FAULT_WRONG            /* one signal has another value      */
} EcuFaultKind;

typedef struct
{
    EcuFaultKind kind;
    uint8_t limited;           /* only the next <left> times */
    uint32_t left;
    uint32_t late_us;
    EcuField field;
    uint64_t value;
} EcuFault;

typedef struct
{
    uint8_t used;
    TrafficFrame frame;        /* what is sent now          */
    uint8_t initial[64];       /* data at the start         */
    uint32_t cycle_us;         /* 0 = not in cycles         */
    uint64_t due_ns;
    uint8_t has_counter;       /* goes up by 1 per message  */
    EcuField counter;
    EcuFault fault;
} EcuMessage;

typedef enum
{
    ECU_OP_ALWAYS = 0, ECU_OP_EQ, ECU_OP_NE, ECU_OP_LT, ECU_OP_LE, ECU_OP_GT, ECU_OP_GE
} EcuOperator;

typedef enum
{
    ECU_RULE_COPY = 0,         /* received signal into a message  */
    ECU_RULE_SET,              /* fixed value into a message      */
    ECU_RULE_ANSWER            /* send a message after some time  */
} EcuRuleKind;

/* "When a message with this ID arrives [and a signal has some value] ..." */
typedef struct
{
    EcuRuleKind kind;
    uint32_t id;
    uint8_t extended;
    EcuField source;           /* COPY: what to copy, else: what to compare */
    EcuOperator op;
    uint64_t compare;
    uint8_t message;
    EcuField target;
    uint64_t value;
    uint32_t delay_us;
} EcuRule;

typedef struct
{
    uint64_t due_ns;
    uint32_t order;            /* equal times: first come, first served */
    uint8_t used;
    TrafficFrame frame;
} EcuPending;

typedef struct
{
    uint32_t sent;             /* handed to the CAN controller              */
    uint32_t on_bus;           /* own messages seen on the bus              */
    uint32_t received;         /* data and remote frames of other nodes     */
    uint32_t answers;          /* answers started by a received message     */
    uint32_t too_short;        /* rule not used, the frame lacks the signal */
    uint32_t dropped;          /* no room to send: bus full or no acknowledge */
    uint32_t faults;           /* messages changed by "ecu fault"           */
    uint32_t restarts;
} EcuStatistics;

typedef enum { ECU_OFF = 0, ECU_RUNNING, ECU_RESTARTING } EcuState;

typedef struct
{
    EcuState state;
    uint64_t restart_ns;
    uint32_t pending_order;
    uint32_t pending_count;
    uint32_t rule_count;
    EcuMessage messages[ECU_MESSAGES];
    EcuRule rules[ECU_RULES];
    EcuPending pending[ECU_PENDING];
    EcuStatistics statistics;
    Diag diag;                 /* "ecu diag ..." */
} Ecu;

typedef enum
{
    ECU_CMD_INVALID = 0,       /* *error says why, nothing has changed */
    ECU_CMD_OK,
    ECU_CMD_STATUS,
    ECU_CMD_START,             /* caller prepares the bus, then Ecu_Start()     */
    ECU_CMD_STOP,              /* caller drains the bus, then Ecu_Stop()        */
    ECU_CMD_RESTART            /* caller switches CAN off, then Ecu_SwitchOff() */
} EcuCommand;

/* Empty table, not running. */
void Ecu_Clear(Ecu *ecu);

/* One lower-case command line that begins with "ecu". bus_fd: the bus is
 * configured for CAN FD. off_us is set for ECU_CMD_RESTART. */
EcuCommand Ecu_Parse(Ecu *ecu, const char *line, uint8_t bus_fd, uint64_t now_ns,
                     uint32_t *off_us, const char **error);

/* Start with the data from the table. The first cyclic messages go out at once. */
void Ecu_Start(Ecu *ecu, uint64_t now_ns);
void Ecu_Stop(Ecu *ecu);

/* Sudden restart: nothing is sent or received for off_us. */
void Ecu_SwitchOff(Ecu *ecu, uint64_t now_ns, uint32_t off_us);
/* True when the time is over: caller switches CAN on, then Ecu_Start(). */
uint8_t Ecu_RestartDue(const Ecu *ecu, uint64_t now_ns);

void Ecu_OnFrame(Ecu *ecu, const TrafficFrame *frame, uint64_t now_ns);

/* The next frame that is due, or 0. Call only when it can be sent. */
uint8_t Ecu_NextFrame(Ecu *ecu, uint64_t now_ns, TrafficFrame *frame);
/* Starts the cyclic messages that are due. Call often. */
void Ecu_Poll(Ecu *ecu, uint64_t now_ns);

int Ecu_Describe(const Ecu *ecu, uint32_t fifo_lost, char *text, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* ECU_H */
