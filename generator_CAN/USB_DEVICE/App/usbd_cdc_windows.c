#include "usbd_cdc_windows.h"

#include "usbd_cdc.h"
#include "usbd_desc.h"

#include <string.h>

#define CONFIG_HEADER_SIZE  9U
#define IAD_SIZE            8U
#define CONFIG_SIZE         (USB_CDC_CONFIG_DESC_SIZ + IAD_SIZE)

/* Interface association: interfaces 0 and 1 are one CDC ACM function. */
static const uint8_t iad[IAD_SIZE] =
{
  IAD_SIZE, 0x0BU, 0x00U, 0x02U, 0x02U, 0x02U, 0x01U, 0x00U
};

static USBD_ClassTypeDef st_class;
__ALIGN_BEGIN static uint8_t config[CONFIG_SIZE] __ALIGN_END;

/* Descriptor of the ST library with the association after its header. */
static uint8_t *AddIad(const uint8_t *st_config, uint16_t *length)
{
  (void)memcpy(config, st_config, CONFIG_HEADER_SIZE);
  (void)memcpy(&config[CONFIG_HEADER_SIZE], iad, IAD_SIZE);
  (void)memcpy(&config[CONFIG_HEADER_SIZE + IAD_SIZE],
               &st_config[CONFIG_HEADER_SIZE],
               USB_CDC_CONFIG_DESC_SIZ - CONFIG_HEADER_SIZE);
  config[2] = LOBYTE(CONFIG_SIZE);     /* wTotalLength */
  config[3] = HIBYTE(CONFIG_SIZE);
  *length = CONFIG_SIZE;
  return config;
}

static uint8_t *GetHSConfig(uint16_t *length)
{
  return AddIad(st_class.GetHSConfigDescriptor(length), length);
}

static uint8_t *GetFSConfig(uint16_t *length)
{
  return AddIad(st_class.GetFSConfigDescriptor(length), length);
}

static uint8_t *GetOtherSpeedConfig(uint16_t *length)
{
  return AddIad(st_class.GetOtherSpeedConfigDescriptor(length), length);
}

void USBD_CDC_WindowsFix(void)
{
  uint16_t length;
  uint8_t *device = HS_Desc.GetDeviceDescriptor(USBD_SPEED_FULL, &length);

  /* Class "miscellaneous", as the USB standard asks for with an association. */
  device[4] = 0xEFU;
  device[5] = 0x02U;
  device[6] = 0x01U;
  device[12] = 0x01U;                  /* bcdDevice 2.01: changed descriptors */

  st_class = USBD_CDC;
  USBD_CDC.GetHSConfigDescriptor = GetHSConfig;
  USBD_CDC.GetFSConfigDescriptor = GetFSConfig;
  USBD_CDC.GetOtherSpeedConfigDescriptor = GetOtherSpeedConfig;
}
