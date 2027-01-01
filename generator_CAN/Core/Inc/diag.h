#ifndef DIAG_H
#define DIAG_H

#include "traffic.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Diagnostics of the emulated ECU (ecu.h): UDS (ISO 14229) over ISO-TP
 * (ISO 15765-2), and its variables over XCP. The PC sets it up with
 * "ecu diag ..." commands (USAGE.md).
 *
 * No HAL here: this file also compiles on a PC, see tests/test_diag.c. In the
 * Python package of BusAnalizerII, ba2/simulated_diagnostics.py answers in the
 * same way and ba2/ecu.py writes the commands; change them together.
 */

#define DIAG_DATA           16U        /* data identifiers               */
#define DIAG_DATA_LENGTH    64U
#define DIAG_CODES          32U        /* fault codes                    */
#define DIAG_FAULTS         8U
#define DIAG_MESSAGE        4095U      /* longest request and answer     */
#define DIAG_BLOCK          0x402U     /* longest 0x36 request           */

#define DIAG_RAM_ADDRESS    0x20000000U
#define DIAG_RAM_SIZE       1024U
#define DIAG_FLASH_ADDRESS  0x08000000U
#define DIAG_FLASH_SIZE     0x4000U

typedef struct
{
    uint16_t number;
    uint8_t length;            /* 0 = free */
    uint8_t writable;
    uint8_t value[DIAG_DATA_LENGTH];
} DiagData;

typedef struct
{
    uint32_t code;
    uint8_t status;
    uint8_t used;
} DiagCode;

typedef enum
{
    DIAG_FAULT_NONE = 0,
    DIAG_FAULT_REFUSE,         /* negative answer with this code            */
    DIAG_FAULT_SILENT,         /* no answer                                 */
    DIAG_FAULT_LATE,           /* later, and asks the tester for more time  */
    DIAG_FAULT_SLOW            /* later, without a word                     */
} DiagFaultKind;

typedef struct
{
    DiagFaultKind kind;
    uint8_t service;
    uint8_t code;
    uint8_t limited;           /* only the next <left> times */
    uint32_t left;
    uint32_t late_us;
} DiagFault;

typedef struct
{
    /* set by commands */
    uint8_t enabled;
    uint8_t xcp_enabled;
    uint8_t fd;
    uint8_t brs;
    uint32_t request_id;
    uint32_t answer_id;
    uint32_t xcp_request_id;
    uint32_t xcp_answer_id;
    uint8_t extended;
    uint8_t xcp_extended;
    DiagData data[DIAG_DATA];
    DiagCode codes[DIAG_CODES];
    DiagFault faults[DIAG_FAULTS];
    uint8_t ram[DIAG_RAM_SIZE];
    uint8_t flash[DIAG_FLASH_SIZE];

    /* the ECU */
    uint8_t session;
    uint8_t unlocked;
    uint64_t last_ns;          /* of the last request or answer            */
    uint64_t silent_until_ns;  /* restart after an ECU reset               */
    uint8_t reset_wanted;      /* once the answer is out                   */
    uint8_t loading;           /* between 0x34 and 0x37                    */
    uint8_t loaded;            /* a download is complete since the erase   */
    uint8_t counted;           /* this download is in `updates`            */
    uint32_t load_address;
    uint32_t load_end;
    uint32_t load_start;
    uint32_t load_block;       /* number of the next block                 */
    uint32_t requests;
    uint32_t updates;          /* complete ones                            */

    /* ISO-TP: one message in and one out */
    uint8_t rx[DIAG_MESSAGE];
    uint32_t rx_length;        /* 0 = nothing on its way                   */
    uint32_t rx_have;
    uint8_t rx_sequence;
    uint64_t rx_limit_ns;
    uint8_t flow;              /* flow control to send: 0 = none, 0x30 ... */

    uint8_t tx[DIAG_MESSAGE + 1U];
    uint32_t tx_length;        /* 0 = no answer on its way                 */
    uint32_t tx_done;
    uint8_t tx_sequence;
    uint8_t tx_wait;           /* for flow control                         */
    uint32_t tx_block;         /* frames until the next one, 0 = no limit  */
    uint32_t tx_gap_ns;
    uint64_t tx_due_ns;
    uint64_t tx_limit_ns;
    uint8_t busy_service;      /* late answer: asks for time, 0 = does not */
    uint64_t busy_due_ns;

    /* XCP */
    uint8_t xcp_connected;
    uint8_t xcp_locked;
    uint8_t xcp_page;
    uint32_t xcp_address;
    uint8_t xcp_length;        /* answer to send, 0 = none                 */
    uint8_t xcp_answer[64];
} Diag;

/* The words behind "ecu diag". NULL when all is well, else what is wrong;
 * nothing has changed then. */
const char *Diag_Command(Diag *diag, char **arg, uint32_t count, uint8_t bus_fd);

/* The ECU begins, also after a loss of power. Data, codes and memory stay. */
void Diag_Start(Diag *diag);

/* True: the frame belongs to the diagnostics. */
uint8_t Diag_OnFrame(Diag *diag, const TrafficFrame *frame, uint64_t now_ns);
uint8_t Diag_IsOwn(const Diag *diag, const TrafficFrame *frame);

/* The next frame to send, or 0. */
uint8_t Diag_NextFrame(Diag *diag, uint64_t now_ns, TrafficFrame *frame);

#ifdef __cplusplus
}
#endif

#endif /* DIAG_H */
