/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "usb_device.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include <stdio.h>
#include <string.h>
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
#define GENERATOR_CAN_BITRATE_1M   1000000UL
#define GENERATOR_CAN_DBITRATE_5M  5000000UL
/* Longest wait for a full TX FIFO: 32 frames of at most 750 bits, CAN FD with 64
 * bytes and all stuff bits. At 125 kbit/s without a faster data rate 192 ms. */
#define GENERATOR_CAN_DRAIN_MS(bitrate) (100U + ((32U * 750U * 1000U) / (bitrate)))
#define GENERATOR_CAN_BUSOFF_MS    100U
/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

FDCAN_HandleTypeDef hfdcan1;
FDCAN_HandleTypeDef hfdcan2;

UART_HandleTypeDef huart1;
DMA_HandleTypeDef hdma_usart1_tx;

/* USER CODE BEGIN PV */
static uint32_t can_tx_count = 0;
static uint32_t can_rx_count = 0;
static uint32_t can_tx_error = 0;

static uint32_t last_report_tick = 0;

static FDCAN_TxHeaderTypeDef txHeader = {0};
static uint8_t generator_can_fd = 1U;
static uint32_t generator_nominal_bitrate = GENERATOR_CAN_BITRATE_1M;
static uint32_t generator_data_bitrate = GENERATOR_CAN_DBITRATE_5M;

/*
 * Independent validation of the traffic seen by generator FDCAN2.
 *
 * FDCAN1 sends the frame plan of traffic.c: a monotonically increasing
 * little-endian counter in data[0..3] and a payload, ID, length and frame type
 * that follow from the counter.  FDCAN2 rebuilds the expected frame from the
 * received counter and compares all of it.
 *
 * No printf is performed in the RX hot path.  Only counters and the most
 * recent mismatch are retained and printed in the once-per-second report.
 */
static uint8_t can_rx_have_counter = 0U;
static uint32_t can_rx_expected_counter = 0U;
static uint32_t can_rx_first_counter = 0U;
static uint32_t can_rx_last_counter = 0U;

static uint32_t can_rx_sequence_errors = 0U;
static uint32_t can_rx_forward_gap_frames = 0U;
static uint32_t can_rx_backward_events = 0U;
static uint32_t can_rx_id_errors = 0U;
static uint32_t can_rx_dlc_errors = 0U;
static uint32_t can_rx_header_errors = 0U;
static uint32_t can_rx_payload_errors = 0U;
static uint32_t can_rx_fifo_lost_events = 0U;
static uint32_t can_rx_max_fifo_fill = 0U;

static uint32_t can_rx_last_bad_expected = 0U;
static uint32_t can_rx_last_bad_counter = 0U;
static uint32_t can_rx_last_bad_id = 0U;
static uint32_t can_rx_last_bad_dlc = 0U;
static uint32_t can_busoff_count = 0U;
static uint32_t can_busoff_tick = 0U;
static uint8_t can_busoff_active = 0U;
static uint8_t can_rx_last_bad_data[64] = {0U};
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
void PeriphCommonClock_Config(void);
static void MPU_Config(void);
static void MX_GPIO_Init(void);
static void MX_DMA_Init(void);
static void MX_FDCAN1_Init(void);
static void MX_FDCAN2_Init(void);
static void MX_USART1_UART_Init(void);
/* USER CODE BEGIN PFP */
void Generator_CAN_ResetStatistics(void);
static void Generator_CAN_ServiceRx(void);
static HAL_StatusTypeDef Generator_CAN_ConfigureHandle(
    FDCAN_HandleTypeDef *hfdcan,
    uint8_t can_fd,
    uint32_t nominal_bitrate,
    uint32_t data_bitrate);
/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
static void Generator_CAN_SendText(const char *text)
{
  uint16_t length = 0U;

  if (text == NULL)
  {
    return;
  }

  while ((text[length] != '\0') && (length < 383U))
  {
    length++;
  }

  (void)Console_UART_Transmit(&huart1,
                              (const uint8_t *)text,
                              length,
                              0U);
}

/* Header of one frame of the plan. Classic, FD and FD+BRS frames may follow
 * each other on a CAN FD bus. */
static void Generator_CAN_SetTxHeader(const TrafficFrame *frame)
{
  txHeader.Identifier = frame->id;
  txHeader.IdType = (frame->extended != 0U) ?
                    FDCAN_EXTENDED_ID : FDCAN_STANDARD_ID;
  txHeader.TxFrameType = (frame->remote != 0U) ?
                         FDCAN_REMOTE_FRAME : FDCAN_DATA_FRAME;
  txHeader.DataLength = frame->dlc; /* FDCAN_DLC_BYTES_x is the DLC code */
  txHeader.ErrorStateIndicator = (frame->esi != 0U) ?
                                 FDCAN_ESI_PASSIVE : FDCAN_ESI_ACTIVE;
  txHeader.BitRateSwitch = (frame->brs != 0U) ?
                           FDCAN_BRS_ON : FDCAN_BRS_OFF;
  txHeader.FDFormat = (frame->fd != 0U) ?
                      FDCAN_FD_CAN : FDCAN_CLASSIC_CAN;
  txHeader.TxEventFifoControl = FDCAN_NO_TX_EVENTS;
  txHeader.MessageMarker = 0U;
}

/* Send one frame of the emulated ECU. */
HAL_StatusTypeDef Generator_CAN_Send(const TrafficFrame *frame)
{
  Generator_CAN_SetTxHeader(frame);
  return HAL_FDCAN_AddMessageToTxFifoQ(&hfdcan1, &txHeader, frame->data);
}

uint32_t Generator_CAN_GetFifoLost(void)
{
  return can_rx_fifo_lost_events;
}

/* Both controllers leave the bus at once, like an ECU that loses its supply:
 * a frame on its way is cut off, nothing is acknowledged. */
