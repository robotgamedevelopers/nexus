# A v2 per-commit job's build directory on a fleet Windows runner (captain), kept between jobs: the pwsh side of
# .github/v2-build-env.sh, which says why. D:\nexus-ci\<runner>\v2t-<NAME> (C: is nearly full on captain), this
# runner's own; a directory configured from another checkout path, or with an MSVC toolset Visual Studio no longer
# has (.github/msvc-stale-build-dir.ps1), is started again. The sources get the times this directory last saw them with
# (.github/windows-source-times.ps1), so build in it before asking for another directory. Prints the directory. The
# name was v2-<NAME> until 2026-12-24: a branch without the source times still builds there, and must not build here,
# where its objects would be newer than the times this record gives back.
#
# Usage:  $dir = & ./.github/v2-build-dir.ps1 NAME
param([Parameter(Mandatory = $true)][string]$Name)
$ErrorActionPreference = 'Stop'
if ($Name -notmatch '^[A-Za-z0-9._-]+$') { throw "v2-build-dir.ps1: '$Name' is not a plain directory name" }
if ($env:RUNNER_ENVIRONMENT -ne 'self-hosted') { throw "v2-build-dir.ps1 runs only on the fleet's own runners, not on $($env:RUNNER_ENVIRONMENT) ones" }
$root = if (Test-Path 'D:\') { 'D:\nexus-ci' } else { "$env:RUNNER_TEMP\nexus-ci" }
$runner = $env:RUNNER_NAME -replace '[^A-Za-z0-9_.-]', '_'
$dir = "$root\$runner\v2t-$Name"
& "$PSScriptRoot\windows-clean-dir.ps1" -Dir $dir
$src = "$PWD".Replace('\', '/')
if ((Test-Path "$dir\CMakeCache.txt") -and -not (Select-String -Path "$dir\CMakeCache.txt" -SimpleMatch "CMAKE_HOME_DIRECTORY:INTERNAL=$src" -Quiet)) {
  Write-Host "v2-build-dir.ps1: $dir was configured from another source tree; starting it again"
  Remove-Item -Recurse -Force $dir
}
& "$PSScriptRoot/msvc-stale-build-dir.ps1" $dir
New-Item -ItemType Directory -Force -Path $dir | Out-Null
& "$PSScriptRoot\windows-source-times.ps1" -Dir $dir
Write-Host "v2-build-dir.ps1: $($env:RUNNER_NAME), $($env:NUMBER_OF_PROCESSORS) processors; build directory $dir"
$dir
