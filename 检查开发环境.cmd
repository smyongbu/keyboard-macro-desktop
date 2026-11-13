@echo off
"%~dp0.venv\Scripts\python.exe" -X utf8 "%~dp0scripts\launch_native.py" --check %*
exit /b %ERRORLEVEL%
