# A build directory kept between jobs on a fleet Windows runner (captain) is started again when its CMakeCache.txt
# names an MSVC toolset that Visual Studio no longer has. At the first configure, CMake caches the tools it found
# under VC\Tools\MSVC\<version>: CMAKE_LINKER and CMAKE_AR, and find_program results such as core_inputs_dumpbin.
# A Visual Studio update removes the old version. MSBuild then compiles with the new one, but every later configure
# keeps the cached paths. On 2026-12-09, Visual Studio 18.12 replaced 14.51.36231 with 14.52.37025 on captain, and
# every MSVC build on both runners stopped at its inputs check ("...14.51.36231/bin/Hostx64/x64/dumpbin.exe failed (no
# such file or directory)") until those directories were removed.
#
# A toolset path is read from a cache value (a KEY:TYPE=value line; the // and # help lines are not), from a drive
# letter (C:/ or C:\) or a UNC root (\\server\ or //server/) up to VC\Tools\MSVC\<version>. A value that is a list is
# split on ';', and a path does not run back over another drive root or a quote, so in "a;C:/...", "/I C:/inc
# /LIBPATH:C:/..." or '/LIBPATH:"C:/..."' only the toolset's own path is taken. A path taken with the text before it
# would never exist, and the directory would be started again on every run.
#
# Usage:  & ./.github/msvc-stale-build-dir.ps1 DIR      (before the directory is made and configured)
#         & ./.github/msvc-stale-build-dir.ps1 -SelfTest   (the planted cache lines below; on Windows, planted
#                                                          build directories too)
[CmdletBinding(DefaultParameterSetName = 'Dir')]
param(
  [Parameter(Mandatory = $true, Position = 0, ParameterSetName = 'Dir')][string]$Dir,
  [Parameter(Mandatory = $true, ParameterSetName = 'SelfTest')][switch]$SelfTest
)
$ErrorActionPreference = 'Stop'

# The roots a toolset path starts at: a drive letter not preceded by a letter or digit, or a UNC root at the value's
# start or after a space, quote, '=', ',', '(' or ':' (as in /LIBPATH://server/share).
$driveRoot = '(?<![A-Za-z0-9])[A-Za-z]:[\\/]'
$uncRoot = '(?<![^\s"''=,(:])(?:\\\\|//)(?=[^\\/\s"])'
$toolsetPattern = [regex]::new(
  '(?:' + $driveRoot + '|' + $uncRoot + ')' +
  '(?:(?!' + $driveRoot + ')[^"])*?' +
  '[\\/]VC[\\/]Tools[\\/]MSVC[\\/][0-9][0-9.]*(?=[\\/"\s]|$)',
  [System.Text.RegularExpressions.RegexOptions]::IgnoreCase)

# The MSVC toolset directories that CMakeCache.txt lines name, each once.
function Get-MsvcToolsets([string[]]$Lines) {
  $found = foreach ($line in $Lines) {
    if ($line -notmatch '^[^#/][^=]*=(.*)$') { continue }
    foreach ($item in $Matches[1].Split(';')) {
      foreach ($m in $toolsetPattern.Matches($item)) { $m.Value }
    }
  }
  @($found | Sort-Object -Unique)
}

