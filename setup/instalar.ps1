# Installs everything needed to build and run the PZ Mapping Tools fork:
# MSVC C++ build tools, Qt 5.14.2 (msvc2017_64), OpenSSL 1.1 and aqtinstall.
# Safe to run again: each step is skipped when already done.
$ErrorActionPreference = 'Stop'
$QtRoot = 'C:\Qt'
$QtVersion = '5.14.2'
$QtBin = Join-Path $QtRoot "$QtVersion\msvc2017_64\bin"

function Step($text) { Write-Host ''; Write-Host "==> $text" -ForegroundColor Cyan }

function Find-VsWithCpp {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) { return $null }
    $path = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($path) { return $path.Trim() }
    return $null
}

Step 'Compilador C++ (Visual Studio)'
$vs = Find-VsWithCpp
if ($vs) {
    Write-Host "Ja instalado: $vs"
} else {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $existing = $null
    if (Test-Path $vswhere) { $existing = (& $vswhere -latest -products * -property installationPath) }
    if ($existing) {
        Write-Host "Adicionando o workload C++ em $existing (aceite o pedido de administrador)"
        $setup = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\setup.exe"
        $p = Start-Process -FilePath $setup -Verb RunAs -Wait -PassThru -ArgumentList @(
            'modify', '--installPath', "`"$($existing.Trim())`"",
            '--add', 'Microsoft.VisualStudio.Workload.NativeDesktop', '--includeRecommended',
            '--passive', '--norestart')
    } else {
        Write-Host 'Instalando Visual Studio Build Tools 2022 com C++ (aceite o pedido de administrador)'
        $p = Start-Process -FilePath 'winget' -Wait -PassThru -ArgumentList @(
            'install', '--id', 'Microsoft.VisualStudio.2022.BuildTools', '-e',
            '--accept-package-agreements', '--accept-source-agreements',
            '--override', '"--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"')
    }
    if (-not (Find-VsWithCpp)) { throw 'O compilador C++ nao foi encontrado depois da instalacao.' }
}

Step 'Python'
$python = Get-Command python -ErrorAction SilentlyContinue
if (-not $python -or ((& python --version 2>&1) -notmatch 'Python 3')) {
    Write-Host 'Instalando Python 3.12'
    Start-Process -FilePath 'winget' -Wait -ArgumentList @('install', '--id', 'Python.Python.3.12', '-e',
        '--accept-package-agreements', '--accept-source-agreements')
    $env:Path = [Environment]::GetEnvironmentVariable('Path', 'Machine') + ';' + [Environment]::GetEnvironmentVariable('Path', 'User')
}
& python --version

Step 'aqtinstall (baixa o Qt sem conta)'
& python -m pip install --user --upgrade aqtinstall
if ($LASTEXITCODE -ne 0) { throw 'pip falhou' }

Step "Qt $QtVersion"
if (Test-Path (Join-Path $QtBin 'qmake.exe')) {
    Write-Host "Ja instalado: $QtBin"
} else {
    & python -m aqt install-qt windows desktop $QtVersion win64_msvc2017_64 -O $QtRoot
    if ($LASTEXITCODE -ne 0) { throw 'Download do Qt falhou' }
}

Step 'OpenSSL 1.1 (para o pacote portatil)'
$ssl = Get-ChildItem -Path $QtRoot -Recurse -Filter 'libcrypto-1_1-x64.dll' -ErrorAction SilentlyContinue | Select-Object -First 1
if ($ssl) {
    Write-Host "Ja instalado: $($ssl.DirectoryName)"
} else {
    & python -m aqt install-tool windows desktop tools_openssl_x64 -O $QtRoot
    if ($LASTEXITCODE -ne 0) { throw 'Download do OpenSSL falhou' }
}

Step 'Pronto'
Write-Host 'Tudo instalado. Para compilar, de duplo clique em setup\compilar.bat.' -ForegroundColor Green
