#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Install the high-speed USB CDC-ACM device (appears as a new COM/ttyACM). */
void usb_cdc_start(void);

/** True when the host has configured the CDC interface. */
bool usb_cdc_connected(void);

/** True when the USB device is mounted/configured by a host. */
bool usb_cdc_mounted(void);

/** Non-blocking read. Returns bytes read (0 = nothing available). */
int usb_cdc_read(uint8_t *buf, size_t len);

/** Queue bytes to the host and flush. */
void usb_cdc_write(const void *buf, size_t len);
