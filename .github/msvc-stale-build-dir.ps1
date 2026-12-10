# A build directory kept between jobs on a fleet Windows runner (captain) is started again when its CMakeCache.txt
# names an MSVC toolset that Visual Studio no longer has. At the first configure, CMake caches the tools it found
# under VC\Tools\MSVC\<version>: CMAKE_LINKER and CMAKE_AR, and find_program results such as core_inputs_dumpbin.
# A Visual Studio update removes the old version. MSBuild then compiles with the new one, but every later configure
# keeps the cached paths. On 2026-12-09, Visual Studio 18.12 replaced 14.51.36231 with 14.52.37025 on captain, and
# every MSVC build on both runners stopped at its inputs check ("...14.51.36231/bin/Hostx64/x64/dumpbin.exe failed (no
# such file or directory)") until those directories were removed.
#
# Usage:  & ./.github/msvc-stale-build-dir.ps1 DIR      (before the directory is made and configured)
param([Parameter(Mandatory = $true)][string]$Dir)
$ErrorActionPreference = 'Stop'
$cache = Join-Path $Dir 'CMakeCache.txt'
if (-not (Test-Path -LiteralPath $cache)) { return }
$gone = Select-String -LiteralPath $cache -Pattern '^[^#/][^=]*=(.*?[\\/]VC[\\/]Tools[\\/]MSVC[\\/][0-9][0-9.]*)[\\/]' |
  ForEach-Object { $_.Matches[0].Groups[1].Value } | Sort-Object -Unique |
  Where-Object { -not (Test-Path -LiteralPath $_) } | Select-Object -First 1
if ($gone) {
  Write-Host "msvc-stale-build-dir.ps1: $Dir was configured with $gone, which Visual Studio no longer has; starting it again"
  Remove-Item -LiteralPath $Dir -Recurse -Force
}
