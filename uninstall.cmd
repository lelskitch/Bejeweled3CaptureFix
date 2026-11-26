@echo off
rem double-click uninstaller. Removes d3d9.dll + ddraw.dll from the game folder (only if they are ours).
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" -Uninstall %*
echo.
pause
