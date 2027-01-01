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

/* Comes out of UsbConsole_ReadByte() where a program opened the port or the cable
 * was plugged in: what the one before typed without its end is not to be used. The
 * same character from a program cancels its line, as in other consoles. */
#define USB_CONSOLE_CANCEL 0x18U

/* Main loop. */
void UsbConsole_Write(const uint8_t *data, uint32_t size);
uint8_t UsbConsole_ReadByte(uint8_t *byte);
void UsbConsole_Poll(void);

/* USB interrupt, called from usbd_cdc_if.c. */
void UsbConsole_OnInit(void);
void UsbConsole_OnLineState(uint16_t value);
void UsbConsole_OnReceive(const uint8_t *data, uint32_t size);

#ifdef __cplusplus
}
#endif

#endif /* USB_CONSOLE_H */
