@echo off
setlocal
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0componentes\instalar.ps1"
if errorlevel 1 (
  echo.
  echo No se ha completado la instalacion. Copia el error de arriba.
)
pause