HAL_StatusTypeDef Generator_CAN_SwitchOff(void)
{
  HAL_StatusTypeDef status1 = HAL_FDCAN_Stop(&hfdcan1);
  HAL_StatusTypeDef status2 = HAL_FDCAN_Stop(&hfdcan2);

  return ((status1 == HAL_OK) && (status2 == HAL_OK)) ? HAL_OK : HAL_ERROR;
}

void Generator_CAN_ResetStatistics(void)
{
  uint32_t i;

  can_tx_count = 0U;
  can_rx_count = 0U;
  can_tx_error = 0U;

  can_rx_have_counter = 0U;
  can_rx_expected_counter = 0U;
  can_rx_first_counter = 0U;
  can_rx_last_counter = 0U;

  can_rx_sequence_errors = 0U;
  can_rx_forward_gap_frames = 0U;
  can_rx_backward_events = 0U;
  can_rx_id_errors = 0U;
  can_rx_dlc_errors = 0U;
  can_rx_header_errors = 0U;
  can_rx_payload_errors = 0U;
  can_rx_fifo_lost_events = 0U;
  can_rx_max_fifo_fill = 0U;

  can_rx_last_bad_expected = 0U;
  can_rx_last_bad_counter = 0U;
  can_rx_last_bad_id = 0U;
  can_rx_last_bad_dlc = 0U;

  for (i = 0U; i < 64U; i++)
  {
    can_rx_last_bad_data[i] = 0U;
  }

  last_report_tick = HAL_GetTick();
  StressControl_CounterRestarted();
}

static HAL_StatusTypeDef Generator_CAN_ConfigureHandle(
    FDCAN_HandleTypeDef *hfdcan,
    uint8_t can_fd,
    uint32_t nominal_bitrate,
    uint32_t data_bitrate)
{
  uint32_t nominal_prescaler;
  uint32_t nominal_seg1 = 139U;
  uint32_t nominal_seg2 = 20U;
  uint32_t data_prescaler = 1U;
  uint32_t data_sjw = 3U;
  uint32_t data_seg1 = 12U;
  uint32_t data_seg2 = 3U;

  /*
   * 80 MHz / (prescaler * (1 + 139 + 20)), sample point 87.5%.
   * Keep the prescaler small. A node switches to the data rate at a time step
   * of its nominal prescaler. With a prescaler of 40 a step is as long as two
   * data bits at 4 Mbit/s, and FDCAN2, which starts at another moment than
   * FDCAN1, could read the data in the wrong place until the next restart.
   */
  switch (nominal_bitrate)
  {
  case 125000UL:
  case 250000UL:
  case 500000UL:
    nominal_prescaler = 500000UL / nominal_bitrate;
    break;
  case 1000000UL:
    /* 80 MHz / (1 + 69 + 10), sample point 87.5%. */
    nominal_prescaler = 1U;
    nominal_seg1 = 69U;
    nominal_seg2 = 10U;
    break;
  default:
    return HAL_ERROR;
  }

  if (can_fd != 0U)
  {
    if (data_bitrate == GENERATOR_CAN_DBITRATE_5M)
    {
      /* 80 MHz / (1 * (1 + 12 + 3)) = 5 Mbit/s, SP=81.25%. */
      data_prescaler = 1U;
      data_sjw = 3U;
      data_seg1 = 12U;
      data_seg2 = 3U;
    }
    else if ((data_bitrate == 1000000UL) ||
             (data_bitrate == 2000000UL) ||
             (data_bitrate == 4000000UL))
    {
      /* 80 MHz / (prescaler * (1 + 15 + 4)), SP=80%. */
      data_prescaler = 4000000UL / data_bitrate;
      data_sjw = 4U;
      data_seg1 = 15U;
      data_seg2 = 4U;
    }
    else
    {
      return HAL_ERROR;
    }
  }

  hfdcan->Init.FrameFormat = (can_fd != 0U) ?
                             FDCAN_FRAME_FD_BRS : FDCAN_FRAME_CLASSIC;
  hfdcan->Init.NominalPrescaler = nominal_prescaler;
  hfdcan->Init.NominalSyncJumpWidth = nominal_seg2;
  hfdcan->Init.NominalTimeSeg1 = nominal_seg1;
  hfdcan->Init.NominalTimeSeg2 = nominal_seg2;
  hfdcan->Init.DataPrescaler = data_prescaler;
  hfdcan->Init.DataSyncJumpWidth = data_sjw;
  hfdcan->Init.DataTimeSeg1 = data_seg1;
  hfdcan->Init.DataTimeSeg2 = data_seg2;

  return HAL_FDCAN_Init(hfdcan);
}

void Generator_CAN_PrintStatus(void)
{
  char msg[256];
  int length;

  if (generator_can_fd != 0U)
  {
    length = snprintf(
        msg,
        sizeof(msg),
        "CAN STATUS mode=FD+BRS nominal=%lu data=%lu payload=%lu "
        "N[brp=%lu sjw=%lu seg1=%lu seg2=%lu] "
        "D[brp=%lu sjw=%lu seg1=%lu seg2=%lu]\r\n",
        (unsigned long)generator_nominal_bitrate,
        (unsigned long)generator_data_bitrate,
        (unsigned long)Traffic_MaxLength(StressControl_GetConfig()),
        (unsigned long)hfdcan1.Init.NominalPrescaler,
        (unsigned long)hfdcan1.Init.NominalSyncJumpWidth,
        (unsigned long)hfdcan1.Init.NominalTimeSeg1,
        (unsigned long)hfdcan1.Init.NominalTimeSeg2,
        (unsigned long)hfdcan1.Init.DataPrescaler,
        (unsigned long)hfdcan1.Init.DataSyncJumpWidth,
        (unsigned long)hfdcan1.Init.DataTimeSeg1,
        (unsigned long)hfdcan1.Init.DataTimeSeg2);
  }
  else
  {
    length = snprintf(
        msg,
        sizeof(msg),
        "CAN STATUS mode=CLASSIC nominal=%lu payload=%lu "
        "N[brp=%lu sjw=%lu seg1=%lu seg2=%lu]\r\n",
        (unsigned long)generator_nominal_bitrate,
        (unsigned long)Traffic_MaxLength(StressControl_GetConfig()),
        (unsigned long)hfdcan1.Init.NominalPrescaler,
        (unsigned long)hfdcan1.Init.NominalSyncJumpWidth,
        (unsigned long)hfdcan1.Init.NominalTimeSeg1,
        (unsigned long)hfdcan1.Init.NominalTimeSeg2);
  }

  if (length > 0)
  {
    (void)Console_UART_Transmit(&huart1,
                                (const uint8_t *)msg,
                                (uint16_t)length,
                                0U);
  }
}

