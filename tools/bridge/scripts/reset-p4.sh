#!/bin/sh
# Reset the ESP32-P4 through its USB-Serial/JTAG port.
# The udev rule below gives that port a stable name:
#   SUBSYSTEM=="tty", ATTRS{idVendor}=="303a", ATTRS{idProduct}=="1001", SYMLINK+="p4-jtag"
#
# On a Linux bridge host:
#   sudo apt install esptool        # or use the ESP-IDF venv's esptool
#   P4_RESET_PORT=/dev/p4-jtag ./reset-p4.sh

set -eu
PORT="${P4_RESET_PORT:-/dev/p4-jtag}"

if [ -z "${ESPTOOL:-}" ]; then
    if command -v esptool >/dev/null 2>&1; then
        ESPTOOL=esptool
    elif command -v esptool.py >/dev/null 2>&1; then
        ESPTOOL=esptool.py
    else
        echo "reset-p4: esptool/esptool.py not found" >&2
        exit 1
    fi
fi

exec "$ESPTOOL" --chip esp32p4 -p "$PORT" --after hard_reset chip_id
