/* PC test of usb_console.c: input over a new connection and with a full buffer.
 *
 *   gcc -Wall -Wextra -Werror -Istubs -I../Core/Inc -o /tmp/test_usb_console \
 *       test_usb_console.c ../Core/Src/usb_console.c && /tmp/test_usb_console
 */
#include "usb_console.h"

#include "usbd_cdc_if.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); \
                      exit(1); } } while (0)

USBD_HandleTypeDef hUsbDeviceHS;
uint8_t UserRxBufferHS[2048];
static USBD_CDC_HandleTypeDef cdc;
static int armed;

void USBD_CDC_SetRxBuffer(USBD_HandleTypeDef *device, uint8_t *buffer)
{ (void)device; CHECK(buffer == UserRxBufferHS); }
uint8_t USBD_CDC_ReceivePacket(USBD_HandleTypeDef *device)
{ (void)device; CHECK(!armed); armed = 1; return USBD_OK; }
uint8_t CDC_Transmit_HS(uint8_t *data, uint16_t size)
{ (void)data; (void)size; return USBD_OK; }

/* The PC has to wait (0) while reception is not armed. */
static int Send(const void *data, uint32_t size)
{
    if (!armed) { return 0; }
    armed = 0;
    memcpy(UserRxBufferHS, data, size);
    UsbConsole_OnReceive(UserRxBufferHS, size);
    return 1;
}
static void Open(void) { UsbConsole_OnLineState(1U); }
static void Close(void) { UsbConsole_OnLineState(0U); }
static void Plug(void) { UsbConsole_OnInit(); armed = 1; }   /* like the class */

/* What is left to be carried out, as in StressControl_Poll(). */
static const char *Lines(void)
{
    static char text[9000];
    uint32_t length = 0U;
    uint32_t line = 0U;
    uint8_t ch;

    while (UsbConsole_ReadByte(&ch) != 0U)
    {
        if (ch == USB_CONSOLE_CANCEL) { length = line; continue; }
        text[length++] = (char)ch;
        if (ch == '\r') { line = length; }
        if ((length % 100U) == 0U) { UsbConsole_Poll(); }
    }
    text[length] = 0;
    return text;
}

int main(void)
{
    char packet[64];
    uint32_t sent = 0U;
    uint32_t i;
    const char *text;

    hUsbDeviceHS.dev_state = USBD_STATE_CONFIGURED;
    hUsbDeviceHS.pClassData = &cdc;

    /* Half a command, then a new program, or the cable. */
    Plug(); Open();
    CHECK(Send("count 5\recu cl", 14U)); Close(); Open(); CHECK(Send("ear\r", 4U));
    CHECK(strcmp(Lines(), "count 5\rear\r") == 0);
    CHECK(Send("ecu cl", 6U)); Plug(); Open(); CHECK(Send("run\r", 4U));
    CHECK(strcmp(Lines(), "run\r") == 0);

    /* The buffer is full and the cable is plugged in again: nothing is overwritten. */
    memset(packet, 'x', sizeof(packet)); packet[63] = '\r';
    while (Send(packet, sizeof(packet))) { sent++; }
    CHECK(sent == 63U || sent == 64U);
    Plug(); Open(); packet[0] = 'N';
    CHECK(Send(packet, sizeof(packet))); CHECK(!armed);
    for (i = 0U; i < 5U; i++) { Close(); Open(); }
    text = Lines(); UsbConsole_Poll(); CHECK(armed);
    i = (uint32_t)strlen(text);
    if (i == (sent * 64U)) { text = Lines(); CHECK(strlen(text) == 64U && text[0] == 'N'); }
    else { CHECK(i == ((sent + 1U) * 64U) && text[sent * 64U] == 'N'); }
    puts("usb_console: all tests passed");
    return 0;
}
