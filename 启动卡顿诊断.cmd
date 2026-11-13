@echo off
setlocal
"%~dp0.venv\Scripts\python.exe" -X utf8 "%~dp0scripts\launch_native.py" --diagnostics %*
exit /b %ERRORLEVEL%
