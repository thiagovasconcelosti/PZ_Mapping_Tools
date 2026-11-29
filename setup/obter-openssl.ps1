# Downloads the OpenSSL 1.1.1 x64 DLLs that Qt 5.14 and the portable package expect
# (libcrypto-1_1-x64.dll, libssl-1_1-x64.dll). Prints the folder that holds them.
param([string]$Destination = 'C:\Qt\OpenSSL-1.1.1')
$ErrorActionPreference = 'Stop'
$bin = Join-Path $Destination 'x64\bin'
if ((Test-Path (Join-Path $bin 'libcrypto-1_1-x64.dll')) -and (Test-Path (Join-Path $bin 'libssl-1_1-x64.dll'))) {
    Write-Output $bin
    return
}
New-Item -ItemType Directory -Force -Path $Destination | Out-Null
$zip = Join-Path $env:TEMP 'openssl-1.1.1w.zip'
$url = 'https://download.firedaemon.com/FireDaemon-OpenSSL/openssl-1.1.1w.zip'
Write-Host "Baixando $url"
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
Invoke-WebRequest -Uri $url -OutFile $zip -UseBasicParsing
Expand-Archive -Path $zip -DestinationPath $Destination -Force
Remove-Item $zip -ErrorAction SilentlyContinue
$found = Get-ChildItem -Path $Destination -Recurse -Filter 'libcrypto-1_1-x64.dll' | Where-Object { $_.DirectoryName -match 'x64' } | Select-Object -First 1
if (-not $found) { throw 'libcrypto-1_1-x64.dll nao veio no pacote do OpenSSL' }
Write-Output $found.DirectoryName
