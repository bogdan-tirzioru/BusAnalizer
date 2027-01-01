#include "usb_console.h"

#include "usbd_cdc_if.h"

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
/* A packet that did not fit into the ring: it waits in the buffer of the class. */
static const uint8_t *rx_waiting = NULL;
static uint32_t rx_waiting_size = 0U;

static uint32_t UsbConsole_Used(const UsbConsoleRing *ring)
{
    return ring->head - ring->tail;
}

static void UsbConsole_ArmReceive(void)
{
    USBD_CDC_SetRxBuffer(&hUsbDeviceHS, UserRxBufferHS);
    (void)USBD_CDC_ReceivePacket(&hUsbDeviceHS);
}

/* One byte more than a packet, for USB_CONSOLE_CANCEL. */
static uint8_t UsbConsole_HasRoom(void)
{
    return ((USB_CONSOLE_RING_SIZE - UsbConsole_Used(&rx_ring)) >
            USB_CONSOLE_PACKET) ? 1U : 0U;
}

static void UsbConsole_Store(const uint8_t *data, uint32_t size)
{
    uint32_t i;

    for (i = 0U; i < size; i++)
    {
        rx_ring.data[rx_ring.head % USB_CONSOLE_RING_SIZE] = data[i];
        rx_ring.head++;
    }
}

/* Only complete lines of the program before are carried out. */
static void UsbConsole_StartLine(void)
{
    static const uint8_t cancel = USB_CONSOLE_CANCEL;
    uint32_t used = UsbConsole_Used(&rx_ring);

    if ((used < USB_CONSOLE_RING_SIZE) &&
        ((used == 0U) ||
         (rx_ring.data[(rx_ring.head - 1U) % USB_CONSOLE_RING_SIZE] != cancel)))
    {
        UsbConsole_Store(&cancel, 1U);
    }
}

void UsbConsole_OnInit(void)
{
    /* The class arms the first reception itself. */
    port_open = 0U;
    rx_held = 0U;
    rx_waiting = NULL;
    UsbConsole_StartLine();
}

void UsbConsole_OnLineState(uint16_t value)
{
    uint8_t open = ((value & USB_CONSOLE_DTR) != 0U) ? 1U : 0U;

    if ((open != 0U) && (port_open == 0U))
    {
        UsbConsole_StartLine();
    }
    port_open = open;
}

void UsbConsole_OnReceive(const uint8_t *data, uint32_t size)
{
    /* Reception is armed only with a free packet, except for the first one after
     * UsbConsole_OnInit(). */
    if (UsbConsole_HasRoom() == 0U)
    {
        rx_waiting = data;
        rx_waiting_size = size;
        rx_held = 1U;
        return;
    }
    UsbConsole_Store(data, size);

    if (UsbConsole_HasRoom() != 0U)
    {
        UsbConsole_ArmReceive();
    }
    else
    {
        rx_held = 1U;
    }
}

uint8_t UsbConsole_ReadByte(uint8_t *byte)
{
    if (UsbConsole_Used(&rx_ring) == 0U)
    {
        return 0U;
    }

    *byte = rx_ring.data[rx_ring.tail % USB_CONSOLE_RING_SIZE];
    rx_ring.tail++;
    return 1U;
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
        if ((rx_held != 0U) && (UsbConsole_HasRoom() != 0U))
        {
            if (rx_waiting != NULL)
            {
                UsbConsole_Store(rx_waiting, rx_waiting_size);
                rx_waiting = NULL;
            }
            if (UsbConsole_HasRoom() != 0U)
            {
                rx_held = 0U;
                UsbConsole_ArmReceive();
            }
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
