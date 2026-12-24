# source-times.sh own for a build directory a fleet Windows runner keeps between jobs: the sources get the times $Dir
# last saw them with, a changed one the time now (.github/source-times.sh says why). Called before the build, in the
# checkout, once per directory; build in it before calling this for another. What it prints goes to the log only.
#
# Usage:  & ./.github/windows-source-times.ps1 -Dir $dir
param([Parameter(Mandatory = $true)][string]$Dir)
$ErrorActionPreference = 'Stop'
# Git's own bash, by its path: a bare `bash` in pwsh can be WSL's. git.exe is in Git\cmd, Git\bin or Git\mingw64\bin.
$git = (Get-Command git -CommandType Application | Select-Object -First 1).Source
$bash = $null
for ($at = Split-Path $git; $at -and -not $bash; $at = Split-Path $at) {
  $try = Join-Path $at 'bin\bash.exe'
  if (Test-Path -LiteralPath $try) { $bash = $try }
}
if (-not $bash) { throw "windows-source-times.ps1: no Git bash beside $git" }
& $bash .github/source-times.sh own "$($Dir.Replace('\', '/'))/.nexus-ci-times" | ForEach-Object { Write-Host $_ }
if ($LASTEXITCODE -ne 0) { throw "source-times.sh own exited $LASTEXITCODE" }
