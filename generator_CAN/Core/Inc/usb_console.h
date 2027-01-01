#ifndef USB_CONSOLE_H
#define USB_CONSOLE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * USB CDC side of the generator console (PB14/PB15, Full Speed).
 *
 * Output is a copy of the USART1 console and is dropped while no program has
 * the port open. Input is held back (USB NAK) while its buffer is full, so
 * long command lists arrive complete.
 */

/* Main loop. */
void UsbConsole_Write(const uint8_t *data, uint32_t size);
/* generation changes at disconnect/DTR transition, invalidating partial lines. */
uint8_t UsbConsole_ReadByte(uint8_t *byte, uint32_t *generation);
void UsbConsole_Poll(void);

/* USB interrupt, called from usbd_cdc_if.c. */
void UsbConsole_OnInit(void);
void UsbConsole_OnLineState(uint16_t value);
void UsbConsole_OnReceive(const uint8_t *data, uint32_t size);

#ifdef __cplusplus
}
#endif

#endif /* USB_CONSOLE_H */
