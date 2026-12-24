@echo off
setlocal
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\goyrafx\build.ps1" %*
if errorlevel 1 (
  echo.
  echo La compilacion no ha terminado. Copia el ultimo error de arriba.
) else (
  explorer.exe C:\GoyraBuild\salida
)
pause