static HAL_StatusTypeDef Generator_CAN_Configure(
    uint8_t can_fd,
    uint32_t nominal_bitrate,
    uint32_t data_bitrate)
{
  HAL_StatusTypeDef status;

  /* Stop the transmitter first so CAN2 is still available to ACK it. */
  if ((hfdcan1.State == HAL_FDCAN_STATE_BUSY) &&
      (HAL_FDCAN_Stop(&hfdcan1) != HAL_OK))
  {
    Generator_CAN_SendText("CAN config failed: cannot stop FDCAN1\r\n");
    return HAL_ERROR;
  }

  if ((hfdcan2.State == HAL_FDCAN_STATE_BUSY) &&
      (HAL_FDCAN_Stop(&hfdcan2) != HAL_OK))
  {
    Generator_CAN_SendText("CAN config failed: cannot stop FDCAN2\r\n");
    return HAL_ERROR;
  }

  /* Clears the error counters too. Otherwise the errors of one test bring the
   * next one closer to bus-off. Both controllers are set up again below. */
  __HAL_RCC_FDCAN_FORCE_RESET();
  __HAL_RCC_FDCAN_RELEASE_RESET();

  status = Generator_CAN_ConfigureHandle(&hfdcan1,
                                         can_fd,
                                         nominal_bitrate,
                                         data_bitrate);
  if (status != HAL_OK)
  {
    Generator_CAN_SendText("CAN config failed: FDCAN1 init\r\n");
    return status;
  }

  status = Generator_CAN_ConfigureHandle(&hfdcan2,
                                         can_fd,
                                         nominal_bitrate,
                                         data_bitrate);
  if (status != HAL_OK)
  {
    Generator_CAN_SendText("CAN config failed: FDCAN2 init\r\n");
    return status;
  }

  if (HAL_FDCAN_ConfigGlobalFilter(&hfdcan2,
                                   FDCAN_ACCEPT_IN_RX_FIFO0,
                                   FDCAN_ACCEPT_IN_RX_FIFO0,
                                   FDCAN_FILTER_REMOTE,
                                   FDCAN_FILTER_REMOTE) != HAL_OK)
  {
    Generator_CAN_SendText("CAN config failed: FDCAN2 filter\r\n");
    return HAL_ERROR;
  }

  /* Receiver/ACK node always starts before the traffic generator. */
  if (HAL_FDCAN_Start(&hfdcan2) != HAL_OK)
  {
    Generator_CAN_SendText("CAN config failed: cannot start FDCAN2\r\n");
    return HAL_ERROR;
  }

  if (HAL_FDCAN_Start(&hfdcan1) != HAL_OK)
  {
    (void)HAL_FDCAN_Stop(&hfdcan2);
    Generator_CAN_SendText("CAN config failed: cannot start FDCAN1\r\n");
    return HAL_ERROR;
  }

  can_busoff_active = 0U;
  return HAL_OK;
}

/* New bus mode. The frame plan goes back to its defaults: ID 0x100, longest
 * frame of the mode, no frame limit. */
HAL_StatusTypeDef Generator_CAN_ApplyConfig(
    uint8_t can_fd,
    uint32_t nominal_bitrate,
    uint32_t data_bitrate)
{
  HAL_StatusTypeDef status = Generator_CAN_Configure(can_fd,
                                                     nominal_bitrate,
                                                     data_bitrate);
  if (status != HAL_OK)
  {
    return status;
  }

  generator_can_fd = (can_fd != 0U) ? 1U : 0U;
  generator_nominal_bitrate = nominal_bitrate;
  generator_data_bitrate = (can_fd != 0U) ? data_bitrate : 0U;

  StressControl_BusConfigured(generator_can_fd);
  Generator_CAN_ResetStatistics();
  Generator_CAN_PrintStatus();

  return HAL_OK;
}
/* Same bus mode again: drops the TX queue. */
HAL_StatusTypeDef Generator_CAN_Reinit(void)
{
  return Generator_CAN_Configure(generator_can_fd,
                                 generator_nominal_bitrate,
                                 generator_data_bitrate);
}

/* Wait until all queued frames were sent and received by FDCAN2. */
HAL_StatusTypeDef Generator_CAN_Drain(void)
{
  uint32_t start = HAL_GetTick();

  while (hfdcan1.Instance->TXBRP != 0U)
  {
    Generator_CAN_ServiceRx();
    StressControl_PumpUart();

    if ((HAL_GetTick() - start) > GENERATOR_CAN_DRAIN_MS(generator_nominal_bitrate))
    {
      return HAL_TIMEOUT;
    }
  }

  /* FDCAN2 stores the last frame within microseconds. */
  HAL_Delay(1U);
  Generator_CAN_ServiceRx();
  StressControl_PumpUart();
  return HAL_OK;
}

