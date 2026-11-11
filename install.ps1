# Installs the usvfs files of dist\ (see README.md, made by package.ps1) into an MO2 2.5.x
# install, after saving the usvfs files it replaces in usvfs-backup-atral\ (once: the first
# backup keeps the files that were there before any install, the official ones).
# -Restore puts those back. Refuses to run while an MO2 of that install is open.
# Usage: .\install.ps1 -Mo2 <install folder> [-Restore]
param(
    [Parameter(Mandatory)][string]$Mo2,
    [switch]$Restore
)

$ErrorActionPreference = "Stop"
$Mo2 = (Resolve-Path $Mo2).Path.TrimEnd('\')

$running = Get-Process ModOrganizer -ErrorAction SilentlyContinue |
    Where-Object { $_.Path -and $_.Path.StartsWith($Mo2, [StringComparison]::OrdinalIgnoreCase) }
if ($running) {
    Write-Host "MO2 tourne encore (pid $($running.Id)). Ferme-le, et le jeu, puis relance ce script."
    exit 1
}

$files  = "usvfs_x64.dll", "usvfs_x86.dll", "usvfs_proxy_x64.exe", "usvfs_proxy_x86.exe"
$pdbs   = "usvfs_x64.pdb", "usvfs_x86.pdb", "usvfs_proxy_x64.pdb", "usvfs_proxy_x86.pdb"
$backup = Join-Path $Mo2 "usvfs-backup-atral"

if ($Restore) {
    if (-not (Test-Path $backup)) {
        Write-Host "Pas de sauvegarde dans $backup."
        exit 1
    }
    foreach ($f in $pdbs) { Remove-Item (Join-Path $Mo2 $f) -ErrorAction SilentlyContinue }
    Get-ChildItem $backup -File | ForEach-Object { Copy-Item $_.FullName $Mo2 -Force }
    Write-Host "usvfs d'origine restaures depuis $backup."
    exit 0
}

$dist = Join-Path $PSScriptRoot "dist"
foreach ($f in $files) {
    if (-not (Test-Path (Join-Path $dist $f))) { throw "$f absent de dist\ : lance package.ps1" }
}

if (-not (Test-Path $backup)) {
    New-Item -ItemType Directory $backup | Out-Null
    foreach ($f in $files + $pdbs) {
        $p = Join-Path $Mo2 $f
        if (Test-Path $p) { Copy-Item $p $backup }
    }
}

foreach ($f in $files + $pdbs) {
    $p = Join-Path $dist $f
    if (Test-Path $p) { Copy-Item $p $Mo2 -Force }
}
foreach ($f in $files) { Unblock-File (Join-Path $Mo2 $f) }
foreach ($f in $files) {
    Write-Host ("{0,-22} {1}" -f $f, (Get-FileHash (Join-Path $Mo2 $f)).Hash.Substring(0, 12))
}
Write-Host "Installe. Sauvegarde des fichiers d'avant dans $backup ; -Restore les remet."
