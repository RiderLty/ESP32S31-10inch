/*
 * Byte transport for the serial screen: USB high-speed CDC only.
 *
 * The USB-Serial-JTAG console is *not* used for data: on this board both USB
 * interfaces share the same physical port/PHY, and the JTAG VFS read is far
 * too slow for images (~6 KB/s measured).  Flashing still goes through the
 * JTAG port; the protocol runs on the HS CDC (a second COM/ttyACM).
 */
#include "image_rx.h"

#include <unistd.h>

#include "esp_log.h"

#include "usb_cdc.h"

static const char *TAG = "transport";

int transport_read_raw(uint8_t *buf, size_t len)
{
    return usb_cdc_read(buf, len);
}

void image_rx_start(void)
{
    /* Keep the log quiet: the CDC port is the protocol channel now. */
    /* debug: keep logs enabled */
}
