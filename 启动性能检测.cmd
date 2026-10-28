@echo off
setlocal
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0launch_python.ps1" -EntryScript performance.py %*
set "result=%ERRORLEVEL%"
if not "%result%"=="0" pause
exit /b %result%
