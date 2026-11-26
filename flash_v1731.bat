@echo off
chcp 65001 >nul
setlocal

set "ESP=C:\Users\Administrator\AppData\Local\aily-project\tools\esptool_py@5.3.1\esptool.exe"
set "BUILD=%~dp0.build"
set "PORT=COM3"

echo ============================================================
echo  Flash v1.7.31  -^>  ESP32-2432S0248R-PLUS (32E, 4MB)
echo  System optimization build:
echo   - UI: fix STREAM panel repaint every 120ms + error red
echo   - RAM: AAC ring 32KB on-demand, TLS 34KB dead reserve removed
echo   - RAM: play stack 16K-^>8K, DAC ring 8K-^>4K (~70KB freed)
echo   - NET: remove SO_SNDTIMEO (lwIP EAGAIN misfire), bounded retry
echo   - CLEAN: dead code / unused macros / #if 0 blocks removed
echo  Port: %PORT%   Mode: DIO   Flash: 4MB   Baud: 921600
echo ============================================================
echo.
echo  Before running:
echo   1. Board powered ON, USB cable supports DATA (not charge-only)
echo   2. If it fails, hold BOOT(IO0) while plugging in, then release
echo.
pause

"%ESP%" --port %PORT% --baud 921600 --before default_reset --after hard_reset write_flash -z --flash_mode dio --flash_freq 40m --flash_size 4MB ^
  0x1000  "%BUILD%\main.bootloader.bin" ^
  0x8000  "%BUILD%\main.partitions.bin" ^
  0xe000  "%BUILD%\boot_app0.bin" ^
  0x10000 "%BUILD%\main.bin"

echo.
echo  After flash: run  python .log\serial-debugger\20261123\auto_verify_stream.py --no-flash
pause
