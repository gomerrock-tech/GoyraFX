# Compila GoyraFX y prepara el paquete portable. Lo usan compilar-goyrafx.cmd (PC)
# y .github/workflows/goyrafx-windows.yml (GitHub). Solo ASCII: lo lee tambien
# Windows PowerShell 5.1. Sigue la receta de scripts de CI de Veyra 2.2.6.
param(
    [string]$Root = 'C:\GoyraBuild',
    [switch]$InstallTools,
    [int]$Jobs = 0
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$Repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$VcpkgCommit = '30ef65cad98f08e7197c9a1656fbd871bcb72f2d'
$QtVersion = '6.8.3'
$CargoC = '0.10.26'
$Version = '0.7.1'

function Step([string]$Text) { Write-Host ''; Write-Host "=== $Text" -ForegroundColor Cyan }
function Run([scriptblock]$Block, [string]$What) {
    $global:LASTEXITCODE = 0
    & $Block
    if ($LASTEXITCODE -ne 0) { throw "$What ha fallado (codigo $LASTEXITCODE)" }
}
function Have([string]$Name) { [bool](Get-Command $Name -ErrorAction SilentlyContinue) }
function Update-SessionPath {
    # Sin duplicados: vcvars64.bat falla si el PATH es demasiado largo.
    $all = @([Environment]::GetEnvironmentVariable('PATH', 'Machine'), [Environment]::GetEnvironmentVariable('PATH', 'User'),
        "$env:USERPROFILE\.cargo\bin", $env:PATH) -join ';'
    $env:PATH = @($all -split ';' | Where-Object { $_ } | Select-Object -Unique) -join ';'
}
function Find-VS {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) { return $null }
    & $vswhere -latest -products * -version '[17.0,18.0)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
}
function Find-Python {
    foreach ($c in @(@('py', '-3'), @('python'))) {
        if (-not (Have $c[0])) { continue }
        $rest = @($c | Select-Object -Skip 1)
        try { $exe = & $c[0] @rest -c 'import sys; print(sys.executable)' } catch { continue }
        if ($LASTEXITCODE -eq 0 -and $exe) { return "$exe".Trim() }
    }
    return $null
}
function Get-Missing {
    $m = @()
    if (-not (Have 'git')) { $m += ,@('Git', 'Git.Git', '') }
    if (-not (Find-Python)) { $m += ,@('Python 3.12', 'Python.Python.3.12', '') }
    if (-not (Have 'cargo')) { $m += ,@('Rust', 'Rustlang.Rustup', '') }
    if (-not (Find-VS)) { $m += ,@('Visual Studio 2022 Build Tools (C++)', 'Microsoft.VisualStudio.2022.BuildTools',
        '--wait --passive --norestart --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended') }
    return ,$m
}

# Rutas largas y finales de linea originales en git, solo durante esta compilacion.
$env:GIT_CONFIG_COUNT = '2'
$env:GIT_CONFIG_KEY_1 = 'core.autocrlf'
$env:GIT_CONFIG_VALUE_1 = 'false'
$env:GIT_CONFIG_KEY_0 = 'core.longpaths'
$env:GIT_CONFIG_VALUE_0 = 'true'

Step 'Comprobando herramientas'
Update-SessionPath
$missing = Get-Missing
if ($missing.Count) {
    Write-Host 'Faltan:'; $missing | ForEach-Object { Write-Host "  - $($_[0])" }
    if (-not $InstallTools) {
        $answer = Read-Host 'Instalarlas ahora con winget? (s/n)'
        if ($answer -notmatch '^[sSyY]') { throw 'Faltan herramientas; no se ha instalado nada.' }
    }
    if (-not (Have 'winget')) { throw 'No se encuentra winget. Instala las herramientas de la lista a mano y vuelve a ejecutar.' }
    foreach ($t in $missing) {
        $a = @('install', '--exact', '--id', $t[1], '--source', 'winget', '--accept-package-agreements', '--accept-source-agreements')
        if ($t[2]) { $a += @('--override', $t[2]) }
        Run { winget @a } "Instalar $($t[0])"
    }
    Update-SessionPath
    $missing = Get-Missing
    if ($missing.Count) { throw "Siguen faltando: $(($missing | ForEach-Object { $_[0] }) -join ', '). Reinicia Windows y vuelve a ejecutar." }
}
$python = Find-Python
$vs = Find-VS

