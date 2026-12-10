# Stops any lingering processes whose executable lives inside a runner's kept Windows build directory ($Dir) so a prior
# timed-out or cancelled test/build never leaves a locked .exe/.dll behind for the next job. Scoped strictly to $Dir.
#
# Usage:  & ./.github/windows-clean-dir.ps1 -Dir $dir
param([Parameter(Mandatory = $true)][string]$Dir)
$ErrorActionPreference = 'Stop'
if ([string]::IsNullOrWhiteSpace($Dir) -or $Dir.Length -lt 4) {
  throw "windows-clean-dir.ps1: refusing unsafe directory '$Dir'"
}
if (-not (Test-Path -LiteralPath $Dir)) { exit 0 }
$prefix = ([System.IO.Path]::GetFullPath($Dir)).TrimEnd('\', '/') + '\'
$procs = @(Get-CimInstance Win32_Process -ErrorAction SilentlyContinue | Where-Object {
  $_.ProcessId -ne $PID -and
  -not [string]::IsNullOrEmpty($_.ExecutablePath) -and
  $_.ExecutablePath.StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase)
})
if ($procs.Count -eq 0) { exit 0 }
foreach ($p in $procs) {
  Write-Host "windows-clean-dir.ps1: stopping lingering pid $($p.ProcessId) ($($p.ExecutablePath))"
  Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue
}
Start-Sleep -Seconds 1
$left = @(Get-CimInstance Win32_Process -ErrorAction SilentlyContinue | Where-Object {
  $_.ProcessId -ne $PID -and
  -not [string]::IsNullOrEmpty($_.ExecutablePath) -and
  $_.ExecutablePath.StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase)
})
if ($left.Count -gt 0) {
  $desc = ($left | ForEach-Object { "$($_.ProcessId):$($_.ExecutablePath)" }) -join ', '
  Write-Warning "windows-clean-dir.ps1: still running under $prefix after stop: $desc"
}
