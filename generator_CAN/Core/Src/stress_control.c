#include "stm32h7xx_hal.h"
#include "console.h"
#include "ecu.h"
#include "traffic.h"
#include "usb_console.h"

#include <stdio.h>
#include <stdint.h>
#include <string.h>

extern FDCAN_HandleTypeDef hfdcan1;
extern UART_HandleTypeDef huart1;

/* Implemented in main.c.  Keep this module independent of main.h so the
 * HAL_FDCAN_* wrapper macros from stress_control.h do not recurse here. */
extern HAL_StatusTypeDef Generator_CAN_ApplyConfig(
        uint8_t can_fd,
        uint32_t nominal_bitrate,
        uint32_t data_bitrate);
extern HAL_StatusTypeDef Generator_CAN_Drain(void);
extern HAL_StatusTypeDef Generator_CAN_Reinit(void);
extern void Generator_CAN_ResetStatistics(void);
extern void Generator_CAN_PrintStatus(void);
extern HAL_StatusTypeDef Generator_CAN_SwitchOff(void);
extern HAL_StatusTypeDef Generator_CAN_Send(const TrafficFrame *frame);
extern uint32_t Generator_CAN_GetFifoLost(void);

#define STRESS_CONTROL_COMMAND_SIZE     192U  /* ecu msg with 64 data bytes */
#define STRESS_CONTROL_UART_RING_SIZE   512U   /* power of two */
/* disturb: pulse position (bits after the start of the frame) and length */
#define STRESS_CONTROL_DISTURB_STD_BIT    18U
#define STRESS_CONTROL_DISTURB_EXT_BIT    38U
#define STRESS_CONTROL_DISTURB_BITS       8U
#define STRESS_CONTROL_DISTURB_WAIT_BITS  100U
#define STRESS_CONTROL_DONE_SETTLE_NS   1000000ULL

typedef struct
{
    char text[STRESS_CONTROL_COMMAND_SIZE];
    uint8_t length;
    uint8_t too_long;
} CommandLine;

static TrafficConfig traffic_config;
static TrafficState traffic_state = TRAFFIC_RUNNING;
static TrafficPacer traffic_pacer;
static uint32_t traffic_sent = 0U;          /* frames queued in this run */
static uint8_t traffic_done_reported = 1U;
static uint64_t traffic_done_ns = 0U;
static uint32_t traffic_disturbed = 0U;   /* frames destroyed on purpose */

static Ecu ecu;

static CommandLine uart_line;
static CommandLine usb_line;
static uint32_t usb_generation;
static uint8_t uart_ring[STRESS_CONTROL_UART_RING_SIZE];
static uint32_t uart_ring_head = 0U;
static uint32_t uart_ring_tail = 0U;

/* A debugger that disconnects switches the cycle counter off. Without it no
 * pause and no 'count' would ever end, so switch it on again. */
static void StressControl_CycleCounterOn(void)
{
    if ((CoreDebug->DEMCR & CoreDebug_DEMCR_TRCENA_Msk) == 0U)
    {
        CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
        __DSB();
        DWT->LAR = 0xC5ACCE55U;
    }
    if ((DWT->CTRL & DWT_CTRL_CYCCNTENA_Msk) == 0U)
    {
        DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    }
}

/* Monotonic time from the CPU cycle counter. The 32-bit counter wraps every
 * 10 s at 400 MHz; the main loop calls this far more often. */
static uint64_t StressControl_NowNs(void)
{
    static uint32_t last_cycles = 0U;
    static uint64_t total_cycles = 0U;
    uint32_t cycles;

    StressControl_CycleCounterOn();
    cycles = DWT->CYCCNT;

    total_cycles += (uint32_t)(cycles - last_cycles);
    last_cycles = cycles;

    return (total_cycles * 1000U) / (SystemCoreClock / 1000000U);
}

static uint8_t StressControl_TxIdle(void)
{
    return (hfdcan1.Instance->TXBRP == 0U) ? 1U : 0U;
}

static void StressControl_SendText(const char *text)
{
    size_t length = strlen(text);

    while (length != 0U)
    {
        uint16_t part = (length > CONSOLE_MAX_MESSAGE) ?
                        CONSOLE_MAX_MESSAGE : (uint16_t)length;

        (void)Console_UART_Transmit(&huart1, (const uint8_t *)text, part, 0U);
        text += part;
        length -= part;
    }
}