static void Generator_CAN_PassToEcu(const FDCAN_RxHeaderTypeDef *header,
                                    const uint8_t *data)
{
  TrafficFrame frame = {0};

  frame.id = header->Identifier;
  frame.extended = (header->IdType == FDCAN_EXTENDED_ID) ? 1U : 0U;
  frame.remote = (header->RxFrameType == FDCAN_REMOTE_FRAME) ? 1U : 0U;
  frame.fd = (header->FDFormat == FDCAN_FD_CAN) ? 1U : 0U;
  frame.brs = (header->BitRateSwitch == FDCAN_BRS_ON) ? 1U : 0U;
  frame.dlc = (uint8_t)header->DataLength;
  if (frame.remote == 0U)
  {
    frame.length = (uint8_t)Traffic_DlcToLength(frame.dlc);
    if ((frame.fd == 0U) && (frame.length > 8U))
    {
      frame.length = 8U;
    }
    memcpy(frame.data, data, frame.length);
  }
  StressControl_EcuOnFrame(&frame);
}

/* Receive everything in the FDCAN2 FIFO: for the emulated ECU, or to validate
 * the traffic of the generator. */
static void Generator_CAN_ServiceRx(void)
{
  const TrafficConfig *config = StressControl_GetConfig();

  /*
   * Observe FIFO pressure before draining it.  This allows a sequence gap
   * at CAN2 to be distinguished from a generator-side FIFO overflow.
   */
  uint32_t rx_fill = HAL_FDCAN_GetRxFifoFillLevel(&hfdcan2, FDCAN_RX_FIFO0);

  if (rx_fill > can_rx_max_fifo_fill)
  {
    can_rx_max_fifo_fill = rx_fill;
  }

  if (__HAL_FDCAN_GET_FLAG(&hfdcan2, FDCAN_FLAG_RX_FIFO0_MESSAGE_LOST))
  {
    can_rx_fifo_lost_events++;
    __HAL_FDCAN_CLEAR_FLAG(&hfdcan2, FDCAN_FLAG_RX_FIFO0_MESSAGE_LOST);
  }

  while (HAL_FDCAN_GetRxFifoFillLevel(&hfdcan2, FDCAN_RX_FIFO0) > 0)
  {
    FDCAN_RxHeaderTypeDef rxHeader;
    TrafficFrame expected;
    uint8_t rxData[64] = {0U};
    uint32_t expected_counter;
    uint32_t counter;
    uint32_t received_length;
    uint8_t bad = 0U;

    if (HAL_FDCAN_GetRxMessage(&hfdcan2,
                               FDCAN_RX_FIFO0,
                               &rxHeader,
                               rxData) != HAL_OK)
    {
      break;
    }

    can_rx_count++;

    if (StressControl_EcuActive() != 0U)
    {
      Generator_CAN_PassToEcu(&rxHeader, rxData);
      continue;
    }

    if (rxHeader.RxFrameType == FDCAN_REMOTE_FRAME)
    {
      counter = Traffic_CounterFromRemote(
          config,
          rxHeader.Identifier,
          (rxHeader.IdType == FDCAN_EXTENDED_ID) ? 1U : 0U,
          rxHeader.DataLength,
          can_rx_expected_counter);
    }
    else
    {
      /* A frame shorter than 4 bytes carries only the low counter bytes. */
      received_length = (rxHeader.DataLength < 4U) ? rxHeader.DataLength : 4U;
      counter = Traffic_CounterFromData(rxData,
                                        received_length,
                                        can_rx_expected_counter);
    }

    if (can_rx_have_counter == 0U)
    {
      can_rx_have_counter = 1U;
      can_rx_first_counter = counter;
      can_rx_expected_counter = counter;
    }

    expected_counter = can_rx_expected_counter;

    if (counter != expected_counter)
    {
      can_rx_sequence_errors++;
      bad = 1U;

      if (counter > expected_counter)
      {
        can_rx_forward_gap_frames += counter - expected_counter;
      }
      else
      {
        can_rx_backward_events++;
      }
    }

    /* Resynchronise so one event produces one sequence error. */
    can_rx_expected_counter = counter + 1U;
    can_rx_last_counter = counter;

    Traffic_BuildFrame(config, counter, &expected);

    if ((rxHeader.Identifier != expected.id) ||
        (rxHeader.IdType != ((expected.extended != 0U) ?
                             FDCAN_EXTENDED_ID : FDCAN_STANDARD_ID)))
    {
      can_rx_id_errors++;
      bad = 1U;
    }

    if (rxHeader.DataLength != expected.dlc)
    {
      can_rx_dlc_errors++;
      bad = 1U;
    }

    /* An unplanned error passive mark is no fault of the frame: FDCAN1 sets
     * it by itself after many bus errors. */
    if (((expected.esi != 0U) &&
         (rxHeader.ErrorStateIndicator != FDCAN_ESI_PASSIVE)) ||
        (rxHeader.RxFrameType != ((expected.remote != 0U) ?
                                  FDCAN_REMOTE_FRAME : FDCAN_DATA_FRAME)) ||
        (rxHeader.FDFormat != ((expected.fd != 0U) ?
                               FDCAN_FD_CAN : FDCAN_CLASSIC_CAN)) ||
        (rxHeader.BitRateSwitch != ((expected.brs != 0U) ?
                                    FDCAN_BRS_ON : FDCAN_BRS_OFF)))
    {
      can_rx_header_errors++;
      bad = 1U;
    }

    if (memcmp(rxData, expected.data, expected.length) != 0)
    {
      can_rx_payload_errors++;
      bad = 1U;
    }

    if (bad != 0U)
    {
      can_rx_last_bad_expected = expected_counter;
      can_rx_last_bad_counter = counter;
      can_rx_last_bad_id = rxHeader.Identifier;
      can_rx_last_bad_dlc = rxHeader.DataLength;
      memcpy(can_rx_last_bad_data, rxData, sizeof(can_rx_last_bad_data));
    }
  }
}

