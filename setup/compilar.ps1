# Builds WorldEd, TileZed and BuildingEd and assembles the portable package.
# Output: <repo>\..\..\work\PZTools-build and ...\PZTools-portable unless -Out is given.
param([string]$Out)
$ErrorActionPreference = 'Stop'
$Source = Split-Path -Parent $PSScriptRoot
if (-not $Out) { $Out = Join-Path (Split-Path -Parent (Split-Path -Parent $Source)) 'work' }
$Build = Join-Path $Out 'PZTools-build'
$Portable = Join-Path $Out 'PZTools-portable'
$QtBin = 'C:\Qt\5.14.2\msvc2017_64\bin'

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Compilador C++ nao encontrado. Rode setup\instalar.bat primeiro.' }
if (-not (Test-Path "$QtBin\qmake.exe")) { throw 'Qt nao encontrado. Rode setup\instalar.bat primeiro.' }
$vcvars = Join-Path $vs.Trim() 'VC\Auxiliary\Build\vcvars64.bat'

foreach ($t in @(@('worlded', 'WorldEd\PZWorldEd.pro'), @('tilezed', 'TileZed\tiled.pro'))) {
    $dir = Join-Path $Build $t[0]
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    Write-Host "==> Compilando $($t[0])" -ForegroundColor Cyan
    $cmd = "call `"$vcvars`" >nul && cd /d `"$dir`" && `"$QtBin\qmake.exe`" `"$Source\$($t[1])`" -spec win32-msvc CONFIG+=release && nmake /nologo"
    & cmd.exe /c $cmd
    if ($LASTEXITCODE -ne 0) { throw "Falha ao compilar $($t[0])" }
}

Write-Host '==> Montando pacote portatil' -ForegroundColor Cyan
$ssl = Get-ChildItem -Path 'C:\Qt' -Recurse -Filter 'libcrypto-1_1-x64.dll' -ErrorAction SilentlyContinue | Select-Object -First 1
$deployArgs = @{
    TileZedBuildDirectory = (Join-Path $Build 'tilezed')
    WorldEdBuildDirectory = (Join-Path $Build 'worlded')
    DestinationDirectory = $Portable
    QtBinDirectory = $QtBin
}
if ($ssl) { $deployArgs.OpenSslDirectory = $ssl.DirectoryName }
& (Join-Path $Source 'tools\Deploy-WindowsPortableRuntime.ps1') @args
Write-Host "Pronto: $Portable" -ForegroundColor Green