static void StressControl_PrintTraffic(void)
{
    char msg[224];

    if (Traffic_Describe(&traffic_config, traffic_state,
                         msg, sizeof(msg)) > 0)
    {
        StressControl_SendText(msg);
    }
}

static void StressControl_PrintStress(void)
{
    char msg[96];

    if (traffic_state == TRAFFIC_STOPPED)
    {
        StressControl_SendText("STRESS set=0% mode=PAUSED\r\n");
    }
    else if (traffic_config.pace != TRAFFIC_PACE_STRESS)
    {
        /* The TRAFFIC line has the rate or gap. */
        return;
    }
    else if (traffic_config.stress_percent >= 100U)
    {
        StressControl_SendText("STRESS set=100% mode=MAX\r\n");
    }
    else
    {
        (void)snprintf(
            msg,
            sizeof(msg),
            "STRESS set=%lu%% target~%lu frame/s\r\n",
            (unsigned long)traffic_config.stress_percent,
            (unsigned long)Traffic_StressFps(traffic_config.stress_percent));
        StressControl_SendText(msg);
    }
}

static void StressControl_PrintHelp(void)
{
    StressControl_SendText(
        "Commands:\r\n"
        " Bus (resets the frame settings below)\r\n"
        "  can classic <125k|250k|500k|1m>\r\n"
        "  can fd <125k|250k|500k|1m> <1m|2m|4m|5m>\r\n"
        "  can status\r\n"
        " When to send\r\n"
        "  0..100                     stress level, 0 = pause\r\n"
        "  rate <frame/s>             1..20000, evenly spaced\r\n"
        "  gap <time> [<max>]         idle time between frames, random up to max\r\n"
        "  burst <n> <time> [<max>]   n frames back to back, then idle\r\n"
        "  count <n>                  stop after n frames, 0 = no limit\r\n"
        "  stop | start               start begins again at frame 0\r\n"
        " What to send\r\n"
        "  id [ext] <hex> [<last>]    one ID or a range\r\n"
        "  len <bytes> [<last>]       or len all\r\n"
        "  id mix <hex> [<last hex> [<29-bit hex>]]  11 and 29-bit in turn\r\n"
        "  frame classic|remote|mix  (FD bus: also fd|brs)\r\n"
        "  esi off|on|mix             FD frames marked error passive\r\n"
        "  disturb <n> [<total>]|off  destroy every n-th frame once\r\n"
        "  disturb shift <ns>         start the error later, 0..1000\r\n"
        "  data count|random|<hex byte>\r\n"
        " defaults                    settings after reset\r\n"
        " Emulated ECU instead of the generator, see USAGE.md\r\n"
        "  ecu clear|msg|cycle|counter|copy|set|answer|diag\r\n"
        "  ecu start|stop|restart|fault|status\r\n"
        "Times: 500us 20ms 1s\r\n");
}

static void StressControl_Resume(void)
{
    if (traffic_state == TRAFFIC_STOPPED)
    {
        traffic_state = TRAFFIC_RUNNING;
    }
    Traffic_PacerReset(&traffic_pacer, &traffic_config, StressControl_NowNs());
}

/* Let queued frames leave the bus while the old plan still validates them,
 * then restart the counter and statistics. */
static HAL_StatusTypeDef StressControl_RestartCounter(void)
{
    HAL_StatusTypeDef status = HAL_OK;

    if (Generator_CAN_Drain() != HAL_OK)
    {
        /* Nobody acknowledges, or bus-off: drop the queue. */
        status = Generator_CAN_Reinit();
    }
    Generator_CAN_ResetStatistics();
    return status;
}

/* ---- emulated ECU ---- */

uint8_t StressControl_EcuActive(void)
{
    return (ecu.state != ECU_OFF) ? 1U : 0U;
}

uint8_t StressControl_EcuSwitchedOff(void)
{
    return (ecu.state == ECU_RESTARTING) ? 1U : 0U;
}

void StressControl_EcuOnFrame(const TrafficFrame *frame)
{
    Ecu_OnFrame(&ecu, frame, StressControl_NowNs());
}

void StressControl_EcuPrintStatus(void)
{
    char msg[CONSOLE_MAX_MESSAGE];

    if (Ecu_Describe(&ecu, Generator_CAN_GetFifoLost(), msg, sizeof(msg)) > 0)
    {
        StressControl_SendText(msg);
    }
}

