@echo off
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0launch_python.ps1" -Check
exit /b %ERRORLEVEL%
