@echo off
rem double-click installer. Runs install.ps1 with the script policy bypassed for this one script only.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" %*
echo.
pause
