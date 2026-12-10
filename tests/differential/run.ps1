# Differential check: builds the plugin and the harness from two source trees, runs every scenario on both and
# compares the traces, the plugin's exports and (with -Mutations) proves the comparison sees deliberate changes.
#   run.ps1 -Base <commit> [-New <commit>] [-Seeds 60] [-Mutations]      without -New: the working tree
param([Parameter(Mandatory)][string]$Base, [string]$New = '', [int]$Seeds = 60, [switch]$Mutations)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$out = Join-Path $PSScriptRoot 'out'
$shell = (Get-Process -Id $PID).Path
if (-not $env:VSINSTALLDIR) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $env:PATH = (Split-Path -Parent $vswhere) + ';' + $env:PATH  # VsDevCmd calls vswhere by name
    $vs = & $vswhere -version '[17.0,18.0)' -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -latest -property installationPath
    cmd /c "`"$vs\Common7\Tools\VsDevCmd.bat`" -arch=amd64 -host_arch=amd64 -no_logo && set" 2>$null | ForEach-Object {
        if ($_ -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2]) }
    }
}

# A side's folder: tree\ (src, natives.tsv, build.ps1 of the commit, or of the working tree), the built plugin in
# tree\build, harness.exe, runs\ and ini\.
function New-Side([string]$side, [string]$commit) {
    $dir = Join-Path $out $side
    if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
    $tree = New-Item -ItemType Directory -Force -Path (Join-Path $dir 'tree')
    if ($commit) {
        & git -C $repo archive --format=zip -o (Join-Path $dir 'tree.zip') $commit src natives.tsv build.ps1
        if ($LASTEXITCODE -ne 0) { throw "git archive $commit failed" }
        Expand-Archive (Join-Path $dir 'tree.zip') $tree.FullName
    } else {
        Copy-Item -Recurse (Join-Path $repo 'src') $tree.FullName
        Copy-Item (Join-Path $repo 'natives.tsv'), (Join-Path $repo 'build.ps1') $tree.FullName
    }
    & $shell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $tree.FullName 'build.ps1') | Out-Null  # the DLL and Natives.inc
    if ($LASTEXITCODE -ne 0) { throw "${side}: the plugin does not build" }
    Build-Harness $side (Join-Path $tree.FullName 'src') (Join-Path $tree.FullName 'build')
}
function Build-Harness([string]$side, [string]$src, [string]$inc) {
    $dir = New-Item -ItemType Directory -Force -Path (Join-Path $out $side)
    Push-Location $dir.FullName
    try {
        $log = & cl /nologo /O2 /MT /W3 /std:c++17 /EHsc "/I$src" "/I$inc" (Join-Path $PSScriptRoot 'harness.cpp') /Fe:harness.exe /link /DYNAMICBASE:NO
        if ($LASTEXITCODE -ne 0) { $log | Out-Host; throw "${side}: the harness does not build" }
    } finally { Pop-Location }
}
# Every version (0..4) and seed; a run that hangs is stopped and marked.
function Invoke-Runs([string]$side, [int]$seeds) {
    $dir = Join-Path $out $side
    foreach ($sub in 'runs', 'ini') {
        if (Test-Path "$dir\$sub") { Remove-Item -Recurse -Force "$dir\$sub" }
        New-Item -ItemType Directory -Force -Path "$dir\$sub" | Out-Null
    }
    foreach ($v in 0..4) {
        foreach ($s in 1..$seeds) {
            $p = Start-Process -FilePath "$dir\harness.exe" -ArgumentList $v, $s, "`"$dir\runs\v$v-s$s.txt`"", "`"$dir\ini`"" -NoNewWindow -PassThru
            if (-not $p.WaitForExit(120000)) { $p.Kill(); $p.WaitForExit(); Add-Content "$dir\runs\v$v-s$s.txt" 'HANG' }
        }
    }
}
# The trace without the plugin's log lines (they start with the tick count).
function Get-Trace([string]$file) { if (Test-Path $file) { ((Get-Content $file) -notmatch '^\d+ ') -join "`n" } else { 'MISSING' } }
# The scenarios of side b whose trace differs from side a's.
function Compare-Runs([string]$a, [string]$b) {
    Get-ChildItem (Join-Path $out "$b\runs") | Where-Object { (Get-Trace $_.FullName) -cne (Get-Trace (Join-Path $out "$a\runs\$($_.Name)")) } | ForEach-Object Name
}
# The log lines by template (numbers and native names removed) with their counts, for a review by eye.
function Write-Logs([string]$side) {
    Get-ChildItem (Join-Path $out "$side\runs") | Get-Content | Where-Object { $_ -match '^\d+ ' } | ForEach-Object {
        $_ -replace '^\d+ ', '' -replace 'mark: \S+', 'mark: X' -replace '=-?[\d.]+', '=N' -replace ' t\d+=N', ''
    } | Group-Object | Sort-Object Count -Descending | ForEach-Object { '{0,7} {1}' -f $_.Count, $_.Name } | Set-Content (Join-Path $out "$side\logs.txt")
}

New-Side 'base' $Base
New-Side 'new' $New
Invoke-Runs 'base' $Seeds
Invoke-Runs 'new' $Seeds
$differ = @(Compare-Runs 'base' 'new')
"traces: $(5 * $Seeds) scenarios, $($differ.Count) differ $(($differ | Select-Object -First 5) -join ' ')"
Write-Logs 'base'
Write-Logs 'new'
"log lines by template: $out\base\logs.txt, $out\new\logs.txt"
& python -I (Join-Path $PSScriptRoot 'exports.py') (Get-Item "$out\base\tree\build\*.dll").FullName (Get-Item "$out\new\tree\build\*.dll").FullName
$failed = $differ.Count -gt 0 -or $LASTEXITCODE -ne 0

# Each line of mutations.txt (file@from@to) changes the new tree's behaviour on purpose; the comparison must see it.
if ($Mutations -and -not $failed) {
    $src = Join-Path $out 'mut\src'
    foreach ($line in Get-Content (Join-Path $PSScriptRoot 'mutations.txt')) {
        $file, $from, $to = $line -split '@', 3
        if (Test-Path (Join-Path $out 'mut')) { Remove-Item -Recurse -Force (Join-Path $out 'mut') }
        New-Item -ItemType Directory -Force -Path (Join-Path $out 'mut') | Out-Null
        Copy-Item -Recurse "$out\new\tree\src" $src
        $text = [IO.File]::ReadAllText("$src\$file")
        if (-not $text.Contains($from)) { "mutation not applicable (the text is gone): $line"; $failed = $true; continue }
        [IO.File]::WriteAllText("$src\$file", $text.Replace($from, $to))
        Build-Harness 'mut' $src "$out\new\tree\build"
        Invoke-Runs 'mut' ([Math]::Min($Seeds, 20))
        $seen = @(Compare-Runs 'base' 'mut').Count
        "mutation seen in $seen runs: $file  $from  ->  $to"
        if (-not $seen) { $failed = $true }
    }
}
if ($failed) { exit 1 }
