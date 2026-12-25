#ifndef STRESS_CONTROL_H
#define STRESS_CONTROL_H

#include "stm32h7xx_hal.h"
#include "traffic.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Runtime console and traffic control for the generator.
 *
 * Commands arrive on USART1 and on the USB CDC port; replies go to both.
 * '?' prints the command list, USAGE.md explains it. The frame plan and the
 * pacing rules are in traffic.c.
 */

/* Call once, after USART1 is initialised and before the main loop. */
void StressControl_Init(void);

/* Handle received commands. Call often from the main loop, outside the
 * building of a frame: a command may restart the frame counter. */
void StressControl_Poll(void);

/* Move received UART bytes into the command buffer. Safe to call while a
 * command is being executed. */
void StressControl_PumpUart(void);

/* Configuration of the frames being sent now. */
const TrafficConfig *StressControl_GetConfig(void);
/* Frames destroyed by "disturb" since frame 0. */
uint32_t StressControl_GetDisturbed(void);

/* Call after the frame counter restarted at 0. */
void StressControl_CounterRestarted(void);

/* Call after a new bus mode was applied: back to the default frame plan. */
void StressControl_BusConfigured(uint8_t can_fd);

/* Emulated ECU ("ecu ..." commands, ecu.h). While it is active the generator
 * is stopped, and FDCAN2 receives for the ECU instead of the validator. */
uint8_t StressControl_EcuActive(void);
/* Off the bus because of "ecu restart". */
uint8_t StressControl_EcuSwitchedOff(void);
void StressControl_EcuOnFrame(const TrafficFrame *frame);
/* Send what is due. Call often from the main loop. */
void StressControl_EcuPoll(void);
void StressControl_EcuPrintStatus(void);

/* True once per run, when "count" frames were sent and the bus has been idle
 * for a moment, so FDCAN2 has received the last one. */
uint8_t StressControl_TakeDoneEvent(void);

HAL_StatusTypeDef StressControl_FDCAN_Start(
        FDCAN_HandleTypeDef *hfdcan);

uint32_t StressControl_FDCAN_GetTxFifoFreeLevel(
        FDCAN_HandleTypeDef *hfdcan);

HAL_StatusTypeDef StressControl_FDCAN_AddMessageToTxFifoQ(
        FDCAN_HandleTypeDef *hfdcan,
        const FDCAN_TxHeaderTypeDef *pTxHeader,
        const uint8_t *pTxData);

/*
 * main.h includes this file only after STM32 HAL declarations have been
 * parsed. Application code therefore keeps its normal HAL calls while the
 * generator TX path is transparently paced by this module. FDCAN1 start is
 * also wrapped so transmitter delay compensation is enabled before CAN FD+BRS
 * traffic begins. Classic CAN starts without TDC.
 */
#define HAL_FDCAN_Start(hfdcan) \
    StressControl_FDCAN_Start((hfdcan))

#define HAL_FDCAN_GetTxFifoFreeLevel(hfdcan) \
    StressControl_FDCAN_GetTxFifoFreeLevel((hfdcan))

#define HAL_FDCAN_AddMessageToTxFifoQ(hfdcan, pTxHeader, pTxData) \
    StressControl_FDCAN_AddMessageToTxFifoQ( \
        (hfdcan), (pTxHeader), (pTxData))

#ifdef __cplusplus
}
#endif

#endif /* STRESS_CONTROL_H */