New-Item -ItemType Directory -Force $Root | Out-Null
$drive = (Get-Item $Root).PSDrive
if (-not (Test-Path "$Root\vcpkg\installed") -and $drive.Free -lt 25GB) { throw "Hacen falta unos 25 GB libres en $($drive.Name):" }

Step 'Copiando el codigo a una ruta corta'
$src = "$Root\src"
robocopy $Repo $src /MIR /XD .git third_party_local /NFL /NDL /NJH /NJS /NP | Out-Null
if ($LASTEXITCODE -ge 8) { throw "robocopy ha fallado ($LASTEXITCODE)" }
$global:LASTEXITCODE = 0

Step 'Cargando el compilador de Microsoft'
Set-Content -Encoding ascii "$Root\env.cmd" "@call `"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul || exit /b 1", '@set'
$lines = & "$Root\env.cmd"
if ($LASTEXITCODE -ne 0) { throw 'vcvars64.bat ha fallado' }
foreach ($l in $lines) { if ($l -match '^([^=]+)=(.*)$') { Set-Item -LiteralPath "Env:$($Matches[1])" -Value $Matches[2] } }
$env:VCPKG_VISUAL_STUDIO_PATH = $vs
Remove-Item Env:VCPKG_ROOT -ErrorAction SilentlyContinue
foreach ($t in 'cl', 'cmake', 'ninja') { if (-not (Have $t)) { throw "Falta $t en Visual Studio; anade 'Herramientas de CMake en C++' con el instalador." } }

Step 'Descargando los SDK publicos (NVIDIA, AMD, Intel)'
if (-not (Test-Path "$Root\sdk-ok.txt")) {
    $saved = $env:GITHUB_ENV
    $env:GITHUB_ENV = "$Root\sdk-env.txt"
    try { & "$src\scripts\ci\fetch-sdks.ps1" -VeyraRoot $src -WorkRoot "$Root\sdk-src" -ManifestOut "$Root\sdk-manifest.json" }
    finally { $env:GITHUB_ENV = $saved }
    Set-Content "$Root\sdk-ok.txt" 'ok'
}

Step "Descargando Qt $QtVersion"
$qt = "$Root\Qt\$QtVersion\msvc2022_64"
if (-not (Test-Path "$Root\qt-ok.txt")) {
    Run { & $python -m venv "$Root\venv" } 'Crear el entorno de Python'
    Run { & "$Root\venv\Scripts\python.exe" -m pip install -q aqtinstall==3.3.0 } 'Instalar aqtinstall'
    Run { & "$Root\venv\Scripts\python.exe" -m aqt install-qt windows desktop $QtVersion win64_msvc2022_64 -O "$Root\Qt" } 'Descargar Qt'
    if (-not (Test-Path "$qt\bin\windeployqt.exe")) { throw 'Qt incompleto' }
    Set-Content "$Root\qt-ok.txt" 'ok'
}

Step 'Compilando libdovi (Rust)'
if (-not (Test-Path "$Root\dovi\lib\dovi.lib")) {
    if (-not (Have 'cargo-cinstall')) { Run { cargo install cargo-c --version $CargoC --locked } 'Instalar cargo-c' }
    Push-Location "$Root\sdk-src\dovi_tool\dolby_vision"
    try { Run { cargo cinstall --release --locked --prefix "$Root\dovi" --library-type cdylib } 'Compilar libdovi' } finally { Pop-Location }
    if (-not (Test-Path "$Root\dovi\lib\dovi.lib")) { Copy-Item "$Root\dovi\lib\dovi.dll.lib" "$Root\dovi\lib\dovi.lib" }
}

