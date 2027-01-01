/* Host test: gcc -Wall -Wextra -Werror -Iusb_console_stubs -I../Core/Inc
 * test_usb_console.c ../Core/Src/usb_console.c -o /tmp/usb_console_test */
#include "usb_console.h"
#include "usbd_cdc_if.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

USBD_HandleTypeDef hUsbDeviceHS;
uint8_t UserRxBufferHS[64];
void USBD_CDC_SetRxBuffer(USBD_HandleTypeDef *d, uint8_t *b) { (void)d; (void)b; }
uint8_t USBD_CDC_ReceivePacket(USBD_HandleTypeDef *d) { (void)d; return USBD_OK; }
uint8_t CDC_Transmit_HS(uint8_t *b, uint16_t n) { (void)b; (void)n; return USBD_OK; }
void HAL_NVIC_DisableIRQ(int i) { (void)i; }
void HAL_NVIC_EnableIRQ(int i) { (void)i; }

int main(void)
{
    uint8_t ch;
    uint32_t gen, old;
    uint8_t data[4096];
    memset(data, 'a', sizeof(data));
    UsbConsole_OnInit();
    UsbConsole_OnLineState(1U);
    UsbConsole_OnReceive((const uint8_t *)"old", 3);
    assert(UsbConsole_ReadByte(&ch, &gen) && ch == 'o');
    old = gen;
    UsbConsole_OnLineState(0U);
    UsbConsole_OnLineState(1U);
    UsbConsole_OnReceive((const uint8_t *)"new\n", 4);
    assert(UsbConsole_ReadByte(&ch, &gen) && ch == 'n' && gen != old);
    old = gen;
    UsbConsole_OnInit();
    UsbConsole_OnLineState(1U);
    assert(!UsbConsole_ReadByte(&ch, &gen) && gen != old);
    UsbConsole_OnReceive(data, sizeof(data));
    old = gen;
    UsbConsole_OnReceive(data, 64); /* unexpected packet while held: discard instead of overwrite */
    assert(!UsbConsole_ReadByte(&ch, &gen) && gen != old);
    UsbConsole_OnReceive((const uint8_t *)"x", 1);
    assert(UsbConsole_ReadByte(&ch, &gen) && ch == 'x');
    puts("usb_console.c: all checks passed");
    return 0;
}
