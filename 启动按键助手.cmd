@echo off
set "SOURCE=%~dp0."
set "PROJECT=%~dp0DesktopHost\KeyboardMacro.csproj"
set "APP=%~dp0DesktopHost\bin\Release\net8.0-windows\KeyboardMacro.exe"
pushd "%~dp0" || exit /b 1
dotnet build "%PROJECT%" -c Release --nologo --no-restore >nul
if errorlevel 1 (popd & exit /b 1)
if not exist "%APP%" (popd & exit /b 1)
start "" "%APP%" "%SOURCE%"
popd
