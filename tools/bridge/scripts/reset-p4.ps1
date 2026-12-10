param(
    [string]$Port = "",
    [string]$Esptool = "C:\Espressif\tools\python\master\venv\Scripts\esptool.exe"
)

$ErrorActionPreference = "Stop"

if (-not $Port) {
    # The reset path is the USB-Serial/JTAG interface (303A:1001), not the
    # high-speed CDC data interface (303A:4001).  Find it by VID/PID so a
    # replug that changes COM36 -> COM37 still works.
    $dev = Get-CimInstance Win32_PnPEntity |
        Where-Object { $_.PNPDeviceID -match "VID_303A&PID_1001" -and $_.Name -match "COM\d+" } |
        Select-Object -First 1
    if ($dev -and $dev.Name -match "\((COM\d+)\)") {
        $Port = $Matches[1]
    }
}
if (-not $Port) {
    throw "ESP32-P4 USB-Serial/JTAG (303A:1001) not found; pass -Port COMxx"
}
if (-not (Test-Path -LiteralPath $Esptool)) {
    throw "esptool not found: $Esptool"
}

& $Esptool --chip esp32p4 -p $Port --after hard_reset chip_id
exit $LASTEXITCODE