/* Back to the generator, which stays stopped. The table is kept. Every command
 * that sets up or starts the generator calls this first. */
static void StressControl_EcuLeave(void)
{
    if (ecu.state == ECU_OFF)
    {
        return;
    }

    if ((ecu.state == ECU_RESTARTING) || (Generator_CAN_Drain() != HAL_OK))
    {
        if (Generator_CAN_Reinit() != HAL_OK)
        {
            StressControl_SendText("CAN command failed\r\n");
        }
    }
    Ecu_Stop(&ecu);
    Generator_CAN_ResetStatistics();
}

static void StressControl_EcuEnter(void)
{
    StressControl_EcuLeave();
    traffic_state = TRAFFIC_STOPPED;
    if (StressControl_RestartCounter() != HAL_OK)
    {
        StressControl_SendText("CAN command failed\r\n");
    }
    Ecu_Start(&ecu, StressControl_NowNs());
}

static void StressControl_HandleEcu(const char *command)
{
    const char *error;
    uint32_t off_us = 0U;

    switch (Ecu_Parse(&ecu, command, traffic_config.bus_fd,
                      StressControl_NowNs(), &off_us, &error))
    {
    case ECU_CMD_INVALID:
        StressControl_SendText("ECU invalid: ");
        StressControl_SendText(error);
        StressControl_SendText("\r\n");
        return;

    case ECU_CMD_STATUS:
        StressControl_EcuPrintStatus();
        break;

    case ECU_CMD_START:
        StressControl_EcuEnter();
        break;

    case ECU_CMD_STOP:
        StressControl_EcuLeave();
        break;

    case ECU_CMD_RESTART:
        if (Generator_CAN_SwitchOff() != HAL_OK)
        {
            StressControl_SendText("ECU invalid: cannot stop CAN\r\n");
            return;
        }
        Ecu_SwitchOff(&ecu, StressControl_NowNs(), off_us);
        break;

    default:
        break;
    }

    /* Exactly one line that begins with "ECU OK" or "ECU invalid" per command. */
    StressControl_SendText("ECU OK\r\n");
}

void StressControl_EcuPoll(void)
{
    TrafficFrame frame;

    if (Ecu_RestartDue(&ecu, StressControl_NowNs()) != 0U)
    {
        if (Generator_CAN_Reinit() != HAL_OK)
        {
            StressControl_SendText("CAN command failed\r\n");
        }
        Ecu_Start(&ecu, StressControl_NowNs());
    }

    Ecu_Poll(&ecu, StressControl_NowNs());

    while ((HAL_FDCAN_GetTxFifoFreeLevel(&hfdcan1) != 0U) &&
           (Ecu_NextFrame(&ecu, StressControl_NowNs(), &frame) != 0U))
    {
        if (Generator_CAN_Send(&frame) != HAL_OK)
        {
            ecu.statistics.sent--;
            ecu.statistics.dropped++;
        }
    }
}

static uint8_t StressControl_ParsePercent(const char *text, uint32_t *value)
{
    uint32_t parsed = 0U;

    if (*text == '\0')
    {
        return 0U;
    }

    while (*text != '\0')
    {
        if ((*text < '0') || (*text > '9'))
        {
            return 0U;
        }

        parsed = (parsed * 10U) + (uint32_t)(*text - '0');
        if (parsed > 100U)
        {
            return 0U;
        }
        text++;
    }

    *value = parsed;
    return 1U;
}

static void StressControl_SetLevel(uint32_t percent)
{
    if (percent == 0U)
    {
        /* A finished run stays finished. */
        if (traffic_state == TRAFFIC_RUNNING)
        {
            traffic_state = TRAFFIC_STOPPED;
        }
        StressControl_SendText("STRESS set=0% mode=PAUSED\r\n");
        return;
    }

    traffic_config.pace = TRAFFIC_PACE_STRESS;
    traffic_config.stress_percent = percent;
    StressControl_Resume();
    StressControl_PrintStress();
    if (traffic_state == TRAFFIC_DONE)
    {
        StressControl_PrintTraffic();
    }
}

