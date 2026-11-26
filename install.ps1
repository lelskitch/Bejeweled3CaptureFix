# Installs (or removes) the Bejeweled 3 capture fix in the game folder.
#   .\install.ps1                   find the Steam copy and install
#   .\install.ps1 -GameDir "..."    install into a folder you name (the one holding Bejeweled3.exe)
#   .\install.ps1 -Uninstall        remove the two dlls
#   .\install.ps1 -DryRun           only say where it would install
# Normally run through install.cmd / uninstall.cmd (double click).
param(
    [string]$GameDir,
    [switch]$Uninstall,
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$product = 'Bejeweled 3 Capture Fix'   # matches the dll version resource, how we tell our dlls from anyone else's
$dlls = 'd3d9.dll', 'ddraw.dll'

# look for the dlls beside this script (release zip) or in dist\ (built from source)
$srcDir = if (Test-Path "$here\d3d9.dll") { $here } else { "$here\dist" }
$iniSrc = if (Test-Path "$here\b3fix.ini") { "$here\b3fix.ini" } else { "$here\config\b3fix.ini" }

function Test-Ours($file) { (Get-Item $file).VersionInfo.ProductName -eq $product }

# Steam: registry gives its folder, libraryfolders.vdf lists the extra library folders
function Find-SteamGame {
    $steam = (Get-ItemProperty 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue).SteamPath
    $libs = @()
    if ($steam) {
        $libs += $steam
        $vdf = Join-Path $steam 'steamapps\libraryfolders.vdf'
        if (Test-Path $vdf) {
            $libs += [regex]::Matches((Get-Content $vdf -Raw), '"path"\s+"([^"]+)"') | ForEach-Object { $_.Groups[1].Value -replace '\\\\', '\' }
        }
    }
    foreach ($lib in ($libs | Select-Object -Unique)) {
        $p = Join-Path $lib 'steamapps\common\Bejeweled 3'
        if (Test-Path (Join-Path $p 'Bejeweled3.exe')) { return $p }
    }
}

if (-not $GameDir) {
    if (Test-Path "$here\Bejeweled3.exe") { $GameDir = $here }   # unzipped straight into the game folder
    else { $GameDir = Find-SteamGame }
}
if (-not $GameDir -and -not $DryRun) {
    Write-Host 'Could not find Bejeweled 3 automatically.'
    $GameDir = (Read-Host 'Paste the game folder (the one containing Bejeweled3.exe)').Trim('" ')
}
if (-not $GameDir -or -not (Test-Path (Join-Path $GameDir 'Bejeweled3.exe'))) {
    Write-Host "Bejeweled3.exe not found in: $GameDir"
    exit 1
}
Write-Host "Game folder: $GameDir"
if ($DryRun) { Write-Host 'Dry run, nothing changed.'; exit 0 }

if (Get-Process Bejeweled3 -ErrorAction SilentlyContinue) {
    Write-Host 'Close Bejeweled 3 first (the dlls are locked while it runs).'
    exit 1
}

if ($Uninstall) {
    foreach ($d in $dlls) {
        $f = Join-Path $GameDir $d
        if (-not (Test-Path $f)) { continue }
        if (Test-Ours $f) { Remove-Item $f; Write-Host "Removed $d" }
        else { Write-Host "Left $d alone, it is not ours." }
    }
    Write-Host 'Done. b3fix.ini / b3fix.log (if present) stay in the game folder; delete them by hand if you like.'
    exit 0
}

foreach ($d in $dlls) {
    if (-not (Test-Path (Join-Path $srcDir $d))) { Write-Host "Missing $srcDir\$d (run build.ps1 first?)"; exit 1 }
    $dest = Join-Path $GameDir $d
    if ((Test-Path $dest) -and -not (Test-Ours $dest)) {
        Write-Host "A different $d is already in the game folder (DXVK, ReShade, dgVoodoo?). Not overwriting it."
        exit 1
    }
}
if ((Resolve-Path $srcDir).Path -ne (Resolve-Path $GameDir).Path) {   # skip if unzipped straight into the game folder
    foreach ($d in $dlls) { Copy-Item (Join-Path $srcDir $d) (Join-Path $GameDir $d) -Force }
    if (-not (Test-Path (Join-Path $GameDir 'b3fix.ini'))) { Copy-Item $iniSrc (Join-Path $GameDir 'b3fix.ini') }
    else { Write-Host 'Kept your existing b3fix.ini.' }
}
$ver = (Get-Item (Join-Path $GameDir 'd3d9.dll')).VersionInfo.FileVersion
Write-Host "Installed version $ver. Start the game as usual."
