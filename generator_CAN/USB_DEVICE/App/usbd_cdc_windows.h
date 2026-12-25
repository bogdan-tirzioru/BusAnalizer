#ifndef USBD_CDC_WINDOWS_H
#define USBD_CDC_WINDOWS_H

/*
 * Makes the USB serial port work on Windows. The CubeMX descriptors don't say
 * that the two CDC interfaces are one function. Windows then makes a device of
 * each, and the COM port does not start (code 10).
 *
 * Call before USBD_RegisterClass(). It changes the descriptors at run time, so
 * CubeMX and updates of the ST library can't undo it.
 */
void USBD_CDC_WindowsFix(void);

#endif
