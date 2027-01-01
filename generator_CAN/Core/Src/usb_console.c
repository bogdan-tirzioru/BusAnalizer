#include "usb_console.h"

#include "usbd_cdc_if.h"
#include <stddef.h>

#define USB_CONSOLE_RING_SIZE   4096U   /* power of two */
#define USB_CONSOLE_PACKET      64U     /* Full Speed bulk packet */
#define USB_CONSOLE_CHUNK       512U
#define USB_CONSOLE_DTR         0x0001U

typedef struct
{
    uint8_t data[USB_CONSOLE_RING_SIZE];
    volatile uint32_t head;
    volatile uint32_t tail;
} UsbConsoleRing;

extern USBD_HandleTypeDef hUsbDeviceHS;

static UsbConsoleRing tx_ring;
static UsbConsoleRing rx_ring;
static uint8_t tx_chunk[USB_CONSOLE_CHUNK];
static volatile uint8_t port_open = 0U;
static volatile uint8_t rx_held = 0U;
static volatile uint32_t rx_generation;

static uint32_t UsbConsole_Used(const UsbConsoleRing *ring)
{
    return ring->head - ring->tail;
}

static void UsbConsole_ArmReceive(void)
{
    USBD_CDC_SetRxBuffer(&hUsbDeviceHS, UserRxBufferHS);
    (void)USBD_CDC_ReceivePacket(&hUsbDeviceHS);
}

/* USB IRQ only: the main loop reads the ring and generation together. */
static void UsbConsole_ResetInput(void)
{
    rx_ring.tail = rx_ring.head;
    rx_generation++;
}

void UsbConsole_OnInit(void)
{
    /* The class arms the first reception itself. */
    port_open = 0U;
    rx_held = 0U;
    UsbConsole_ResetInput();
}

void UsbConsole_OnLineState(uint16_t value)
{
    uint8_t open = ((value & USB_CONSOLE_DTR) != 0U) ? 1U : 0U;
    if (open != port_open)
    {
        UsbConsole_ResetInput();
        port_open = open;
    }
}

void UsbConsole_OnReceive(const uint8_t *data, uint32_t size)
{
    uint32_t i;

    /* Treat an unexpected oversized packet as a broken input stream. */
    if (size > (USB_CONSOLE_RING_SIZE - UsbConsole_Used(&rx_ring)))
    {
        UsbConsole_ResetInput();
        size = 0U;
    }
    if (port_open == 0U)
    {
        size = 0U;
    }
    for (i = 0U; i < size; i++)
    {
        rx_ring.data[rx_ring.head % USB_CONSOLE_RING_SIZE] = data[i];
        rx_ring.head++;
    }

    if ((USB_CONSOLE_RING_SIZE - UsbConsole_Used(&rx_ring)) >= USB_CONSOLE_PACKET)
    {
        UsbConsole_ArmReceive();
    }
    else
    {
        rx_held = 1U;
    }
}

uint8_t UsbConsole_ReadByte(uint8_t *byte, uint32_t *generation)
{
    uint8_t got = 0U;

    HAL_NVIC_DisableIRQ(OTG_HS_IRQn);
    *generation = rx_generation;
    if (UsbConsole_Used(&rx_ring) != 0U)
    {
        *byte = rx_ring.data[rx_ring.tail % USB_CONSOLE_RING_SIZE];
        rx_ring.tail++;
        got = 1U;
    }
    HAL_NVIC_EnableIRQ(OTG_HS_IRQn);
    return got;
}

void UsbConsole_Write(const uint8_t *data, uint32_t size)
{
    uint32_t i;

    if ((port_open == 0U) ||
        ((USB_CONSOLE_RING_SIZE - UsbConsole_Used(&tx_ring)) < size))
    {
        return;
    }

    for (i = 0U; i < size; i++)
    {
        tx_ring.data[tx_ring.head % USB_CONSOLE_RING_SIZE] = data[i];
        tx_ring.head++;
    }
}

void UsbConsole_Poll(void)
{
    USBD_CDC_HandleTypeDef *hcdc;
    uint32_t size;
    uint32_t i;

    if ((port_open == 0U) && (UsbConsole_Used(&tx_ring) != 0U))
    {
        tx_ring.tail = tx_ring.head;
    }

    if ((rx_held == 0U) && (UsbConsole_Used(&tx_ring) == 0U))
    {
        return;
    }

    /* The USB interrupt uses the same driver state. */
    HAL_NVIC_DisableIRQ(OTG_HS_IRQn);

    hcdc = (USBD_CDC_HandleTypeDef *)hUsbDeviceHS.pClassData;

    if ((hUsbDeviceHS.dev_state == USBD_STATE_CONFIGURED) && (hcdc != NULL))
    {
        if ((rx_held != 0U) &&
            ((USB_CONSOLE_RING_SIZE - UsbConsole_Used(&rx_ring)) >=
             USB_CONSOLE_PACKET))
        {
            rx_held = 0U;
            UsbConsole_ArmReceive();
        }

        size = UsbConsole_Used(&tx_ring);
        if ((size != 0U) && (hcdc->TxState == 0U))
        {
            if (size > USB_CONSOLE_CHUNK)
            {
                size = USB_CONSOLE_CHUNK;
            }

            for (i = 0U; i < size; i++)
            {
                tx_chunk[i] =
                    tx_ring.data[(tx_ring.tail + i) % USB_CONSOLE_RING_SIZE];
            }

            if (CDC_Transmit_HS(tx_chunk, (uint16_t)size) == (uint8_t)USBD_OK)
            {
                tx_ring.tail += size;
            }
        }
    }

    HAL_NVIC_EnableIRQ(OTG_HS_IRQn);
}
