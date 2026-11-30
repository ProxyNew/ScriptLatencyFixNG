# Builds mods\PapyrusImprovementsNG\build\PapyrusImprovementsNG.dll (no CommonLib) with Visual Studio 2022's x64 compiler.
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$build = Join-Path $root 'build'
New-Item -ItemType Directory -Force -Path $build | Out-Null
if (-not $env:VSINSTALLDIR) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $env:PATH = (Split-Path -Parent $vswhere) + ';' + $env:PATH  # VsDevCmd calls vswhere by name
    $vs = & $vswhere -version '[17.0,18.0)' -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -latest -property installationPath
    cmd /c "`"$vs\Common7\Tools\VsDevCmd.bat`" -arch=amd64 -host_arch=amd64 -no_logo && set" 2>$null | ForEach-Object {
        if ($_ -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2]) }
    }
}
Push-Location $build
try {
    & cl /nologo /O2 /MT /W3 /std:c++17 /EHsc /LD (Join-Path $root 'PapyrusImprovementsNG.cpp') /Fe:PapyrusImprovementsNG.dll /link /PDBALTPATH:%_PDB% | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "cl failed ($LASTEXITCODE)" }
} finally { Pop-Location }
