# Runs `cmake --build` inside a kept Windows build directory, clearing lingering processes under $Dir first and
# retrying once after 5s + re-clean if the first build fails (guards against transient Windows Defender / LNK1104 locks).
# The clearing is by executable path and by command line (windows-clean-dir.ps1 -CommandLine): a cut job's MSBuild,
# cl, link, cmake or ctest runs from outside $Dir but names it, holds its files, and would race this build.
#
# Usage:  & ./.github/windows-cmake-build.ps1 -Dir $dir [-Config Release] [-ExtraArgs @('--', '/m')]
param(
  [Parameter(Mandatory = $true)][string]$Dir,
  [string]$Config = 'Release',
  [string[]]$ExtraArgs = @()
)
$ErrorActionPreference = 'Stop'
& "$PSScriptRoot\windows-clean-dir.ps1" -Dir $Dir -CommandLine
cmake --build $Dir --config $Config --parallel @ExtraArgs
if ($LASTEXITCODE -eq 0) { exit 0 }
$firstCode = $LASTEXITCODE
Write-Host "windows-cmake-build.ps1: cmake --build exited $firstCode; waiting 5s, clearing processes under $Dir, and retrying once..."
Start-Sleep -Seconds 5
& "$PSScriptRoot\windows-clean-dir.ps1" -Dir $Dir -CommandLine
cmake --build $Dir --config $Config --parallel @ExtraArgs
if ($LASTEXITCODE -ne 0) {
  throw "cmake --build exited $LASTEXITCODE after retry (first attempt exited $firstCode)"
}