Step 'Compilando FFmpeg y dependencias (la primera vez tarda bastante)'
$v = "$Root\vcpkg"
if (-not (Test-Path "$v\vcpkg.exe")) {
    if (Test-Path $v) { Remove-Item $v -Recurse -Force }
    Run { git init -q $v } 'git init'
    Run { git -C $v remote add origin https://github.com/microsoft/vcpkg.git } 'git remote'
    Run { git -C $v fetch -q --depth 1 origin $VcpkgCommit } 'Descargar vcpkg'
    Run { git -C $v -c advice.detachedHead=false checkout -q FETCH_HEAD } 'git checkout'
    Run { & "$v\bootstrap-vcpkg.bat" -disableMetrics } 'Preparar vcpkg'
}
New-Item -ItemType Directory -Force "$Root\vcache" | Out-Null
$env:VCPKG_BINARY_SOURCES = "clear;files,$Root\vcache,readwrite"
$env:VCPKG_DISABLE_METRICS = '1'
Run { & $python "$src\scripts\ci\make-ffmpeg-overlay.py" $v $src "$Root\overlay" } 'Preparar FFmpeg'
Push-Location $Root
try {
    Run { & "$v\vcpkg.exe" install --classic "--overlay-ports=$Root\overlay" --clean-after-build `
        'ffmpeg[core,avcodec,avformat,avfilter,swresample,swscale,dav1d,zlib]:x64-windows' `
        'openssl:x64-windows' 'libass:x64-windows-static' } 'Compilar FFmpeg'
} finally { Pop-Location }
$inst = "$v\installed\x64-windows"

Step 'Compilando bibliotecas para PS5, PC y Xbox'
New-Item -ItemType Directory -Force "$Root\vcache-stream" | Out-Null
$env:VCPKG_BINARY_SOURCES = "clear;files,$Root\vcache-stream,readwrite"
Push-Location $Root
try {
    Run { & "$v\vcpkg.exe" install --classic "--overlay-ports=$src\scripts\xbox\vcpkg-overlay" "--x-install-root=$Root\stream" --clean-after-build `
        'openssl:x64-windows-static' 'opus:x64-windows-static' 'json-c:x64-windows-static' 'libevent:x64-windows-static' `
        'miniupnpc:x64-windows-static' 'sdl3:x64-windows-static' 'libdatachannel[srtp]:x64-windows-static' `
        'nlohmann-json:x64-windows-static' 'webview2:x64-windows-static' 'pkgconf:x64-windows' } 'Compilar bibliotecas de streaming'
} finally { Pop-Location }
$stream = "$Root\stream\x64-windows-static"
$pkgconf = "$Root\stream\x64-windows\tools\pkgconf\pkgconf.exe"
if (-not (Test-Path $pkgconf)) { throw 'Falta pkgconf' }

Step 'Descargando chiaki-ng (PS5) y moonlight-common-c (PC)'
function Get-Source([string]$Url, [string]$Commit, [string]$Dir) {
    if (Test-Path "$Dir\.goyra-ok") { return }
    if (Test-Path $Dir) { Remove-Item $Dir -Recurse -Force }
    Run { git clone -q --no-checkout $Url $Dir } "Descargar $Url"
    Run { git -C $Dir -c advice.detachedHead=false checkout -q $Commit } 'git checkout'
    Run { git -C $Dir submodule update -q --init --recursive } 'git submodule'
    Set-Content "$Dir\.git\info\exclude" '.goyra-ok'
    Set-Content "$Dir\.goyra-ok" 'ok'
}
$chiakiCommit = (Get-Content "$src\scripts\remoteplay\dependency-lock.json" -Raw | ConvertFrom-Json).chiaki_commit
$moonCommit = (Get-Content "$src\scripts\moonlight\dependency-lock.json" -Raw | ConvertFrom-Json).moonlight_common_c.commit
Get-Source 'https://github.com/streetpea/chiaki-ng.git' $chiakiCommit "$Root\chiaki"
Get-Source 'https://github.com/moonlight-stream/moonlight-common-c.git' $moonCommit "$Root\moonlight"
if (-not (Test-Path "$Root\chiaki-ok.txt")) {
    if (Test-Path "$Root\chiaki-stage") { Remove-Item "$Root\chiaki-stage" -Recurse -Force }
    Get-Source 'https://github.com/streetpea/chiaki-ng.git' $chiakiCommit "$Root\chiaki-stage"
    foreach ($p in Get-ChildItem "$src\scripts\remoteplay\patches\*.patch" | Sort-Object Name) {
        Run { git -C "$Root\chiaki-stage" apply $p.FullName } "Aplicar $($p.Name)"
    }
    Set-Content "$Root\chiaki-ok.txt" 'ok'
}
$protoc = "$Root\protoc\bin\protoc.exe"
if (-not (Test-Path $protoc)) {
    $z = "$Root\protoc.zip"
    Run { curl.exe -sSL --fail --retry 3 -o $z 'https://github.com/protocolbuffers/protobuf/releases/download/v33.4/protoc-33.4-win64.zip' } 'Descargar protoc'
    if ((Get-FileHash $z).Hash -ne '0b31be019b9fe45a388e93bf1f16d70afdf9ce5caf958ea47892fbc868b5a1b3') { throw 'La huella de protoc no coincide' }
    Expand-Archive $z "$Root\protoc" -Force
    Remove-Item $z
}
$venvPython = "$Root\venv\Scripts\python.exe"
Run { & $venvPython -m pip install -q protobuf==6.33.4 } 'Instalar protobuf'
$env:PKG_CONFIG_PATH = "$stream\lib\pkgconfig;$stream\share\pkgconfig"
# El generador de nanopb llama a protoc por su nombre.
$env:PATH = "$Root\protoc\bin;$env:PATH"

Step 'Descargando cabeceras de CUDA'
if (-not (Test-Path "$Root\cuda\nvidia\cuda_runtime\include\cuda.h")) {
    Run { & $python -m pip install -q --no-deps --only-binary=:all: --target "$Root\cuda" nvidia-cuda-runtime-cu12==12.8.90 } 'Descargar cabeceras de CUDA'
}

Step 'Descargando cabeceras de DirectML y ONNX Runtime'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$ortDml = "$Root\ort-dml"
$nupkgs = @(
    @{ Dir = 'ort'; Prefix = @('build/native/include/', 'runtimes/win-x64/native/onnxruntime.dll', 'LICENSE', 'ThirdPartyNotices.txt'); Sha = '57e9f11b73437bef7a309496135d4c1f96b1a8e9ddba60013fa27bfc1d788681'
       Url = 'https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime.directml/1.24.4/microsoft.ml.onnxruntime.directml.1.24.4.nupkg' },
    @{ Dir = 'dml'; Prefix = @('include/', 'bin/x64-win/DirectML.dll', 'LICENSE'); Sha = '4e7cb7ddce8cf837a7a75dc029209b520ca0101470fcdf275c1f49736a3615b9'
       Url = 'https://api.nuget.org/v3-flatcontainer/microsoft.ai.directml/1.15.4/microsoft.ai.directml.1.15.4.nupkg' }
)
foreach ($n in $nupkgs) {
    if (Test-Path "$ortDml\$($n.Dir)\ok2.txt") { continue }
    New-Item -ItemType Directory -Force "$ortDml\$($n.Dir)" | Out-Null
    $pkg = "$ortDml\$($n.Dir).nupkg"
    Run { curl.exe -sSL --fail --retry 3 -o $pkg $n.Url } "Descargar $($n.Url)"
    if ((Get-FileHash $pkg).Hash -ne $n.Sha) { throw "La huella de $($n.Url) no coincide" }
    $z = [IO.Compression.ZipFile]::OpenRead($pkg)
    try {
        foreach ($e in $z.Entries) {
            $full = $e.FullName
            if (-not $e.Name -or $full.Contains('..') -or -not ($n.Prefix | Where-Object { $full.StartsWith($_) })) { continue }
            $dst = "$ortDml\$($n.Dir)\$($e.FullName -replace '/', '\')"
            New-Item -ItemType Directory -Force (Split-Path $dst) | Out-Null
            [IO.Compression.ZipFileExtensions]::ExtractToFile($e, $dst, $true)
        }
    } finally { $z.Dispose() }
    Remove-Item $pkg
    Set-Content "$ortDml\$($n.Dir)\ok2.txt" 'ok'
}

Step 'Configurando GoyraFX'
$b = "$Root\build"
$f = { param($p) $p -replace '\\', '/' }
$config = @('--preset', 'x64-release', '-B', $b,
    '-DVEYRA_BUILD_QML_UI=ON', '-DVEYRA_ENABLE_EXPERIMENTAL_DLSSNR=ON',
    "-DVEYRA_DLSS_SDK_ROOT=$(& $f "$src\third_party_local\nvidia\DLSS_SDK_310.9.16")",
    "-DVEYRA_FFMPEG_ROOT=$(& $f $inst)",
    "-DVEYRA_LIBASS_ROOT=$(& $f "$v\installed\x64-windows-static")",
    "-DVEYRA_LIBDOVI_ROOT=$(& $f "$Root\dovi")",
    "-DVEYRA_CUDA_DRIVER_INCLUDE_DIR=$(& $f "$Root\cuda\nvidia\cuda_runtime\include")",
    "-DOPENSSL_ROOT_DIR=$(& $f $stream)", '-DOPENSSL_USE_STATIC_LIBS=ON',
    '-DVEYRA_ENABLE_REMOTEPLAY=ON', '-DVEYRA_ENABLE_MOONLIGHT=ON', '-DVEYRA_ENABLE_XBOX=ON',
    "-DVEYRA_RP_CHIAKI_SOURCE_DIR=$(& $f "$Root\chiaki-stage")",
    "-DVEYRA_RP_CHIAKI_VERIFY_DIR=$(& $f "$Root\chiaki")",
    "-DVEYRA_MOONLIGHT_SOURCE_DIR=$(& $f "$Root\moonlight")",
    "-DPROTOC=$(& $f $protoc)", "-DPKG_CONFIG_EXECUTABLE=$(& $f $pkgconf)",
    "-DPYTHON_EXECUTABLE=$(& $f $venvPython)", "-DPython3_EXECUTABLE=$(& $f $venvPython)",
    "-DVEYRA_ORT_DML_ROOT=$(& $f $ortDml)",
    "-DCMAKE_PREFIX_PATH=$(& $f $qt);$(& $f $stream)")
Push-Location $src
try { Run { cmake @config } 'Configurar' } finally { Pop-Location }

Step 'Compilando GoyraFX'
$par = @('--parallel'); if ($Jobs -gt 0) { $par += "$Jobs" }
Run { cmake --build $b @par --target veyra_qml_ui veyra_virtualcam_components -- -k 0 } 'Compilar'
$shaders = @(ninja -C $b -t targets all | ForEach-Object { ($_ -split ':')[0] } | Where-Object { $_ -match '^veyra_shader_' } | Sort-Object -Unique)
if ($shaders.Count) { Run { cmake --build $b @par --target @shaders } 'Compilar shaders' }

Step 'Comprobando los ajustes'
# Pruebas rapidas, sin tarjeta grafica: validar, guardar y leer ajustes, y las reglas de la cadena de efectos.
$tests = 'veyra_fg_backend_tests', 'veyra_preset_library_tests', 'veyra_effect_chain_tests', 'veyra_hdr_tuning_tests',
    'veyra_gpu_overlay_tests', 'veyra_vfg_settings_tests', 'veyra_anr_settings_tests', 'veyra_effect_availability_tests'
Run { cmake --build $b @par --target @tests -- -k 0 } 'Compilar las pruebas'
$savedPath = $env:PATH
$bad = @()
$ErrorActionPreference = 'Continue'   # Windows PowerShell trata la salida de error de un programa como un fallo
try {
    $env:PATH = "$inst\bin;$Root\dovi\bin;$qt\bin;$env:PATH"
    foreach ($t in $tests) {
        $exe = Get-ChildItem $b -Recurse -Filter "$t.exe" | Select-Object -First 1
        # Estas dos escriben en una carpeta nueva que reciben como argumento.
        $folder = "$Root\prueba-$t"
        if (Test-Path $folder) { Remove-Item $folder -Recurse -Force }
        $with = if ($t -in 'veyra_vfg_settings_tests', 'veyra_anr_settings_tests') { @($folder) } else { @() }
        $log = & $exe.FullName @with 2>&1 | ForEach-Object { "$_" }
        if ($LASTEXITCODE -eq 0) { Write-Host "  $t bien" }
        else { $bad += $t; Write-Host "  $t FALLA ($LASTEXITCODE)"; $log | Where-Object { $_ -match 'FAIL' } | Select-Object -First 25 | ForEach-Object { Write-Host "    $_" }; $log | Select-Object -Last 3 | ForEach-Object { Write-Host "    $_" } }
    }
} finally { $env:PATH = $savedPath; $ErrorActionPreference = 'Stop' }
if ($bad.Count) { throw "Pruebas con fallos: $($bad -join ', ')" }

Step 'Preparando el paquete portable'
$name = "GoyraFX-$Version-win64"
$out = "$Root\salida"
$stage = "$out\$name"
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force $stage, "$stage\qml", "$stage\licenses", "$stage\virtualcam" | Out-Null
Copy-Item "$b\GoyraFX.exe" $stage
if (Test-Path "$b\veyra_frame_analyzer.exe") { Copy-Item "$b\veyra_frame_analyzer.exe" $stage }
Copy-Item "$b\qml\Veyra" "$stage\qml\Veyra" -Recurse
Get-ChildItem "$b\shaders" -Recurse -Filter *.dxil | ForEach-Object {
    $dst = Join-Path "$stage\shaders" $_.FullName.Substring("$b\shaders\".Length)
    New-Item -ItemType Directory -Force (Split-Path $dst) | Out-Null
    Copy-Item $_.FullName $dst
}
foreach ($x in 'virtualcam\veyra-virtualcam64.dll', 'virtualcam\veyra-camera-setup.exe', 'virtualcam-x86\virtualcam\veyra-virtualcam32.dll') {
    Copy-Item "$b\$x" "$stage\virtualcam"
}
Copy-Item "$inst\bin\*.dll" $stage
Copy-Item "$Root\dovi\bin\*.dll" $stage
$savedPath = $env:PATH
try {
    $env:PATH = "$qt\bin;$env:SystemRoot\System32;$env:SystemRoot"
    Run { & "$qt\bin\windeployqt.exe" --release --qmldir "$src\qml" --no-translations --no-system-d3d-compiler `
        --no-system-dxc-compiler --skip-plugin-types qmltooling,generic "$stage\GoyraFX.exe" } 'windeployqt'
} finally { $env:PATH = $savedPath }
foreach ($x in 'qml\QtCore\qmldir', 'qml\QtQuick\Dialogs\qmldir') { if (-not (Test-Path "$stage\$x")) { throw "Falta $x en el paquete" } }
Copy-Item "$env:VCToolsRedistDir\x64\Microsoft.VC143.CRT\*.dll" $stage
foreach ($x in 'LICENSE', 'NOTICE.md', 'THIRD_PARTY_NOTICES.md', 'README.md') { Copy-Item "$src\$x" $stage }
Copy-Item "$src\componentes\instalar-componentes.cmd", "$src\componentes\importar-de-veyra.cmd" $stage
New-Item -ItemType Directory -Force "$stage\componentes" | Out-Null
Copy-Item "$src\componentes\instalar.ps1", "$src\componentes\importar-de-veyra.ps1" "$stage\componentes"
Copy-Item "$src\licenses\*" "$stage\licenses" -Recurse
Copy-Item "$Root\moonlight\LICENSE.txt" "$stage\licenses\moonlight"
# Filtros de ShaderGlass (GPL-3.0): se leen de su codigo, en una revision fija.
$sgCommit = 'aac1d3722794a80b61c30e760e6924805c67ac3d'
$sgSha = '9086923A00540AB4C0FDD50A371D36D86371961A80F66E9F0D98C559961B90C7'
$sgBin = "$Root\shaderglass-$($sgCommit.Substring(0, 8)).bin"
if (-not (Test-Path $sgBin) -or (Get-FileHash $sgBin).Hash -ne $sgSha) {
    $sgZip = "$Root\shaderglass.zip"
    Run { curl.exe -sSL --fail --retry 3 -o $sgZip "https://codeload.github.com/mausimus/ShaderGlass/zip/$sgCommit" } 'Descargar ShaderGlass'
    Run { & $python "$src\tools\goyrafx\pack-shaderglass.py" $sgZip $sgBin } 'Empaquetar los filtros'
    Remove-Item $sgZip
    if ((Get-FileHash $sgBin).Hash -ne $sgSha) { throw 'La huella de los filtros de ShaderGlass no coincide' }
}
New-Item -ItemType Directory -Force "$stage\filters" | Out-Null
Copy-Item $sgBin "$stage\filters\shaderglass.bin"
Copy-Item "$src\assets\filters\capturafx.bin" "$stage\filters\capturafx.bin"
# Generacion de fotogramas de CapturaFX: su red, ONNX Runtime (MIT) y DirectML (redistribuible de Microsoft).
New-Item -ItemType Directory -Force "$stage\cfxfg" | Out-Null
Copy-Item "$src\assets\models\cfxfg.onnx" "$stage\cfxfg\cfxfg.onnx"
Copy-Item "$ortDml\ort\runtimes\win-x64\native\onnxruntime.dll", "$ortDml\dml\bin\x64-win\DirectML.dll" "$stage\cfxfg"
foreach ($d in 'ort', 'dml') {
    New-Item -ItemType Directory -Force "$stage\licenses\$d" | Out-Null
    Get-ChildItem "$ortDml\$d" -File -Include 'LICENSE*', 'ThirdPartyNotices.txt' -Recurse | Copy-Item -Destination "$stage\licenses\$d"
}
Copy-Item "$inst\share\ffmpeg\copyright" "$stage\licenses\FFMPEG-COPYRIGHT.txt"
Copy-Item "$inst\share\dav1d\copyright" "$stage\licenses\DAV1D-COPYRIGHT.txt"
Copy-Item "$inst\share\openssl\copyright" "$stage\licenses\OPENSSL-COPYRIGHT.txt"
Copy-Item "$v\installed\x64-windows-static\share\libass\copyright" "$stage\licenses\LIBASS-COPYRIGHT.txt"
Copy-Item "$Root\sdk-src\dovi_tool\LICENSE" "$stage\licenses\LIBDOVI-LICENSE.txt"
$zip = "$out\$name.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path $stage -DestinationPath $zip
"{0}  {1}" -f (Get-FileHash $zip).Hash.ToLowerInvariant(), (Split-Path $zip -Leaf) | Set-Content -Encoding ascii "$out\SHA256SUMS.txt"

Write-Host ''
Write-Host "Listo: $stage\GoyraFX.exe" -ForegroundColor Green
Write-Host "Paquete: $zip"