/*
 * After too many errors (cables moved, short circuit) a CAN controller goes
 * bus-off and sets CCCR.INIT. Without help it stays silent until reset. Clear
 * INIT after a pause; the controller then waits for a quiet bus and continues
 * with the queued frames, so the sequence has no gap.
 */
static void Generator_CAN_RecoverBusOff(void)
{
  uint8_t off1 = ((hfdcan1.Instance->CCCR & FDCAN_CCCR_INIT) != 0U) ? 1U : 0U;
  uint8_t off2 = ((hfdcan2.Instance->CCCR & FDCAN_CCCR_INIT) != 0U) ? 1U : 0U;
  char msg[96];

  if (((off1 == 0U) && (off2 == 0U)) ||
      (StressControl_EcuSwitchedOff() != 0U))
  {
    can_busoff_active = 0U;
    return;
  }

  if (can_busoff_active == 0U)
  {
    can_busoff_active = 1U;
    can_busoff_tick = HAL_GetTick();
    can_busoff_count++;
    return;
  }

  if ((HAL_GetTick() - can_busoff_tick) < GENERATOR_CAN_BUSOFF_MS)
  {
    return;
  }

  can_busoff_active = 0U;
  CLEAR_BIT(hfdcan2.Instance->CCCR, FDCAN_CCCR_INIT);
  CLEAR_BIT(hfdcan1.Instance->CCCR, FDCAN_CCCR_INIT);

  (void)snprintf(msg, sizeof(msg),
                 "BUSOFF count=%lu FDCAN1=%u FDCAN2=%u, restarting\r\n",
                 (unsigned long)can_busoff_count,
                 (unsigned)off1,
                 (unsigned)off2);
  Generator_CAN_SendText(msg);
}

