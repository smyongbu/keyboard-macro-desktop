@echo off
setlocal
"%~dp0.venv\Scripts\python.exe" -X utf8 "%~dp0scripts\launch_native.py" --performance %*
exit /b %ERRORLEVEL%