function Invoke-SelfTest {
  $vs = 'C:/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC'
  $cases = @(
    @{ Line = "CMAKE_LINKER:FILEPATH=$vs/14.51.36231/bin/Hostx64/x64/link.exe"; Want = @("$vs/14.51.36231") },
    @{ Line = "core_inputs_dumpbin:FILEPATH=$vs/14.51.36231/bin/Hostx64/x64/dumpbin.exe"; Want = @("$vs/14.51.36231") },
    @{ Line = 'X:STRING=a;C:/VS/VC/Tools/MSVC/14.52.37025/lib'; Want = @('C:/VS/VC/Tools/MSVC/14.52.37025') },
    @{ Line = 'L:STRING=C:/A/VC/Tools/MSVC/14.51.1/lib;C:/B/VC/Tools/MSVC/14.52.2/lib'; Want = @('C:/A/VC/Tools/MSVC/14.51.1', 'C:/B/VC/Tools/MSVC/14.52.2') },
    @{ Line = 'F:STRING=/nologo /LIBPATH:C:/VS/VC/Tools/MSVC/14.51.1/lib/x64 /LIBPATH:D:/x'; Want = @('C:/VS/VC/Tools/MSVC/14.51.1') },
    @{ Line = "F:STRING=/I C:/inc /LIBPATH:C:/Program Files/VS/VC/Tools/MSVC/14.51.1/lib"; Want = @('C:/Program Files/VS/VC/Tools/MSVC/14.51.1') },
    @{ Line = 'F:STRING=/I C:/inc /LIBPATH:"C:/Program Files/VS/VC/Tools/MSVC/14.51.1/lib"'; Want = @('C:/Program Files/VS/VC/Tools/MSVC/14.51.1') },
    @{ Line = 'P:PATH=C:\VS\VC\Tools\MSVC\14.51.1\bin\link.exe'; Want = @('C:\VS\VC\Tools\MSVC\14.51.1') },
    @{ Line = 'P:PATH=\\server\share\VS\VC\Tools\MSVC\14.51.1\bin'; Want = @('\\server\share\VS\VC\Tools\MSVC\14.51.1') },
    @{ Line = 'P:PATH=a;//server/share/VS/VC/Tools/MSVC/14.51.1/bin'; Want = @('//server/share/VS/VC/Tools/MSVC/14.51.1') },
    @{ Line = 'V:PATH=C:/VS/VC/Tools/MSVC/14.51.1'; Want = @('C:/VS/VC/Tools/MSVC/14.51.1') },
    @{ Line = "// Path to a program. $vs/14.51.36231/bin/Hostx64/x64/link.exe"; Want = @() },
    @{ Line = "# $vs/14.51.36231/bin"; Want = @() },
    @{ Line = 'CMAKE_LINKER:FILEPATH=C:/VS/VC/Tools/Llvm/x64/bin/lld-link.exe'; Want = @() },
    @{ Line = 'core_inputs_dumpbin:FILEPATH=core_inputs_dumpbin-NOTFOUND'; Want = @() },
    @{ Line = 'R:STRING=VS/VC/Tools/MSVC/14.51.1/lib'; Want = @() }
  )
  $failed = 0
  foreach ($case in $cases) {
    $got = Get-MsvcToolsets @($case.Line)
    $want = @($case.Want | Sort-Object -Unique)
    if (($got -join '|') -cne ($want -join '|')) {
      Write-Host "msvc-stale-build-dir.ps1 -SelfTest: FAIL: $($case.Line)`n  want: $($want -join ' | ')`n  got:  $($got -join ' | ')"
      $failed++
    }
  }
  # Planted build directories, on Windows only: a toolset path needs a drive letter or a UNC root.
  if ($IsWindows) {
    $base = Join-Path ([System.IO.Path]::GetTempPath()) "msvc-stale-build-dir-selftest-$PID"
    $here = (Join-Path $base 'VS\VC\Tools\MSVC\14.52.37025').Replace('\', '/')
    $gone = (Join-Path $base 'VS\VC\Tools\MSVC\14.51.36231').Replace('\', '/')
    New-Item -ItemType Directory -Force -Path $here | Out-Null
    $dirs = @(
      @{ Name = 'current'; Cache = "CMAKE_LINKER:FILEPATH=$here/bin/Hostx64/x64/link.exe"; Kept = $true },
      @{ Name = 'current-list'; Cache = "X:STRING=a;$here/lib;b"; Kept = $true },
      @{ Name = 'current-flags'; Cache = "F:STRING=/I C:/inc /LIBPATH:$here/lib/x64"; Kept = $true },
      @{ Name = 'clang-cl'; Cache = 'CMAKE_LINKER:FILEPATH=C:/VS/VC/Tools/Llvm/x64/bin/lld-link.exe'; Kept = $true },
      @{ Name = 'stale'; Cache = "CMAKE_LINKER:FILEPATH=$gone/bin/Hostx64/x64/link.exe"; Kept = $false },
      @{ Name = 'stale-list'; Cache = "X:STRING=a;$gone/lib"; Kept = $false },
      @{ Name = 'no-cache'; Cache = $null; Kept = $true }
    )
    try {
      foreach ($d in $dirs) {
        $dir = Join-Path $base $d.Name
        New-Item -ItemType Directory -Force -Path $dir | Out-Null
        if ($null -ne $d.Cache) { Set-Content -LiteralPath (Join-Path $dir 'CMakeCache.txt') -Value @('// a help line', $d.Cache) }
        & $PSCommandPath $dir
        $kept = Test-Path -LiteralPath $dir
        if ($kept -ne $d.Kept) {
          Write-Host "msvc-stale-build-dir.ps1 -SelfTest: FAIL: planted directory '$($d.Name)' was $(if ($kept) { 'kept' } else { 'removed' })"
          $failed++
        }
      }
    } finally {
      Remove-Item -LiteralPath $base -Recurse -Force -ErrorAction SilentlyContinue
    }
  } else {
    Write-Host 'msvc-stale-build-dir.ps1 -SelfTest: not Windows, so the planted build directories are not run'
  }
  if ($failed) { throw "msvc-stale-build-dir.ps1 -SelfTest: $failed failed" }
  Write-Host "msvc-stale-build-dir.ps1 -SelfTest: $($cases.Count) cache lines as planted$(if ($IsWindows) { ', and the planted build directories' })"
}

if ($SelfTest) { Invoke-SelfTest; return }

$cache = Join-Path $Dir 'CMakeCache.txt'
if (-not (Test-Path -LiteralPath $cache)) { return }
$gone = Get-MsvcToolsets (Get-Content -LiteralPath $cache) |
  Where-Object { -not (Test-Path -LiteralPath $_) } | Select-Object -First 1
if ($gone) {
  Write-Host "msvc-stale-build-dir.ps1: $Dir was configured with $gone, which Visual Studio no longer has; starting it again"
  Remove-Item -LiteralPath $Dir -Recurse -Force
}
