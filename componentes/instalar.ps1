# Descarga en este PC las bibliotecas que GoyraFX usa para generar fotogramas, aumentar la
# resolucion y aplicar neural rendering. Cada archivo viene de su fabricante, se comprueba
# su huella SHA-256 y su firma digital, y queda dentro de runtime_local.
# Solo ASCII: lo ejecuta Windows PowerShell 5.1.
param(
    [string]$App = (Split-Path $PSScriptRoot),
    [switch]$Aceptar,
    [switch]$SinNeural
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
Add-Type -AssemblyName System.IO.Compression.FileSystem
[Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12

$App = (Resolve-Path $App).Path
$Data = Join-Path $App 'runtime_local'
$Nv = Join-Path $Data 'nvidia'
$Intel = Join-Path $Data 'intel\experimental'
$Amd = Join-Path $Data 'amd\fidelityfx'
$Tmp = Join-Path $Data 'descargas'

function Step([string]$Text) { Write-Host ''; Write-Host "=== $Text" -ForegroundColor Cyan }
function Ask([string]$Text) {
    if ($Aceptar) { return $true }
    return (Read-Host "$Text (s/n)") -match '^[sSyY]'
}
function Get-File([string]$Url, [string]$Out, [string]$Sha) {
    if ((Test-Path -LiteralPath $Out) -and (Get-FileHash -LiteralPath $Out).Hash -eq $Sha) { return }
    $part = "$Out.parte"
    if (Test-Path -LiteralPath $part) { Remove-Item -LiteralPath $part -Force }
    & curl.exe -L --fail --retry 3 --progress-bar -o $part $Url
    if ($LASTEXITCODE -ne 0) { throw "No se ha podido descargar $Url" }
    if ((Get-FileHash -LiteralPath $part).Hash -ne $Sha) {
        Remove-Item -LiteralPath $part -Force
        throw "El archivo descargado de $Url no coincide con el esperado. No se ha instalado."
    }
    Move-Item -LiteralPath $part -Destination $Out -Force
}
function Assert-Signed([string]$Path, [string]$Maker) {
    $s = Get-AuthenticodeSignature -LiteralPath $Path
    if ($s.Status -ne 'Valid' -or $s.SignerCertificate.Subject -notmatch $Maker) {
        $state = $s.Status
        Remove-Item -LiteralPath $Path -Force
        throw "$(Split-Path $Path -Leaf) no tiene una firma valida de $Maker ($state). Se ha eliminado."
    }
}
function Expand-Entry($Entry, [string]$Dest) {
    [IO.Compression.ZipFileExtensions]::ExtractToFile($Entry, $Dest, $true)
}

Write-Host 'Componentes de GoyraFX' -ForegroundColor Green
if (-not (Test-Path (Join-Path $App 'GoyraFX.exe'))) { throw 'Ejecuta este instalador desde la carpeta de GoyraFX.' }
if (Get-Process GoyraFX -ErrorAction SilentlyContinue) { throw 'GoyraFX esta abierto. Cierralo y vuelve a ejecutar este instalador.' }

$gpus = @(Get-CimInstance Win32_VideoController | Where-Object { $_.Name -match 'NVIDIA|AMD|Radeon|Intel' })
$rtx = @($gpus | Where-Object { $_.Name -match 'RTX' })
$rtx50 = @($gpus | Where-Object { $_.Name -match 'RTX 50\d\d' })
foreach ($g in $gpus) { Write-Host "Tarjeta grafica: $($g.Name)" }
if ($Aceptar) { $rtx = @(1); $rtx50 = @(1) }

Write-Host ''
Write-Host 'Las bibliotecas son de sus fabricantes y tienen su propia licencia:'
Write-Host '  NVIDIA DLSS:   https://github.com/NVIDIA/DLSS/blob/main/LICENSE.txt'
Write-Host '  NVIDIA VFX:    https://pypi.org/project/nvidia-vfx/'
Write-Host '  Intel XeSS:    https://github.com/intel/xess/blob/main/LICENSE.txt'
Write-Host '  AMD FidelityFX: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK'
if (-not (Ask 'Aceptas esas licencias y quieres descargarlas?')) { Write-Host 'No se ha instalado nada.'; exit 0 }

New-Item -ItemType Directory -Force $Nv, "$Nv\vfg", "$Nv\nr-original", $Intel, $Amd, $Tmp | Out-Null

$dlss = 'https://raw.githubusercontent.com/NVIDIA/DLSS/9981c6350dc58c0ce21f024fd65e31e851c31689/lib/Windows_x86_64/rel'
$xess = 'https://raw.githubusercontent.com/intel/xess/8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0/bin'
$ffx = 'https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX/signedbin'
$files = @()
if ($rtx.Count) {
    $files += @{ N = 'nvngx_dlss.dll';  U = $dlss; D = $Nv; M = 'NVIDIA'; S = 'd00b5b0ab29c3ca101b70c3a5ecb3a01b7ef33766a3383a28a18623083e6123e' }
    $files += @{ N = 'nvngx_dlssg.dll'; U = $dlss; D = $Nv; M = 'NVIDIA'; S = '8d59d49b36410dd6b62fef2503a5871d347415bd85d943fa0848563a95dd50c7' }
}
$files += @{ N = 'libxell.dll';    U = $xess; D = $Intel; M = 'Intel'; S = 'd2030dcd694fda8f2ec7e044b13e6db8f0b56d4ba9113a5efad334e3f3ded8c7' }
$files += @{ N = 'libxess.dll';    U = $xess; D = $Intel; M = 'Intel'; S = '251659dd84a3e84de67c886a4186e01f3eca49b00641906fe38bb6b807e5d5b7' }
$files += @{ N = 'libxess_fg.dll'; U = $xess; D = $Intel; M = 'Intel'; S = 'ec5e0c65e075570c6ede72618bb666d0be0c2e10b2ea9762c0fe8cb8e375ab27' }
$files += @{ N = 'amd_fidelityfx_loader_dx12.dll';          U = $ffx; D = $Amd; M = 'Advanced Micro Devices'; S = 'e2191d3c0828be45eb8affd4e3ec0378f2293adc345b772a7170edcf3b021ecb' }
$files += @{ N = 'amd_fidelityfx_upscaler_dx12.dll';        U = $ffx; D = $Amd; M = 'Advanced Micro Devices'; S = 'aad4fccccb29084a655f9a4f9f613bd22c8c03fb4a0f8840148cc6543b4ccace' }
$files += @{ N = 'amd_fidelityfx_framegeneration_dx12.dll'; U = $ffx; D = $Amd; M = 'Advanced Micro Devices'; S = 'e6843252f58b0341a0d80f6a20bc0d840643ee95bc48c22cac08745344577bb6' }

Step 'DLSS, XeSS y FSR'
foreach ($f in $files) {
    Write-Host $f.N
    $out = Join-Path $f.D $f.N
    Get-File "$($f.U)/$($f.N)" $out $f.S
    Assert-Signed $out $f.M
}

$vfxNeeded = 'cudart64_12.dll', 'NVCVImage.dll', 'nvngxruntime.dll', 'NVVideoEffects.dll', 'nvVFXVideoFrameGeneration.dll', 'nvVFXVideoSuperRes.dll', 'nvngx_vsr.dll'
if ($rtx.Count) {
    Step 'NVIDIA Video Effects: VFG y RTX Video'
    $mark = Join-Path $Nv 'vfg\version-0.2.0.0.txt'
    if (Test-Path $mark) { Write-Host 'Ya instalado.' }
    else {
        $index = 'https://pypi.nvidia.com/nvidia-vfx/'
        $html = (Invoke-WebRequest -UseBasicParsing $index).Content
        $found = [regex]::Matches($html, 'href="([^"#]*nvidia_vfx-0\.2\.0\.0-[^"#]*win_amd64\.whl)#sha256=([0-9a-fA-F]{64})')
        if (-not $found.Count) { throw "NVIDIA ya no ofrece nvidia-vfx 0.2.0.0 en $index" }
        $url = ([Uri]::new([Uri]$index, $found[0].Groups[1].Value)).AbsoluteUri
        if (([Uri]$url).Host -notmatch '(^|\.)nvidia\.com$') { throw "Direccion inesperada: $url" }
        $wheel = Join-Path $Tmp 'nvidia-vfx.zip'
        Get-File $url $wheel $found[0].Groups[2].Value
        $z = [IO.Compression.ZipFile]::OpenRead($wheel)
        try {
            foreach ($e in $z.Entries) {
                if ($e.Name -notmatch '^[\w.-]+\.dll$') { continue }
                $dir = if ($e.Name -eq 'nvngx_truehdr.dll') { $Nv } else { Join-Path $Nv 'vfg' }
                $out = Join-Path $dir $e.Name
                Expand-Entry $e $out
                Assert-Signed $out 'NVIDIA|Microsoft'
                Write-Host $e.Name
            }
        } finally { $z.Dispose() }
        foreach ($n in $vfxNeeded) { if (-not (Test-Path (Join-Path $Nv "vfg\$n"))) { throw "El paquete de NVIDIA no contiene $n" } }
        Set-Content $mark 'nvidia-vfx 0.2.0.0'
        Remove-Item -LiteralPath $wheel -Force
    }
}

if ($rtx50.Count -and -not $SinNeural) {
    Step 'Neural rendering (DLSS 5)'
    $nr = Join-Path $Nv 'nr-original\nvngx_dlssnr.dll'
    $nrSha = '2bc19bc09a7b89dd44f73e2ac0108fcc586e2154bdd0830f242f4f040e28789f'
    if ((Test-Path $nr) -and (Get-FileHash -LiteralPath $nr).Hash -eq $nrSha) { Write-Host 'Ya instalado.' }
    else {
        Write-Host 'NVIDIA solo publica esta biblioteca dentro de RTX Remix 1.6.1 (descarga de 531 MB).'
        Write-Host 'Su licencia no aclara si se puede usar fuera de RTX Remix. Es experimental.'
        if (Ask 'Quieres descargarla para probarla en este PC?') {
            $remix = Join-Path $Tmp 'rtx-remix.zip'
            Get-File 'https://github.com/NVIDIAGameWorks/rtx-remix/releases/download/remix-1.6.1/rtx-remix-for-x64-games-release-remix-1.6.1.zip' $remix '7dd1d44492a609050e44b0e3581cec31135d1ed88b4a91123b4faae91955716a'
            $z = [IO.Compression.ZipFile]::OpenRead($remix)
            try {
                $e = $z.Entries | Where-Object { $_.Name -eq 'nvngx_dlssnr.dll' } | Select-Object -First 1
                if (-not $e) { throw 'RTX Remix no contiene nvngx_dlssnr.dll' }
                Expand-Entry $e $nr
            } finally { $z.Dispose() }
            if ((Get-FileHash -LiteralPath $nr).Hash -ne $nrSha) { Remove-Item -LiteralPath $nr -Force; throw 'nvngx_dlssnr.dll no coincide con el original.' }
            Assert-Signed $nr 'NVIDIA'
            Remove-Item -LiteralPath $remix -Force
            Write-Host 'nvngx_dlssnr.dll'
        }
    }
}
if (Test-Path $Tmp) { Remove-Item -LiteralPath $Tmp -Recurse -Force }

Write-Host ''
Write-Host 'Listo. Abre GoyraFX y activa las funciones que quieras.' -ForegroundColor Green
