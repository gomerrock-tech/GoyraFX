# GoyraFX 0.5.0

Mejora de vídeo en tiempo real con la GPU para Windows 11: escalado, HDR, color y
generación de fotogramas sobre capturadoras, pantalla y archivos locales.

GoyraFX es una **versión modificada de Veyra NRVideo 2.2.6**, de Likely7 y sus
colaboradores (GPL-3.0). No es un producto oficial de Veyra. Origen y licencia en [NOTICE.md](NOTICE.md).

## Cambios de la 0.5.0

- **PS5/PS4, PC (Sunshine o Apollo) y Xbox** por red, compilados desde su código (chiaki-ng,
  moonlight-common-c y libdatachannel), con las mismas versiones que Veyra 2.2.6.
- `importar-de-veyra.cmd` copia las bibliotecas de un paquete oficial de Veyra 2.2.6 (NVIDIA)
  que ya tengas en el PC y comprueba sus huellas. Es la alternativa a `instalar-componentes.cmd`.

## Cambios de la 0.4.0

- **Filtros de ShaderGlass**: los 2146 filtros de RetroArch que trae (CRT, líneas de barrido, xBR, xBRZ,
  VHS, NTSC, Game Boy, nitidez...), en la pestaña de pantalla. Se aplican a la ventana, en SDR.

## Cambios de la 0.3.0

- Generación de fotogramas **LSFG 3 (Lossless Scaling)**, de 2X a 6X, solo en SDR. Usa los
  sombreadores de tu propia copia de Lossless Scaling, que tiene que estar instalada: GoyraFX no
  la incluye ni la modifica. Si no la encuentra, escribe la carpeta en `runtime_local\lossless-scaling.txt`.

## Cambios de la 0.2.0

- `instalar-componentes.cmd` descarga en tu PC, desde sus fabricantes, las bibliotecas de DLSS,
  RTX Video, VFG, XeSS, FSR y neural rendering, y comprueba su huella y su firma.
- Compilado con DirectML: RIFE y la version optimizada de VFG.
- El neural rendering usa solo la biblioteca firmada por NVIDIA (RTX 50).

## Cambios de la 0.1.1

- Eliminadas las donaciones, los enlaces al creador original y sus textos personales.

## Cambios de la 0.1.0 (diciembre de 2026)

- Nombre, versión, icono y logotipo propios; el ejecutable es `GoyraFX.exe`.
- Datos, grabaciones y arranque con Windows separados de los de Veyra.
- Actualizador desactivado: su canal instalaría Veyra encima de GoyraFX.
- Los avisos de fallos ya no se envían al proyecto original.
- Sistema de compilación propio (`scripts/goyrafx/build.ps1`).

La cámara virtual es la de Veyra sin cambios y conserva el nombre «Veyra Virtual Camera».

## Compilar

**En tu PC:** doble clic en `compilar-goyrafx.cmd`. Si faltan Git, Python, Rust o las
herramientas de C++ de Visual Studio 2022, pregunta antes de instalarlas. Necesita unos
25 GB libres además de Visual Studio. El resultado queda en `C:\GoyraBuild\salida`.

**En GitHub:** pestaña *Actions* → *Compilar GoyraFX (Windows)* → *Run workflow*.
El paquete aparece al final, en *Artifacts*.

## Qué no incluye esta compilación

- Las bibliotecas de NVIDIA, AMD e Intel. No se publican aqui: instalalas con
  `instalar-componentes.cmd` o cópialas con `importar-de-veyra.cmd`; los dos vienen en el paquete.

## Licencia

GPL-3.0, igual que Veyra. Consulta [LICENSE](LICENSE), [NOTICE.md](NOTICE.md) y
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Si distribuyes GoyraFX, tienes que ofrecer
también su código fuente.
