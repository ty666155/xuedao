@echo off
rem erase all, then load Bootloader(0x08000000) and App(0x08010000)
rem keep this file ASCII-only: cmd.exe parses it as GBK, a UTF-8 CN path breaks
"D:\jlink\JLink_V632i\JLink.exe" -CommanderScript "%~dp0flash_f407.jlink"
pause
