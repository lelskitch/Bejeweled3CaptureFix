# Builds d3d9.dll and ddraw.dll (32-bit, the game is 32-bit) into dist\
#   .\build.ps1          build only
#   .\build.ps1 -Zip     build, then bundle release\Bejeweled3Fix-<version>.zip (attach it to a GitHub release)
# Needs Visual Studio or the Build Tools with "Desktop development with C++" (x86 tools + a Windows SDK).
param([switch]$Zip)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot

# version comes from src\version.h
$version = ([regex]::Match((Get-Content "$root\src\version.h" -Raw), 'B3_VERSION\s+"([^"]+)"')).Groups[1].Value
if (-not $version) { throw 'could not read the version from src\version.h' }

# find the C++ tools with vswhere (installed with every Visual Studio / Build Tools)
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path $vswhere)) { throw 'Visual Studio / Build Tools not found. Install "Build Tools for Visual Studio" with the C++ workload.' }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'No C++ x86 build tools found. Add the "Desktop development with C++" workload.' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvarsall.bat'

$obj  = Join-Path $root 'build'
$dist = Join-Path $root 'dist'
New-Item -ItemType Directory -Force $obj, $dist | Out-Null

# one source, two dlls: define picks which
$steps = foreach ($d in @(@{ n = 'd3d9'; def = 'B3_D3D9' }, @{ n = 'ddraw'; def = 'B3_DDRAW' })) {
    "rc /nologo /D$($d.def) /fo `"$obj\$($d.n).res`" src\b3fix.rc"
    "cl /nologo /O2 /MT /W3 /LD /D$($d.def) src\b3fix.cpp /Fo`"$obj\$($d.n)_`" /Fe`"$dist\$($d.n).dll`" /link /IMPLIB:`"$obj\$($d.n).lib`" user32.lib kernel32.lib `"$obj\$($d.n).res`""
}
$vswhereDir = Split-Path $vswhere
cmd /c "set `"PATH=$vswhereDir;%PATH%`" && call `"$vcvars`" x86 >nul && cd /d `"$root`" && $($steps -join ' && ')"
if ($LASTEXITCODE -ne 0) { throw 'build failed' }
Write-Host "Built $version -> $dist"

if ($Zip) {
    $stage = Join-Path $obj 'stage'
    Remove-Item $stage -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force $stage, (Join-Path $root 'release') | Out-Null
    foreach ($f in 'dist\d3d9.dll', 'dist\ddraw.dll', 'config\b3fix.ini', 'install.cmd', 'install.ps1', 'uninstall.cmd', 'readme.md') {
        Copy-Item "$root\$f" $stage
    }
    $zipPath = Join-Path $root "release\Bejeweled3Fix-$version.zip"   # not $zip: that is the -Zip switch (names are case-insensitive)
    Remove-Item $zipPath -ErrorAction SilentlyContinue
    Compress-Archive -Path "$stage\*" -DestinationPath $zipPath
    Write-Host "Zipped -> $zipPath"
}