static uint8_t StressControl_ParseBitrate(const char **text, uint32_t *bitrate)
{
    static const struct
    {
        const char *name;
        uint32_t bitrate;
    } rates[] =
    {
        { "125k", 125000U }, { "250k", 250000U }, { "500k", 500000U },
        { "1m", 1000000U }, { "2m", 2000000U }, { "4m", 4000000U },
        { "5m", 5000000U }
    };
    uint32_t i;

    for (i = 0U; i < (sizeof(rates) / sizeof(rates[0])); i++)
    {
        size_t length = strlen(rates[i].name);

        if ((strncmp(*text, rates[i].name, length) == 0) &&
            (((*text)[length] == ' ') || ((*text)[length] == '\0')))
        {
            *bitrate = rates[i].bitrate;
            *text += length;
            if (**text == ' ')
            {
                (*text)++;
            }
            return 1U;
        }
    }
    return 0U;
}

static void StressControl_ApplyCan(
        uint8_t can_fd,
        uint32_t nominal_bitrate,
        uint32_t data_bitrate)
{
    /* Old frames leave first, so the analyzer sees no broken frame. */
    (void)Generator_CAN_Drain();

    if (Generator_CAN_ApplyConfig(
            can_fd,
            nominal_bitrate,
            data_bitrate) != HAL_OK)
    {
        StressControl_SendText("CAN command failed\r\n");
    }
}

/* "can classic <rate>" and "can fd <rate> <data rate>" */
static uint8_t StressControl_HandleCan(const char *command)
{
    const char *text;
    uint32_t nominal;
    uint32_t data = 0U;
    uint8_t can_fd;

    if (strncmp(command, "can classic ", 12U) == 0)
    {
        can_fd = 0U;
        text = command + 12U;
    }
    else if (strncmp(command, "can fd ", 7U) == 0)
    {
        can_fd = 1U;
        text = command + 7U;
    }
    else
    {
        return 0U;
    }

    if ((StressControl_ParseBitrate(&text, &nominal) == 0U) ||
        (nominal > 1000000U))
    {
        return 0U;
    }

    if ((can_fd != 0U) &&
        ((StressControl_ParseBitrate(&text, &data) == 0U) ||
         (data < 1000000U)))
    {
        return 0U;
    }

    if (*text != '\0')
    {
        return 0U;
    }

    StressControl_EcuLeave();
    StressControl_ApplyCan(can_fd, nominal, data);
    return 1U;
}

static void StressControl_HandleTraffic(const char *command)
{
    TrafficConfig next = traffic_config;
    const char *usage;
    TrafficCommand kind = Traffic_Parse(command, &next, &usage);

    if ((kind != TRAFFIC_CMD_UNKNOWN) && (kind != TRAFFIC_CMD_INVALID))
    {
        StressControl_EcuLeave();
    }

    switch (kind)
    {
    case TRAFFIC_CMD_PACE:
        traffic_config = next;
        StressControl_Resume();
        break;

    case TRAFFIC_CMD_PLAN:
        if (StressControl_RestartCounter() != HAL_OK)
        {
            StressControl_SendText("CAN command failed\r\n");
        }
        traffic_config = next;
        if (traffic_state == TRAFFIC_DONE)
        {
            traffic_state = TRAFFIC_STOPPED;
        }
        break;

    case TRAFFIC_CMD_START:
        if (StressControl_RestartCounter() != HAL_OK)
        {
            StressControl_SendText("CAN command failed\r\n");
        }
        traffic_state = TRAFFIC_RUNNING;
        break;

    case TRAFFIC_CMD_STOP:
        /* A finished run stays finished. */
        if (traffic_state == TRAFFIC_RUNNING)
        {
            traffic_state = TRAFFIC_STOPPED;
        }
        break;

    case TRAFFIC_CMD_INVALID:
        StressControl_SendText("TRAFFIC invalid, use: ");
        StressControl_SendText(usage);
        StressControl_SendText("\r\n");
        return;

    default:
        StressControl_SendText("Unknown command. Type ? for help.\r\n");
        return;
    }

    StressControl_PrintTraffic();
}

