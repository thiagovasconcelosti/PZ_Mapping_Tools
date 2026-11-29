# Builds WorldEd, TileZed and BuildingEd and assembles the portable package.
# Output: <repo>\..\..\work\PZTools-build and ...\PZTools-portable unless -Out is given.
param([string]$Out)
$ErrorActionPreference = 'Stop'
$Source = Split-Path -Parent $PSScriptRoot
if (-not $Out) { $Out = Join-Path (Split-Path -Parent (Split-Path -Parent $Source)) 'work' }

# qmake/nmake break on paths with spaces: build through a temporary drive letter.
$substDrive = $null
$root = Split-Path -Parent (Split-Path -Parent $Source)
if ("$Source$Out" -match ' ') {
    $used = (Get-PSDrive -PSProvider FileSystem).Name
    $letter = @('Z','Y','X','W','V','U','T','S','R','Q','P') | Where-Object { $used -notcontains $_ } | Select-Object -First 1
    if (-not $letter) { throw 'Nenhuma letra de unidade livre para contornar espacos no caminho' }
    & subst.exe "$($letter):" "$root" | Out-Null
    $substDrive = "$($letter):"
    $Source = $Source.Replace($root, $substDrive)
    $Out = $Out.Replace($root, $substDrive)
    Write-Host "Usando $substDrive para $root (caminho com espacos)"
}
try {
$Build = Join-Path $Out 'PZTools-build'
$Portable = Join-Path $Out 'PZTools-portable'
$QtBin = 'C:\Qt\5.14.2\msvc2017_64\bin'

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Compilador C++ nao encontrado. Rode setup\instalar.bat primeiro.' }
if (-not (Test-Path "$QtBin\qmake.exe")) { throw 'Qt nao encontrado. Rode setup\instalar.bat primeiro.' }
$vcvars = Join-Path $vs.Trim() 'VC\Auxiliary\Build\vcvars64.bat'
# Newer MSVC dropped an API the Qt 5.14 headers use; the shim restores it.
$shim = Join-Path $PSScriptRoot 'msvc_stdext_shim.h'
$env:CL = "/MP /FI`"$shim`""

foreach ($t in @(@('worlded', 'WorldEd\PZWorldEd.pro'), @('tilezed', 'TileZed\tiled.pro'))) {
    $dir = Join-Path $Build $t[0]
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    Write-Host "==> Compilando $($t[0])" -ForegroundColor Cyan
    $cmd = "call `"$vcvars`" >nul && cd /d `"$dir`" && `"$QtBin\qmake.exe`" `"$Source\$($t[1])`" -spec win32-msvc CONFIG+=release && nmake /nologo"
    & cmd.exe /c $cmd
    if ($LASTEXITCODE -ne 0) { throw "Falha ao compilar $($t[0])" }
}

Write-Host '==> Montando pacote portatil' -ForegroundColor Cyan
$sslDir = & (Join-Path $PSScriptRoot 'obter-openssl.ps1') | Select-Object -Last 1
$deployArgs = @{
    TileZedBuildDirectory = (Join-Path $Build 'tilezed')
    WorldEdBuildDirectory = (Join-Path $Build 'worlded')
    DestinationDirectory = $Portable
    QtBinDirectory = $QtBin
}
$deployArgs.OpenSslDirectory = $sslDir
& (Join-Path $Source 'tools\Deploy-WindowsPortableRuntime.ps1') @deployArgs
Write-Host "Pronto: $Portable" -ForegroundColor Green
} finally {
    if ($substDrive) { & subst.exe $substDrive /D | Out-Null }
}
