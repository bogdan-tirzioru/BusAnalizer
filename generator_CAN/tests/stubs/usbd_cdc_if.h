/* Just enough of ST's USB library to build usb_console.c on a PC. */
#ifndef USBD_CDC_IF_H
#define USBD_CDC_IF_H
#include <stddef.h>
#include <stdint.h>

typedef struct { int dev_state; void *pClassData; } USBD_HandleTypeDef;
typedef struct { uint32_t TxState; } USBD_CDC_HandleTypeDef;
#define USBD_STATE_CONFIGURED 3
#define USBD_OK 0U
#define HAL_NVIC_DisableIRQ(irq) ((void)0)
#define HAL_NVIC_EnableIRQ(irq) ((void)0)

extern uint8_t UserRxBufferHS[2048];
void USBD_CDC_SetRxBuffer(USBD_HandleTypeDef *device, uint8_t *buffer);
uint8_t USBD_CDC_ReceivePacket(USBD_HandleTypeDef *device);
uint8_t CDC_Transmit_HS(uint8_t *data, uint16_t size);
#endif
