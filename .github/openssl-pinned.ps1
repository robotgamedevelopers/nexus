# The pinned OpenSSL of outbound calls (app/cmake/openssl_pinned.cmake), built once per Windows machine into its
# nexus-ci cache and kept there. Writes the install's directory as its last line of output, for NEXUS_OPENSSL_ROOT.
#
#   & ./.github/openssl-pinned.ps1 [-Cache D:\nexus-ci]
#
# Needs, on the machine: Strawberry Perl (OpenSSL's Windows build refuses MSYS's perl, the one Git ships), and a
# Visual Studio with the C++ tools (nmake and cl, found through vswhere and vcvars64.bat). Configure target VC-WIN64A
# (VC-WIN64-ARM on ARM64) with no-asm, so no NASM is needed. The version, the archive's URL and SHA-256, and the
# Configure options are read from app/cmake/openssl_pinned.cmake. A finished install holds nexus-openssl.stamp
# (archive, SHA-256, target), which the configure checks; with it present this does nothing. Two jobs take turns (a
# lock directory); the stamp is written last and the install is moved into place whole.
param([string]$Cache = 'D:\nexus-ci')
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$pin = Get-Content (Join-Path $root 'app/cmake/openssl_pinned.cmake')
function Val([string]$name) {
  foreach ($line in $pin) { if ($line -match "^set\($name (.*)\)$") { return $Matches[1] } }
  throw "openssl-pinned: no $name in app/cmake/openssl_pinned.cmake"
}
$version = Val 'NEXUS_OPENSSL_PIN_VERSION'
$url = Val 'NEXUS_OPENSSL_PIN_URL'
$sha = Val 'NEXUS_OPENSSL_PIN_SHA256'
$options = (Val 'NEXUS_OPENSSL_PIN_OPTIONS') -split ' '
$target = if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') { 'VC-WIN64-ARM' } else { 'VC-WIN64A' }
$dest = Join-Path $Cache "openssl-$version-$target"
$stamp = "openssl-$version.tar.gz $sha $target"
function Done { (Test-Path "$dest\nexus-openssl.stamp") -and ((Get-Content "$dest\nexus-openssl.stamp" -TotalCount 1) -eq $stamp) }
if (Done) { Write-Output $dest; exit 0 }

New-Item -ItemType Directory -Force -Path $Cache | Out-Null
$lock = "$dest.lock"
$held = $false
for ($i = 0; $i -lt 1800 -and -not $held; $i++) {
  try { New-Item -ItemType Directory -Path $lock -ErrorAction Stop | Out-Null; $held = $true } catch { Start-Sleep -Seconds 1 }
}
if (-not $held) { throw "openssl-pinned: $lock held for 30 minutes" }
$work = Join-Path $Cache ("openssl-build-" + [guid]::NewGuid().ToString('N'))
try {
  if (Done) { Write-Output $dest; exit 0 }
  New-Item -ItemType Directory -Path $work | Out-Null
  $tgz = Join-Path $work 'openssl.tar.gz'
  Invoke-WebRequest -Uri $url -OutFile $tgz -UseBasicParsing
  $have = (Get-FileHash -Algorithm SHA256 $tgz).Hash.ToLowerInvariant()
  if ($have -ne $sha) { throw "openssl-pinned: $url has SHA-256 $have, not $sha" }
  tar -xzf $tgz -C $work
  if ($LASTEXITCODE -ne 0) { throw "tar exited $LASTEXITCODE" }

  $perl = @('C:\Strawberry\perl\bin\perl.exe') + @(Get-Command perl -All -ErrorAction SilentlyContinue | ForEach-Object Source) |
    Where-Object { $_ -and (Test-Path $_) -and ($_ -notmatch '\\Git\\') } | Select-Object -First 1
  if (-not $perl) { throw 'openssl-pinned: no Strawberry Perl (C:\Strawberry\perl\bin\perl.exe); the runner needs it' }
  $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
  $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
  if (-not $vs) { throw 'openssl-pinned: no Visual Studio with the C++ tools' }
  $vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
  $src = Join-Path $work "openssl-$version"
  $install = Join-Path $work 'install'
  $cmd = "call `"$vcvars`" >nul && cd /d `"$src`" && `"$perl`" Configure $target no-asm $($options -join ' ') " +
         "--prefix=`"$install`" --openssldir=`"$install\ssl`" --libdir=lib > `"$work\configure.log`" 2>&1 && " +
         "nmake build_libs > `"$work\build.log`" 2>&1 && nmake install_dev > `"$work\install.log`" 2>&1"
  cmd /c $cmd
  if ($LASTEXITCODE -ne 0) {
    Get-ChildItem "$work\*.log" | ForEach-Object { Get-Content $_ -Tail 40 }
    throw "openssl-pinned: the build exited $LASTEXITCODE"
  }
  Set-Content -Path "$install\nexus-openssl.stamp" -Value $stamp -Encoding ascii
  if (Test-Path $dest) { Remove-Item -Recurse -Force $dest }
  Move-Item $install $dest
  Write-Host "openssl-pinned: built $dest"
  Write-Output $dest
} finally {
  if (Test-Path $work) { Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue }
  Remove-Item -Force $lock -ErrorAction SilentlyContinue
}