static void StressControl_HandleCommand(const char *command)
{
    uint32_t percent;

    if ((strcmp(command, "ecu") == 0) || (strncmp(command, "ecu ", 4U) == 0))
    {
        StressControl_HandleEcu(command);
    }
    else if (StressControl_ParsePercent(command, &percent) != 0U)
    {
        StressControl_EcuLeave();
        StressControl_SetLevel(percent);
    }
    else if (strcmp(command, "can status") == 0)
    {
        Generator_CAN_PrintStatus();
        StressControl_PrintStress();
        StressControl_PrintTraffic();
    }
    else if (strcmp(command, "defaults") == 0)
    {
        StressControl_EcuLeave();
        Traffic_DefaultPace(&traffic_config);
        traffic_state = TRAFFIC_RUNNING;
        StressControl_ApplyCan(1U, 1000000U, 5000000U);
        StressControl_PrintTraffic();
    }
    else if (StressControl_HandleCan(command) == 0U)
    {
        StressControl_HandleTraffic(command);
    }
}

static void StressControl_HandleByte(CommandLine *line, uint8_t ch)
{
    if ((ch == (uint8_t)'\r') || (ch == (uint8_t)'\n'))
    {
        while ((line->length != 0U) && (line->text[line->length - 1U] == ' '))
        {
            line->length--;
        }
        line->text[line->length] = '\0';

        if (line->too_long != 0U)
        {
            StressControl_SendText("Command too long\r\n");
        }
        else if (line->length != 0U)
        {
            StressControl_HandleCommand(line->text);
        }

        line->length = 0U;
        line->too_long = 0U;
    }
    else if ((ch == (uint8_t)'?') && (line->length == 0U))
    {
        StressControl_PrintHelp();
    }
    else if ((ch == 0x08U) || (ch == 0x7FU))
    {
        if (line->length != 0U)
        {
            line->length--;
        }
    }
    else if (((ch >= 0x20U) && (ch <= 0x7EU)) || (ch == (uint8_t)'\t'))
    {
        if (ch == (uint8_t)'\t')
        {
            ch = (uint8_t)' ';
        }

        if ((ch >= (uint8_t)'A') && (ch <= (uint8_t)'Z'))
        {
            ch = (uint8_t)(ch + ((uint8_t)'a' - (uint8_t)'A'));
        }

        /* One space between words, none in front. */
        if ((ch == (uint8_t)' ') &&
            ((line->length == 0U) || (line->text[line->length - 1U] == ' ')))
        {
            return;
        }

        if (line->length < (STRESS_CONTROL_COMMAND_SIZE - 1U))
        {
            line->text[line->length++] = (char)ch;
        }
        else
        {
            line->too_long = 1U;
        }
    }
}

void StressControl_PumpUart(void)
{
    /*
     * USART RX is polled directly so runtime commands do not add a blocking
     * HAL receive call or another interrupt path to the traffic generator.
     */
    while (__HAL_UART_GET_FLAG(&huart1, UART_FLAG_RXNE) != RESET)
    {
        uint8_t ch = (uint8_t)(huart1.Instance->RDR & 0xFFU);

        if ((uart_ring_head - uart_ring_tail) < STRESS_CONTROL_UART_RING_SIZE)
        {
            uart_ring[uart_ring_head % STRESS_CONTROL_UART_RING_SIZE] = ch;
            uart_ring_head++;
        }
    }

    if (__HAL_UART_GET_FLAG(&huart1, UART_FLAG_ORE) != RESET)
    {
        __HAL_UART_CLEAR_OREFLAG(&huart1);
    }
}

void StressControl_Poll(void)
{
    uint8_t ch;

    StressControl_PumpUart();

    while (uart_ring_tail != uart_ring_head)
    {
        ch = uart_ring[uart_ring_tail % STRESS_CONTROL_UART_RING_SIZE];
        uart_ring_tail++;
        StressControl_HandleByte(&uart_line, ch);
    }

    for (;;)
    {
        uint32_t generation;
        uint8_t got = UsbConsole_ReadByte(&ch, &generation);
        if (generation != usb_generation)
        {
            usb_line.length = 0U;
            usb_line.too_long = 0U;
            usb_generation = generation;
        }
        if (got == 0U)
        {
            break;
        }
        StressControl_HandleByte(&usb_line, ch);
    }

    UsbConsole_Poll();
}

void StressControl_Init(void)
{
    StressControl_CycleCounterOn();

    Traffic_DefaultPace(&traffic_config);
    Traffic_DefaultPlan(&traffic_config, 1U);
    traffic_state = TRAFFIC_RUNNING;
    Traffic_PacerReset(&traffic_pacer, &traffic_config, StressControl_NowNs());

    StressControl_SendText(
        "Runtime console ready: type ? for commands\r\n");
    StressControl_PrintStress();
}

