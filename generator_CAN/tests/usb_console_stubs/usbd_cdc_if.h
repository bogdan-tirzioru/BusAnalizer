#ifndef TEST_USBD_CDC_IF_H
#define TEST_USBD_CDC_IF_H
#include <stdint.h>
typedef struct { uint32_t TxState; } USBD_CDC_HandleTypeDef;
typedef struct { void *pClassData; uint8_t dev_state; } USBD_HandleTypeDef;
#define USBD_STATE_CONFIGURED 1U
#define USBD_OK 0U
#define OTG_HS_IRQn 1
extern uint8_t UserRxBufferHS[64];
void USBD_CDC_SetRxBuffer(USBD_HandleTypeDef *, uint8_t *);
uint8_t USBD_CDC_ReceivePacket(USBD_HandleTypeDef *);
uint8_t CDC_Transmit_HS(uint8_t *, uint16_t);
void HAL_NVIC_DisableIRQ(int);
void HAL_NVIC_EnableIRQ(int);
#endif
