# Host preview (render the UI on a PC)

`main/ui_helloworld.c` only needs a CPU-mapped RGB888 buffer, so it can be built
and run on a PC — no board, no panel, no LVGL. This is how
`docs/hello_world_preview.png` was produced.

## Stubs

`sdkconfig.h`, `esp_err.h`, `esp_system.h` and `esp_heap_caps.h` are minimal
stand-ins so the shared UI code compiles with a host compiler.

## Build & run

Needs a host C compiler (MSYS2/MinGW `gcc` works) and Python + Pillow for the
PNG conversion.

```powershell
# from the project root
gcc -std=c11 -O2 -DCONFIG_IDF_TARGET_ESP32S31=1 `
    -I tools/host_preview -I main `
    main/ui_helloworld.c main/font8x16.c main/font16x32.c `
    tools/host_preview/preview_main.c -o build_host_preview.exe

# frames = animation step count, output is a binary PPM (P6)
.\build_host_preview.exe 300 preview.ppm

python -c "from PIL import Image; Image.open('preview.ppm').save('preview.png')"
```

Use `-DCONFIG_IDF_TARGET_ESP32P4=1` instead to preview the P4 wording
(`TARGET ESP32-P4` / `IFACE MIPI-DSI 2-lane`).

The frame buffer is BGR (same layout as `LCD_COLOR_FMT_RGB888`), the harness
swaps it to RGB when writing the PPM.
