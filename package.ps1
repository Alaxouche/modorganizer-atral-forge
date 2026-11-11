# Gathers the 64-bit and 32-bit DLLs and proxies of the RelWithDebInfo builds (vsbuild64,
# vsbuild32), with their pdbs, into dist\, and writes their SHA-256 to dist\SHA256SUMS.txt.
$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
$dist = Join-Path $root "dist"
New-Item -ItemType Directory $dist -Force | Out-Null

foreach ($arch in @(@("vsbuild64", "x64"), @("vsbuild32", "x86"))) {
    $build = Join-Path $root $arch[0]
    foreach ($name in "usvfs_$($arch[1]).dll", "usvfs_$($arch[1]).pdb",
                      "usvfs_proxy_$($arch[1]).exe", "usvfs_proxy_$($arch[1]).pdb") {
        $found = Get-ChildItem $build -Recurse -Filter $name -ErrorAction SilentlyContinue |
            Where-Object { $_.FullName -match '\\RelWithDebInfo\\' } |
            Sort-Object LastWriteTime -Descending | Select-Object -First 1
        if (-not $found) { throw "$name introuvable dans $build" }
        Copy-Item $found.FullName $dist -Force
    }
}

$sums = Get-ChildItem $dist -File | Where-Object { $_.Extension -in ".dll", ".exe" } |
    ForEach-Object { "{0}  {1}" -f (Get-FileHash $_.FullName).Hash.ToLower(), $_.Name }
Set-Content (Join-Path $dist "SHA256SUMS.txt") $sums -Encoding ascii
$sums
