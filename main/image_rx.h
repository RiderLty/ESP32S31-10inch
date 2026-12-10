#pragma once

#include <stddef.h>
#include <stdint.h>

/** Start the byte transport (USB CDC + USB-Serial-JTAG) and its stdin task. */
void image_rx_start(void);

/** Blocking-ish raw read from whichever transport has data. 0 = nothing yet. */
int transport_read_raw(uint8_t *buf, size_t len);