/* One line when a "count <n>" run has finished. Test scripts wait for it. */
static void Generator_CAN_ReportDone(void)
{
  char msg[192];

  if (StressControl_TakeDoneEvent() == 0U)
  {
    return;
  }

  Generator_CAN_ServiceRx();

  (void)snprintf(msg, sizeof(msg),
                 "GENDONE sent=%lu rx=%lu seqErr=%lu idErr=%lu dlcErr=%lu "
                 "hdrErr=%lu payErr=%lu fifoLost=%lu disturbed=%lu\r\n",
                 (unsigned long)can_tx_count,
                 (unsigned long)can_rx_count,
                 (unsigned long)can_rx_sequence_errors,
                 (unsigned long)can_rx_id_errors,
                 (unsigned long)can_rx_dlc_errors,
                 (unsigned long)can_rx_header_errors,
                 (unsigned long)can_rx_payload_errors,
                 (unsigned long)can_rx_fifo_lost_events,
                 (unsigned long)StressControl_GetDisturbed());
  Generator_CAN_SendText(msg);
}
/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MPU Configuration--------------------------------------------------------*/
  MPU_Config();

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* Configure the peripherals common clocks */
  PeriphCommonClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_DMA_Init();
  MX_FDCAN1_Init();
  MX_FDCAN2_Init();
  MX_USART1_UART_Init();
  MX_USB_DEVICE_Init();
  /* USER CODE BEGIN 2 */
  const char msg[] =
      "\r\n"
      "================================\r\n"
      " CAN / CAN FD traffic generator\r\n"
      "================================\r\n"
      "Boot OK\r\n"
      "CPU          : 400 MHz\r\n"
      "Default      : CAN FD+BRS 1 Mbit/s / 5 Mbit/s\r\n"
      "Pattern      : ID=100 counter + deterministic pattern\r\n"
      "CAN2         : independent RX validator / ACK node enabled\r\n"
      "Type ? for runtime commands\r\n"
      "\r\n";

  HAL_UART_Transmit(&huart1,
                    (uint8_t *)msg,
                    sizeof(msg) - 1,
                    HAL_MAX_DELAY);

  StressControl_Init();

  /* Same bit timing after a reset as after a 'can' command. */
  if ((Generator_CAN_ConfigureHandle(&hfdcan1, generator_can_fd,
                                     generator_nominal_bitrate,
                                     generator_data_bitrate) != HAL_OK) ||
      (Generator_CAN_ConfigureHandle(&hfdcan2, generator_can_fd,
                                     generator_nominal_bitrate,
                                     generator_data_bitrate) != HAL_OK))
  {
      Error_Handler();
  }

  /* CAN2 accepts all non-matching standard/extended frames into FIFO0 */
  if (HAL_FDCAN_ConfigGlobalFilter(&hfdcan2,
                                   FDCAN_ACCEPT_IN_RX_FIFO0,
                                   FDCAN_ACCEPT_IN_RX_FIFO0,
                                   FDCAN_FILTER_REMOTE,
                                   FDCAN_FILTER_REMOTE) != HAL_OK)
  {
      Error_Handler();
  }

  /*
   * Start receiver first.
   * CAN2 must be active before CAN1 starts transmitting,
   * because CAN2 provides the ACK.
   */
  if (HAL_FDCAN_Start(&hfdcan2) != HAL_OK)
  {
      Error_Handler();
  }

  if (HAL_FDCAN_Start(&hfdcan1) != HAL_OK)
  {
      Error_Handler();
  }

  Generator_CAN_ResetStatistics();
  Generator_CAN_PrintStatus();

  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */

      /* A command may change the plan and restart the counter, so commands
       * are handled only here, before a frame is built. */
      while (StressControl_Poll(), HAL_FDCAN_GetTxFifoFreeLevel(&hfdcan1) > 0)
      {
          TrafficFrame frame;

          Traffic_BuildFrame(StressControl_GetConfig(), can_tx_count, &frame);
          Generator_CAN_SetTxHeader(&frame);

          if (HAL_FDCAN_AddMessageToTxFifoQ(&hfdcan1,
                                            &txHeader,
                                            frame.data) == HAL_OK)
          {
              can_tx_count++;
          }
          else
          {
              can_tx_error++;
              break;
          }
      }

      Generator_CAN_ServiceRx();
      StressControl_EcuPoll();
      Generator_CAN_RecoverBusOff();
      Generator_CAN_ReportDone();

      /* Print status once per second. */
      uint32_t now = HAL_GetTick();

      if ((now - last_report_tick) >= 1000)
      {
          last_report_tick = now;

          FDCAN_ProtocolStatusTypeDef ps1 = {0};
          FDCAN_ProtocolStatusTypeDef ps2 = {0};

          FDCAN_ErrorCountersTypeDef ec1 = {0};
          FDCAN_ErrorCountersTypeDef ec2 = {0};

          HAL_FDCAN_GetProtocolStatus(&hfdcan1, &ps1);
          HAL_FDCAN_GetProtocolStatus(&hfdcan2, &ps2);

          HAL_FDCAN_GetErrorCounters(&hfdcan1, &ec1);
          HAL_FDCAN_GetErrorCounters(&hfdcan2, &ec2);

          uint32_t txFree =
              HAL_FDCAN_GetTxFifoFreeLevel(&hfdcan1);

          uint32_t rxFill =
              HAL_FDCAN_GetRxFifoFillLevel(&hfdcan2, FDCAN_RX_FIFO0);

          char status_msg[320];

          int status_len = snprintf(
              status_msg,
              sizeof(status_msg),
              "TXQ=%lu RX=%lu ADDERR=%lu free=%lu rxFill=%lu "
              "| C1 TEC=%lu REC=%lu EP=%lu BO=%lu LEC=%lu "
              "| C2 TEC=%lu REC=%lu EP=%lu BO=%lu LEC=%lu\r\n",
              (unsigned long)can_tx_count,
              (unsigned long)can_rx_count,
              (unsigned long)can_tx_error,
              (unsigned long)txFree,
              (unsigned long)rxFill,

              (unsigned long)ec1.TxErrorCnt,
              (unsigned long)ec1.RxErrorCnt,
              (unsigned long)ps1.ErrorPassive,
              (unsigned long)ps1.BusOff,
              (unsigned long)ps1.LastErrorCode,

              (unsigned long)ec2.TxErrorCnt,
              (unsigned long)ec2.RxErrorCnt,
              (unsigned long)ps2.ErrorPassive,
              (unsigned long)ps2.BusOff,
              (unsigned long)ps2.LastErrorCode);

          HAL_UART_Transmit(&huart1,
                            (uint8_t *)status_msg,
                            status_len,
                            HAL_MAX_DELAY);

          if (StressControl_EcuActive() != 0U)
          {
              StressControl_EcuPrintStatus();
              continue;
          }

          char check_msg[320];

          int check_len = snprintf(
              check_msg,
              sizeof(check_msg),
              "GENCHK first=%lu last=%lu seqErr=%lu gap=%lu back=%lu "
              "idErr=%lu dlcErr=%lu hdrErr=%lu payErr=%lu "
              "fifoLost=%lu maxFIFO=%lu\r\n",
              (unsigned long)can_rx_first_counter,
              (unsigned long)can_rx_last_counter,
              (unsigned long)can_rx_sequence_errors,
              (unsigned long)can_rx_forward_gap_frames,
              (unsigned long)can_rx_backward_events,
              (unsigned long)can_rx_id_errors,
              (unsigned long)can_rx_dlc_errors,
              (unsigned long)can_rx_header_errors,
              (unsigned long)can_rx_payload_errors,
              (unsigned long)can_rx_fifo_lost_events,
              (unsigned long)can_rx_max_fifo_fill);

          HAL_UART_Transmit(&huart1,
                            (uint8_t *)check_msg,
                            check_len,
                            HAL_MAX_DELAY);

          if ((can_rx_sequence_errors != 0U) ||
              (can_rx_id_errors != 0U) ||
              (can_rx_dlc_errors != 0U) ||
              (can_rx_header_errors != 0U) ||
              (can_rx_payload_errors != 0U))
          {
              char detail_msg[320];

              int detail_len = snprintf(
                  detail_msg,
                  sizeof(detail_msg),
                  "GENBAD exp=%lu got=%lu ID=%03lX DLCcode=%lu "
                  "DATA=%02X %02X %02X %02X %02X %02X %02X %02X\r\n",
                  (unsigned long)can_rx_last_bad_expected,
                  (unsigned long)can_rx_last_bad_counter,
                  (unsigned long)can_rx_last_bad_id,
                  (unsigned long)can_rx_last_bad_dlc,
                  can_rx_last_bad_data[0], can_rx_last_bad_data[1],
                  can_rx_last_bad_data[2], can_rx_last_bad_data[3],
                  can_rx_last_bad_data[4], can_rx_last_bad_data[5],
                  can_rx_last_bad_data[6], can_rx_last_bad_data[7]);

              HAL_UART_Transmit(&huart1,
                                (uint8_t *)detail_msg,
                                detail_len,
                                HAL_MAX_DELAY);
          }
      }
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Supply configuration update enable
  */
  HAL_PWREx_ConfigSupply(PWR_LDO_SUPPLY);

  /** Configure the main internal regulator output voltage
  */
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  while(!__HAL_PWR_GET_FLAG(PWR_FLAG_VOSRDY)) {}

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLM = 1;
  RCC_OscInitStruct.PLL.PLLN = 100;
  RCC_OscInitStruct.PLL.PLLP = 2;
  RCC_OscInitStruct.PLL.PLLQ = 3;
  RCC_OscInitStruct.PLL.PLLR = 2;
  RCC_OscInitStruct.PLL.PLLRGE = RCC_PLL1VCIRANGE_3;
  RCC_OscInitStruct.PLL.PLLVCOSEL = RCC_PLL1VCOWIDE;
  RCC_OscInitStruct.PLL.PLLFRACN = 0;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2
                              |RCC_CLOCKTYPE_D3PCLK1|RCC_CLOCKTYPE_D1PCLK1;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.SYSCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_HCLK_DIV2;
  RCC_ClkInitStruct.APB3CLKDivider = RCC_APB3_DIV2;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_APB1_DIV2;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_APB2_DIV2;
  RCC_ClkInitStruct.APB4CLKDivider = RCC_APB4_DIV2;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_2) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief Peripherals Common Clock Configuration
  * @retval None
  */
