# Stops any lingering processes whose executable lives inside a runner's kept Windows build directory ($Dir) so a prior
# timed-out or cancelled test/build never leaves a locked .exe/.dll behind for the next job. Scoped strictly to $Dir.
# With -CommandLine it also stops processes whose executable lives elsewhere but whose command line names $Dir: a cut
# job's cmake --build, MSBuild, cl, link or ctest working in that directory, which holds its files and would race the
# next build there. This process and its ancestors (the step's own shell) are never stopped.
#
# Usage:  & ./.github/windows-clean-dir.ps1 -Dir $dir [-CommandLine]
param([Parameter(Mandatory = $true)][string]$Dir, [switch]$CommandLine)
$ErrorActionPreference = 'Stop'
if ([string]::IsNullOrWhiteSpace($Dir) -or $Dir.Length -lt 4) {
  throw "windows-clean-dir.ps1: refusing unsafe directory '$Dir'"
}
if (-not (Test-Path -LiteralPath $Dir)) { exit 0 }
$prefix = ([System.IO.Path]::GetFullPath($Dir)).TrimEnd('\', '/') + '\'
# The directory as a command line may spell it: back or forward slashes, followed by a separator, a quote, a space or
# the end of the line (so C:\b\app does not match C:\b\app-sync).
$bare = $prefix.TrimEnd('\')
$spellings = @($bare, $bare.Replace('\', '/'))
$ends = @('\', '/', '"', "'", ' ')
function Test-NamesDir([string]$Line) {
  if ([string]::IsNullOrEmpty($Line)) { return $false }
  foreach ($d in $spellings) {
    $i = $Line.IndexOf($d, [System.StringComparison]::OrdinalIgnoreCase)
    while ($i -ge 0) {
      $end = $i + $d.Length
      if ($end -ge $Line.Length -or $ends -contains [string]$Line[$end]) { return $true }
      $i = $Line.IndexOf($d, $i + 1, [System.StringComparison]::OrdinalIgnoreCase)
    }
  }
  return $false
}
function Get-ProcessesUnderDir([string]$Prefix) {
  # Do not swallow Win32_Process query failures: a broken WMI/CIM query must fail visibly, not look like 0 processes.
  $all = @(Get-CimInstance Win32_Process -ErrorAction Stop)
  # This process and its ancestors: the step's shell may name $Dir on its own command line.
  $byId = @{}
  foreach ($p in $all) { $byId[[int]$p.ProcessId] = $p }
  $keep = @{}
  $cur = [int]$PID
  while ($cur -gt 0 -and -not $keep.ContainsKey($cur)) {
    $keep[$cur] = $true
    if (-not $byId.ContainsKey($cur)) { break }
    $cur = [int]$byId[$cur].ParentProcessId
  }
  return @($all | Where-Object {
    -not $keep.ContainsKey([int]$_.ProcessId) -and (
      (-not [string]::IsNullOrEmpty($_.ExecutablePath) -and
       $_.ExecutablePath.StartsWith($Prefix, [System.StringComparison]::OrdinalIgnoreCase)) -or
      ($CommandLine -and (Test-NamesDir $_.CommandLine)))
  })
}
$procs = Get-ProcessesUnderDir -Prefix $prefix
if ($procs.Count -eq 0) { exit 0 }
foreach ($p in $procs) {
  Write-Host "windows-clean-dir.ps1: stopping lingering pid $($p.ProcessId) ($($p.ExecutablePath)): $($p.CommandLine)"
  Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue
}
Start-Sleep -Seconds 1
$left = Get-ProcessesUnderDir -Prefix $prefix
foreach ($p in $left) {
  Write-Warning "windows-clean-dir.ps1: process survived stop under ${prefix}: pid=$($p.ProcessId) path=$($p.ExecutablePath) cmd=$($p.CommandLine)"
}
