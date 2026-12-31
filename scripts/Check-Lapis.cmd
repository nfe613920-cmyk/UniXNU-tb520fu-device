@echo off
setlocal DisableDelayedExpansion
chcp 65001 >nul
if "%~1"=="" goto usage
if not exist "%~f1\tools\python\python.exe" goto usage
"%~f1\tools\python\python.exe" -I -B -X utf8 "%~dp0lapis_boot_check.py" "%~f1\."
set "rc=%errorlevel%"
echo.
pause
exit /b %rc%
:usage
echo Drag the extracted TB520FU release folder onto Check-Lapis.cmd.
echo No reboot or write was requested.
pause
exit /b 2
