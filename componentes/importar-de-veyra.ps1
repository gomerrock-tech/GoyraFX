# Copia a GoyraFX las bibliotecas que trae un paquete oficial de Veyra 2.2.6 que ya tienes
# en este PC. No descarga nada, no cambia la carpeta de Veyra y comprueba cada archivo con
# la lista de huellas SHA-256 del paquete. Solo ASCII: lo ejecuta Windows PowerShell 5.1.
param(
    [string]$App = (Split-Path $PSScriptRoot),
    [string]$Veyra = '',
    [switch]$Aceptar,
    # Lista de archivos del paquete NVIDIA oficial de la version 2.2.6.
    [string]$ManifestSha = '84bb61aaca305470b8a435e15407c8e7900fa41e714d4690269e1529e0a46626'
)
$ErrorActionPreference = 'Stop'
$App = (Resolve-Path $App).Path

function Find-App([string]$Dir) {
    if (-not $Dir) { return $null }
    foreach ($d in $Dir, (Join-Path $Dir 'app')) {
        if ((Test-Path -LiteralPath (Join-Path $d 'package-manifest.json')) -and (Test-Path -LiteralPath (Join-Path $d 'runtime'))) { return (Resolve-Path -LiteralPath $d).Path }
    }
    return $null
}

Write-Host 'Importar componentes de Veyra' -ForegroundColor Green
if (-not (Test-Path (Join-Path $App 'GoyraFX.exe'))) { throw 'Ejecuta este programa desde la carpeta de GoyraFX.' }
if (Get-Process GoyraFX -ErrorAction SilentlyContinue) { throw 'GoyraFX esta abierto. Cierralo y vuelve a intentarlo.' }

$from = Find-App $Veyra
if (-not $from -and -not $Veyra) {
    foreach ($drive in [IO.DriveInfo]::GetDrives()) {
        if ($drive.DriveType -ne 'Fixed' -or -not $drive.IsReady) { continue }
        foreach ($parent in $drive.RootDirectory.FullName, (Join-Path $drive.RootDirectory.FullName 'Veyra')) {
            foreach ($dir in @(Get-ChildItem -LiteralPath $parent -Directory -Filter 'Veyra-2.2.6*' -ErrorAction SilentlyContinue)) {
                if (-not $from) { $from = Find-App $dir.FullName }
            }
        }
    }
}
while (-not $from) {
    if ($Aceptar) { throw 'No se encuentra el paquete de Veyra.' }
    $answer = (Read-Host 'Arrastra aqui la carpeta de Veyra 2.2.6 y pulsa Intro').Trim().Trim('"')
    if (-not $answer) { Write-Host 'No se ha copiado nada.'; exit 0 }
    $from = Find-App $answer
    if (-not $from) { Write-Host 'Esa carpeta no es un paquete de Veyra con sus bibliotecas.' -ForegroundColor Yellow }
}
Write-Host "Origen: $from"

$manifest = Join-Path $from 'package-manifest.json'
if ((Get-FileHash -LiteralPath $manifest).Hash -ne $ManifestSha) {
    throw 'Este paquete no es el oficial Veyra 2.2.6 para NVIDIA, o esta modificado. No se ha copiado nada.'
}
# La de RTX 30 (nr-ampere) esta modificada por terceros y GoyraFX no la usa.
$files = @((Get-Content -LiteralPath $manifest -Raw -Encoding UTF8 | ConvertFrom-Json).files | Where-Object {
    $_.path -match '^(runtime|runtime_local)/' -and $_.path -notmatch '/nr-ampere/' })
if (-not $files.Count) { throw 'El paquete no contiene bibliotecas.' }
$total = ($files | Measure-Object -Property size -Sum).Sum
$free = (Get-Item -LiteralPath $App).PSDrive.Free
if ($null -ne $free -and $free -lt $total + 200MB) { throw "Hacen falta $([math]::Ceiling($total / 1MB) + 200) MB libres." }
if (-not $Aceptar -and (Read-Host "Copiar $($files.Count) archivos ($([math]::Round($total / 1MB)) MB) a GoyraFX? (s/n)") -notmatch '^[sSyY]') {
    Write-Host 'No se ha copiado nada.'; exit 0
}

# La carpeta runtime cambia donde busca GoyraFX, asi que se coloca al final, ya completa.
$new = Join-Path $App 'runtime.nuevo'
if (Test-Path -LiteralPath $new) { Remove-Item -LiteralPath $new -Recurse -Force }
foreach ($f in $files) {
    if ($f.path -match '\.\.|:') { throw "Ruta inesperada: $($f.path)" }
    $source = Join-Path $from ($f.path -replace '/', '\')
    $target = if ($f.path -like 'runtime/*') { Join-Path $new ($f.path.Substring(8) -replace '/', '\') } else { Join-Path $App ($f.path -replace '/', '\') }
    New-Item -ItemType Directory -Force (Split-Path $target) | Out-Null
    $part = "$target.parte"
    Copy-Item -LiteralPath $source -Destination $part -Force
    if ((Get-FileHash -LiteralPath $part).Hash -ne $f.sha256) {
        Remove-Item -LiteralPath $part -Force
        throw "$($f.path) no coincide con el original."
    }
    Move-Item -LiteralPath $part -Destination $target -Force
    Write-Host "  $($f.path)"
}
$runtime = Join-Path $App 'runtime'
if (Test-Path -LiteralPath $runtime) { Remove-Item -LiteralPath $runtime -Recurse -Force }
Move-Item -LiteralPath $new -Destination $runtime

Write-Host ''
Write-Host 'Listo. Abre GoyraFX: DLSS, VFG, RTX Video, XeSS, FSR y neural rendering ya estan.' -ForegroundColor Green