uint32_t StressControl_GetDisturbed(void)
{
    return traffic_disturbed;
}

const TrafficConfig *StressControl_GetConfig(void)
{
    return &traffic_config;
}

void StressControl_CounterRestarted(void)
{
    traffic_sent = 0U;
    traffic_disturbed = 0U;
    traffic_done_reported = 0U;
    if (traffic_state == TRAFFIC_DONE)
    {
        traffic_state = TRAFFIC_STOPPED;
    }
    Traffic_PacerReset(&traffic_pacer, &traffic_config, StressControl_NowNs());
}

void StressControl_BusConfigured(uint8_t can_fd)
{
    Traffic_DefaultPlan(&traffic_config, can_fd);
}

uint8_t StressControl_TakeDoneEvent(void)
{
    if ((traffic_state != TRAFFIC_DONE) || (traffic_done_reported != 0U))
    {
        return 0U;
    }

    if (StressControl_TxIdle() == 0U)
    {
        traffic_done_ns = StressControl_NowNs();
        return 0U;
    }

    if ((StressControl_NowNs() - traffic_done_ns) < STRESS_CONTROL_DONE_SETTLE_NS)
    {
        return 0U;
    }

    traffic_done_reported = 1U;
    return 1U;
}

HAL_StatusTypeDef StressControl_FDCAN_Start(
        FDCAN_HandleTypeDef *hfdcan)
{
    /* TDC is required only for the FDCAN1 CAN FD+BRS transmitter, and is
     * specified only for data prescalers 1 and 2 (1 Mbit/s uses 4). */
    if ((hfdcan == &hfdcan1) &&
        (hfdcan->Init.FrameFormat == FDCAN_FRAME_FD_BRS))
    {
        uint32_t tdc_offset =
            hfdcan->Init.DataPrescaler * hfdcan->Init.DataTimeSeg1;

        if (hfdcan->Init.DataPrescaler > 2U)
        {
            if (HAL_FDCAN_DisableTxDelayCompensation(hfdcan) != HAL_OK)
            {
                return HAL_ERROR;
            }
            return HAL_FDCAN_Start(hfdcan);
        }

        if (HAL_FDCAN_ConfigTxDelayCompensation(
                hfdcan,
                tdc_offset,
                0U) != HAL_OK)
        {
            return HAL_ERROR;
        }

        if (HAL_FDCAN_EnableTxDelayCompensation(hfdcan) != HAL_OK)
        {
            return HAL_ERROR;
        }
    }

    return HAL_FDCAN_Start(hfdcan);
}

uint32_t StressControl_FDCAN_GetTxFifoFreeLevel(
        FDCAN_HandleTypeDef *hfdcan)
{
    uint32_t free_level = HAL_FDCAN_GetTxFifoFreeLevel(hfdcan);
    uint32_t allowed;

    if (hfdcan != &hfdcan1)
    {
        return free_level;
    }

    if (traffic_state != TRAFFIC_RUNNING)
    {
        return 0U;
    }

    allowed = Traffic_PacerAllowed(&traffic_pacer,
                                   &traffic_config,
                                   StressControl_NowNs(),
                                   StressControl_TxIdle());

    /* A frame to be disturbed must start alone, see SendDisturbed. */
    if ((Traffic_IsDisturbed(&traffic_config, traffic_sent) != 0U) &&
        (StressControl_TxIdle() == 0U))
    {
        return 0U;
    }

    if ((traffic_config.count != 0U) &&
        (allowed > (traffic_config.count - traffic_sent)))
    {
        allowed = traffic_config.count - traffic_sent;
    }

    return (allowed < free_level) ? allowed : free_level;
}

/*
 * Send one frame and destroy its first attempt: FDCAN2_TX (PB13) becomes a
 * plain output and holds the bus dominant for longer than bit stuffing
 * allows. Every node sees an error, FDCAN1 repeats the frame by itself.
 *
 * The pulse starts after the ID, where FDCAN1 takes it for a bit error and not
 * for a lost arbitration, and well before the end of the shortest frame, where
 * some receivers would already have accepted it. The bus must be idle before
 * the call: the start of the frame is timed on FDCAN1_RX (PA11). Interrupts
 * are off for one frame header, 0.4 ms at 125 kbit/s and 50 us at 1 Mbit/s.
 */
