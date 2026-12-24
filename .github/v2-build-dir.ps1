# A v2 per-commit job's build directory on a fleet Windows runner (captain), kept between jobs: the pwsh side of
# .github/v2-build-env.sh, which says why. D:\nexus-ci\<runner>\v2-<NAME> (C: is nearly full on captain), this
# runner's own; a directory configured from another checkout path, or with an MSVC toolset Visual Studio no longer
# has (.github/msvc-stale-build-dir.ps1), is started again. The sources get the times this directory last saw them with
# (.github/source-times.sh own), so build in it before asking for another directory. Prints the directory.
#
# Usage:  $dir = & ./.github/v2-build-dir.ps1 NAME
param([Parameter(Mandatory = $true)][string]$Name)
$ErrorActionPreference = 'Stop'
if ($Name -notmatch '^[A-Za-z0-9._-]+$') { throw "v2-build-dir.ps1: '$Name' is not a plain directory name" }
if ($env:RUNNER_ENVIRONMENT -ne 'self-hosted') { throw "v2-build-dir.ps1 runs only on the fleet's own runners, not on $($env:RUNNER_ENVIRONMENT) ones" }
$root = if (Test-Path 'D:\') { 'D:\nexus-ci' } else { "$env:RUNNER_TEMP\nexus-ci" }
$runner = $env:RUNNER_NAME -replace '[^A-Za-z0-9_.-]', '_'
$dir = "$root\$runner\v2-$Name"
& "$PSScriptRoot\windows-clean-dir.ps1" -Dir $dir
$src = "$PWD".Replace('\', '/')
if ((Test-Path "$dir\CMakeCache.txt") -and -not (Select-String -Path "$dir\CMakeCache.txt" -SimpleMatch "CMAKE_HOME_DIRECTORY:INTERNAL=$src" -Quiet)) {
  Write-Host "v2-build-dir.ps1: $dir was configured from another source tree; starting it again"
  Remove-Item -Recurse -Force $dir
}
& "$PSScriptRoot/msvc-stale-build-dir.ps1" $dir
New-Item -ItemType Directory -Force -Path $dir | Out-Null
# Git's own bash, by its path: a bare `bash` in pwsh can be WSL's. What it prints goes to the log, not to the caller.
$bash = Join-Path (Split-Path (Split-Path (Get-Command git -CommandType Application | Select-Object -First 1).Source)) 'bin\bash.exe'
if (-not (Test-Path -LiteralPath $bash)) { throw "v2-build-dir.ps1: no Git bash at $bash" }
& $bash .github/source-times.sh own "$($dir.Replace('\', '/'))/.nexus-ci-times" | ForEach-Object { Write-Host $_ }
if ($LASTEXITCODE -ne 0) { throw "source-times.sh own exited $LASTEXITCODE" }
Write-Host "v2-build-dir.ps1: $($env:RUNNER_NAME), $($env:NUMBER_OF_PROCESSORS) processors; build directory $dir"
$dir
