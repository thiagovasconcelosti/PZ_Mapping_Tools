# Downloads the latest portable package built by GitHub Actions (artifact PZTools-portable)
# into a new dated folder. Nothing existing is deleted or overwritten.
#   -Repo owner/name   default: the origin remote of this checkout
#   -Branch ia-api     branch whose last successful build is used
#   -RunId <id>        a specific run instead of the latest
#   -Out <folder>      default: <repo>\..\..\work
param([string]$Repo, [string]$Branch = 'ia-api', [string]$RunId, [string]$Out,
      [string]$Workflow = 'build-windows.yml', [string]$Artifact = 'PZTools-portable')
$ErrorActionPreference = 'Stop'
$Source = Split-Path -Parent $PSScriptRoot
if (-not $Out) { $Out = Join-Path (Split-Path -Parent (Split-Path -Parent $Source)) 'work' }

if (-not (Get-Command gh -ErrorAction SilentlyContinue)) {
    throw 'GitHub CLI (gh) nao encontrado. Instale com: winget install GitHub.cli  e depois rode: gh auth login'
}
& gh auth status 2>$null | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'gh sem login. Rode: gh auth login' }

if (-not $Repo) {
    $url = (& git -C $Source remote get-url origin 2>$null)
    if ($url -match 'github\.com[:/](.+?)(\.git)?$') { $Repo = $Matches[1] }
}
if (-not $Repo) { throw 'Repositorio nao identificado. Passe -Repo dono/nome' }

if (-not $RunId) {
    $runs = & gh run list --repo $Repo --workflow $Workflow --branch $Branch --status success --limit 1 `
        --json databaseId,headSha,createdAt | ConvertFrom-Json
    if (-not $runs) { throw "Nenhum build com sucesso de $Workflow em $Repo ($Branch)" }
    $run = $runs[0]
    $RunId = $run.databaseId
    $sha = $run.headSha.Substring(0, 7)
    $when = ([datetime]$run.createdAt).ToLocalTime().ToString('yyyyMMdd-HHmm')
} else {
    $info = & gh run view $RunId --repo $Repo --json headSha,createdAt | ConvertFrom-Json
    $sha = $info.headSha.Substring(0, 7)
    $when = ([datetime]$info.createdAt).ToLocalTime().ToString('yyyyMMdd-HHmm')
}

$dest = Join-Path $Out "PZTools-portable-$when-$sha"
$n = 2
while (Test-Path $dest) { $dest = Join-Path $Out "PZTools-portable-$when-$sha-$n"; $n++ }
New-Item -ItemType Directory -Force -Path $dest | Out-Null
Write-Host "==> Baixando build $RunId ($sha) de $Repo para $dest" -ForegroundColor Cyan
& gh run download $RunId --repo $Repo --name $Artifact --dir $dest
if ($LASTEXITCODE -ne 0) { throw "Falha ao baixar o artefato $Artifact do build $RunId" }

# Keep the shared paths (Tiles, config, game) of the package in use, if there is one.
$oldIni = Join-Path $Out 'PZTools-portable\settings\PZTools.ini'
$newIni = Join-Path $dest 'settings\PZTools.ini'
if ((Test-Path $oldIni) -and -not (Test-Path $newIni)) {
    New-Item -ItemType Directory -Force -Path (Split-Path $newIni) | Out-Null
    Copy-Item $oldIni $newIni
    Write-Host "Pastas (Tiles/config) copiadas de $oldIni"
}
Write-Host "Pronto: $dest" -ForegroundColor Green
Write-Host "Abrir: $(Join-Path $dest 'bin\TileZed.exe')"
$dest