static HAL_StatusTypeDef StressControl_SendDisturbed(
        const FDCAN_TxHeaderTypeDef *pTxHeader,
        const uint8_t *pTxData)
{
    const uint32_t tx_mode_mask = 3UL << (13U * 2U);
    const uint32_t tx_mode_af = 2UL << (13U * 2U);
    const uint32_t tx_mode_output = 1UL << (13U * 2U);
    uint32_t bit = (SystemCoreClock / 80000000U) *
                   hfdcan1.Init.NominalPrescaler *
                   (1U + hfdcan1.Init.NominalTimeSeg1 +
                    hfdcan1.Init.NominalTimeSeg2);
    uint32_t offset = ((pTxHeader->IdType == FDCAN_EXTENDED_ID) ?
                       STRESS_CONTROL_DISTURB_EXT_BIT :
                       STRESS_CONTROL_DISTURB_STD_BIT) * bit +
                      (traffic_config.disturb_shift_ns *
                       (SystemCoreClock / 1000000U)) / 1000U;
    uint32_t primask = __get_PRIMASK();
    uint32_t start;
    HAL_StatusTypeDef status;

    GPIOB->BSRR = 1UL << (13U + 16U);      /* output level low = dominant */
    (void)hfdcan1.Instance->ECR;           /* reading clears the error log */

    __disable_irq();
    status = HAL_FDCAN_AddMessageToTxFifoQ(&hfdcan1, pTxHeader, pTxData);

    if (status == HAL_OK)
    {
        start = DWT->CYCCNT;
        while (((GPIOA->IDR & (1UL << 11U)) != 0U) &&
               ((DWT->CYCCNT - start) < (STRESS_CONTROL_DISTURB_WAIT_BITS * bit)))
        {
        }

        if ((GPIOA->IDR & (1UL << 11U)) == 0U)
        {
            start = DWT->CYCCNT;
            while ((DWT->CYCCNT - start) < offset)
            {
            }

            start = DWT->CYCCNT;
            GPIOB->MODER = (GPIOB->MODER & ~tx_mode_mask) | tx_mode_output;
            while ((DWT->CYCCNT - start) < (STRESS_CONTROL_DISTURB_BITS * bit))
            {
            }
            GPIOB->MODER = (GPIOB->MODER & ~tx_mode_mask) | tx_mode_af;

            /* Count only what FDCAN1 really saw as an error. The hit that
             * takes it bus-off is not always in the error log (seen on the
             * board), but shows as bus-off. */
            start = DWT->CYCCNT;
            do
            {
                if (((hfdcan1.Instance->ECR & FDCAN_ECR_CEL) != 0U) ||
                    ((hfdcan1.Instance->PSR & FDCAN_PSR_BO) != 0U))
                {
                    traffic_disturbed++;
                    break;
                }
            } while ((DWT->CYCCNT - start) < (STRESS_CONTROL_DISTURB_BITS * bit));
        }
    }

    if (primask == 0U)
    {
        __enable_irq();
    }
    return status;
}

HAL_StatusTypeDef StressControl_FDCAN_AddMessageToTxFifoQ(
        FDCAN_HandleTypeDef *hfdcan,
        const FDCAN_TxHeaderTypeDef *pTxHeader,
        const uint8_t *pTxData)
{
    HAL_StatusTypeDef status;

    if ((hfdcan == &hfdcan1) &&
        (Traffic_IsDisturbed(&traffic_config, traffic_sent) != 0U))
    {
        status = StressControl_SendDisturbed(pTxHeader, pTxData);
    }
    else
    {
        status = HAL_FDCAN_AddMessageToTxFifoQ(
            hfdcan,
            pTxHeader,
            pTxData);
    }

    if ((status == HAL_OK) && (hfdcan == &hfdcan1))
    {
        uint64_t now = StressControl_NowNs();

        Traffic_PacerQueued(&traffic_pacer, &traffic_config, now);
        traffic_sent++;

        if ((traffic_config.count != 0U) &&
            (traffic_sent >= traffic_config.count))
        {
            traffic_state = TRAFFIC_DONE;
            traffic_done_ns = now;
        }
    }

    return status;
}