void PeriphCommonClock_Config(void)
{
  RCC_PeriphCLKInitTypeDef PeriphClkInitStruct = {0};

  /** Initializes the peripherals clock
  */
  PeriphClkInitStruct.PeriphClockSelection = RCC_PERIPHCLK_FDCAN;
  PeriphClkInitStruct.PLL2.PLL2M = 1;
  PeriphClkInitStruct.PLL2.PLL2N = 20;
  PeriphClkInitStruct.PLL2.PLL2P = 2;
  PeriphClkInitStruct.PLL2.PLL2Q = 2;
  PeriphClkInitStruct.PLL2.PLL2R = 2;
  PeriphClkInitStruct.PLL2.PLL2RGE = RCC_PLL2VCIRANGE_3;
  PeriphClkInitStruct.PLL2.PLL2VCOSEL = RCC_PLL2VCOMEDIUM;
  PeriphClkInitStruct.PLL2.PLL2FRACN = 0;
  PeriphClkInitStruct.FdcanClockSelection = RCC_FDCANCLKSOURCE_PLL2;
  if (HAL_RCCEx_PeriphCLKConfig(&PeriphClkInitStruct) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief FDCAN1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_FDCAN1_Init(void)
{

  /* USER CODE BEGIN FDCAN1_Init 0 */

  /* USER CODE END FDCAN1_Init 0 */

  /* USER CODE BEGIN FDCAN1_Init 1 */

  /* USER CODE END FDCAN1_Init 1 */
  hfdcan1.Instance = FDCAN1;
  hfdcan1.Init.FrameFormat = FDCAN_FRAME_FD_BRS;
  hfdcan1.Init.Mode = FDCAN_MODE_NORMAL;
  hfdcan1.Init.AutoRetransmission = ENABLE;
  hfdcan1.Init.TransmitPause = DISABLE;
  hfdcan1.Init.ProtocolException = DISABLE;
  hfdcan1.Init.NominalPrescaler = 5;
  hfdcan1.Init.NominalSyncJumpWidth = 2;
  hfdcan1.Init.NominalTimeSeg1 = 13;
  hfdcan1.Init.NominalTimeSeg2 = 2;
  hfdcan1.Init.DataPrescaler = 1;
  hfdcan1.Init.DataSyncJumpWidth = 3;
  hfdcan1.Init.DataTimeSeg1 = 12;
  hfdcan1.Init.DataTimeSeg2 = 3;
  hfdcan1.Init.MessageRAMOffset = 0;
  hfdcan1.Init.StdFiltersNbr = 0;
  hfdcan1.Init.ExtFiltersNbr = 0;
  hfdcan1.Init.RxFifo0ElmtsNbr = 0;
  hfdcan1.Init.RxFifo0ElmtSize = FDCAN_DATA_BYTES_8;
  hfdcan1.Init.RxFifo1ElmtsNbr = 0;
  hfdcan1.Init.RxFifo1ElmtSize = FDCAN_DATA_BYTES_8;
  hfdcan1.Init.RxBuffersNbr = 0;
  hfdcan1.Init.RxBufferSize = FDCAN_DATA_BYTES_8;
  hfdcan1.Init.TxEventsNbr = 0;
  hfdcan1.Init.TxBuffersNbr = 0;
  hfdcan1.Init.TxFifoQueueElmtsNbr = 32;
  hfdcan1.Init.TxFifoQueueMode = FDCAN_TX_FIFO_OPERATION;
  hfdcan1.Init.TxElmtSize = FDCAN_DATA_BYTES_64;
  if (HAL_FDCAN_Init(&hfdcan1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN FDCAN1_Init 2 */

  /* USER CODE END FDCAN1_Init 2 */

}

/**
  * @brief FDCAN2 Initialization Function
  * @param None
  * @retval None
  */
static void MX_FDCAN2_Init(void)
{

  /* USER CODE BEGIN FDCAN2_Init 0 */

  /* USER CODE END FDCAN2_Init 0 */

  /* USER CODE BEGIN FDCAN2_Init 1 */

  /* USER CODE END FDCAN2_Init 1 */
  hfdcan2.Instance = FDCAN2;
  hfdcan2.Init.FrameFormat = FDCAN_FRAME_FD_BRS;
  hfdcan2.Init.Mode = FDCAN_MODE_NORMAL;
  hfdcan2.Init.AutoRetransmission = DISABLE;
  hfdcan2.Init.TransmitPause = DISABLE;
  hfdcan2.Init.ProtocolException = DISABLE;
  hfdcan2.Init.NominalPrescaler = 5;
  hfdcan2.Init.NominalSyncJumpWidth = 2;
  hfdcan2.Init.NominalTimeSeg1 = 13;
  hfdcan2.Init.NominalTimeSeg2 = 2;
  hfdcan2.Init.DataPrescaler = 1;
  hfdcan2.Init.DataSyncJumpWidth = 3;
  hfdcan2.Init.DataTimeSeg1 = 12;
  hfdcan2.Init.DataTimeSeg2 = 3;
  hfdcan2.Init.MessageRAMOffset = 576;
  hfdcan2.Init.StdFiltersNbr = 0;
  hfdcan2.Init.ExtFiltersNbr = 0;
  hfdcan2.Init.RxFifo0ElmtsNbr = 32;
  hfdcan2.Init.RxFifo0ElmtSize = FDCAN_DATA_BYTES_64;
  hfdcan2.Init.RxFifo1ElmtsNbr = 0;
  hfdcan2.Init.RxFifo1ElmtSize = FDCAN_DATA_BYTES_64;
  hfdcan2.Init.RxBuffersNbr = 0;
  hfdcan2.Init.RxBufferSize = FDCAN_DATA_BYTES_64;
  hfdcan2.Init.TxEventsNbr = 0;
  hfdcan2.Init.TxBuffersNbr = 0;
  hfdcan2.Init.TxFifoQueueElmtsNbr = 0;
  hfdcan2.Init.TxFifoQueueMode = FDCAN_TX_FIFO_OPERATION;
  hfdcan2.Init.TxElmtSize = FDCAN_DATA_BYTES_8;
  if (HAL_FDCAN_Init(&hfdcan2) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN FDCAN2_Init 2 */

  /* USER CODE END FDCAN2_Init 2 */

}

/**
  * @brief USART1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_USART1_UART_Init(void)
{

  /* USER CODE BEGIN USART1_Init 0 */

  /* USER CODE END USART1_Init 0 */

  /* USER CODE BEGIN USART1_Init 1 */

  /* USER CODE END USART1_Init 1 */
  huart1.Instance = USART1;
  huart1.Init.BaudRate = 115200;
  huart1.Init.WordLength = UART_WORDLENGTH_8B;
  huart1.Init.StopBits = UART_STOPBITS_1;
  huart1.Init.Parity = UART_PARITY_NONE;
  huart1.Init.Mode = UART_MODE_TX_RX;
  huart1.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  huart1.Init.OverSampling = UART_OVERSAMPLING_16;
  huart1.Init.OneBitSampling = UART_ONE_BIT_SAMPLE_DISABLE;
  huart1.Init.ClockPrescaler = UART_PRESCALER_DIV1;
  huart1.AdvancedInit.AdvFeatureInit = UART_ADVFEATURE_NO_INIT;
  if (HAL_UART_Init(&huart1) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_UARTEx_SetTxFifoThreshold(&huart1, UART_TXFIFO_THRESHOLD_1_8) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_UARTEx_SetRxFifoThreshold(&huart1, UART_RXFIFO_THRESHOLD_1_8) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_UARTEx_DisableFifoMode(&huart1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN USART1_Init 2 */
  /* 16-byte FIFO: the main loop may take longer than one byte time (87 us)
   * while it fills the CAN TX FIFO. */
  if (HAL_UARTEx_EnableFifoMode(&huart1) != HAL_OK)
  {
    Error_Handler();
  }

  /* USER CODE END USART1_Init 2 */

}

/**
  * Enable DMA controller clock
  */
static void MX_DMA_Init(void)
{

  /* DMA controller clock enable */
  __HAL_RCC_DMA1_CLK_ENABLE();

  /* DMA interrupt init */
  /* DMA1_Stream0_IRQn interrupt configuration */
  HAL_NVIC_SetPriority(DMA1_Stream0_IRQn, 0, 0);
  HAL_NVIC_EnableIRQ(DMA1_Stream0_IRQn);

}

/**
  * @brief GPIO Initialization Function
  * @param None
  * @retval None
  */
static void MX_GPIO_Init(void)
{
  GPIO_InitTypeDef GPIO_InitStruct = {0};
  /* USER CODE BEGIN MX_GPIO_Init_1 */

  /* USER CODE END MX_GPIO_Init_1 */

  /* GPIO Ports Clock Enable */
  __HAL_RCC_GPIOH_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(GPIOA, CAN1_STBM_Pin|CAN2_STBM_Pin, GPIO_PIN_RESET);

  /*Configure GPIO pins : CAN1_STBM_Pin CAN2_STBM_Pin */
  GPIO_InitStruct.Pin = CAN1_STBM_Pin|CAN2_STBM_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);

  /* USER CODE BEGIN MX_GPIO_Init_2 */

  /* USER CODE END MX_GPIO_Init_2 */
}

/* USER CODE BEGIN 4 */

/* USER CODE END 4 */

 /* MPU Configuration */

void MPU_Config(void)
{
  MPU_Region_InitTypeDef MPU_InitStruct = {0};

  /* Disables the MPU */
  HAL_MPU_Disable();

  /** Initializes and configures the Region and the memory to be protected
  */
  MPU_InitStruct.Enable = MPU_REGION_ENABLE;
  MPU_InitStruct.Number = MPU_REGION_NUMBER0;
  MPU_InitStruct.BaseAddress = 0x0;
  MPU_InitStruct.Size = MPU_REGION_SIZE_4GB;
  MPU_InitStruct.SubRegionDisable = 0x87;
  MPU_InitStruct.TypeExtField = MPU_TEX_LEVEL0;
  MPU_InitStruct.AccessPermission = MPU_REGION_NO_ACCESS;
  MPU_InitStruct.DisableExec = MPU_INSTRUCTION_ACCESS_DISABLE;
  MPU_InitStruct.IsShareable = MPU_ACCESS_SHAREABLE;
  MPU_InitStruct.IsCacheable = MPU_ACCESS_NOT_CACHEABLE;
  MPU_InitStruct.IsBufferable = MPU_ACCESS_NOT_BUFFERABLE;

  HAL_MPU_ConfigRegion(&MPU_InitStruct);
  /* Enables the MPU */
  HAL_MPU_Enable(MPU_PRIVILEGED_DEFAULT);

}

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */