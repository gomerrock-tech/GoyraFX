@echo off
setlocal
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0componentes\importar-de-veyra.ps1"
if errorlevel 1 (
  echo.
  echo No se ha completado la copia. Copia el error de arriba.
)
pause
