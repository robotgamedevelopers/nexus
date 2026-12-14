# Rust on a fleet Windows runner (captain): one toolchain, every byte checked against a sha256 pinned in this file, and
# cargo started only by this script, which checks the toolchain again in the process that starts it. The windows-build
# action and the nightly's windows-from-source job install it; cmake/policy.cmake builds with it (cmake/pinned_rust.cmake
# writes the command), and so does anything else that compiles Rust on a Windows runner.
#
# The jobs of a machine's runners run as one Windows user, a pull request's among them, so a job can write whatever
# another reads. Nothing is therefore found by looking, and nothing checked in one step is trusted in a later one.
#
# install  -Dir <dir>: the runner's own directory for Rust (D:\nexus-ci\<runner>\rust). Two runners never share one,
#          so there is no lock, and no install but this job's. The tarballs of $Components are fetched, each checked
#          against its sha256, and unpacked into <dir>\<name>-<hash of the pins>; the sorted list of that directory's
#          files with their sha256s must hash to $ToolchainFilesSha256. A directory already there is checked the same
#          way on every run and unpacked again when anything differs; toolchains of other pins are removed. There is
#          no rustup: no proxies, no settings.toml, no default or other toolchain to reach, and no link to retarget.
# use      -Dir <dir> -Cargo <cargo's arguments, joined with commas>, from the directory cargo is to run in. In the
#          process that then starts cargo:
#          - every file of the toolchain is opened for reading with a share mode that lets others only read, and is
#            hashed through that handle; the list must hash to the pin, or cargo is not run. The handles stay open
#            until cargo has ended, and Windows refuses, whoever asks, to open a file held so for writing, to
#            delete, rename or replace it, or to rename a directory it is in. The bytes that were checked are the
#            bytes that run.
#          - cargo is <toolchain>\bin\cargo.exe by its absolute path, and RUSTC and RUSTDOC name its neighbours the
#            same way: no PATH, no directory of the user's profile, no cargo.com beside a cargo.exe, no path kept in
#            a CMakeCache.txt.
#          - every CARGO* and RUST* variable is taken out of the environment (RUSTC_WRAPPER, CARGO_BUILD_RUSTC_WRAPPER,
#            CARGO_TARGET_<triple>_LINKER, RUSTFLAGS, RUSTUP_TOOLCHAIN, a CARGO_HOME of another's), but a
#            CARGO_BUILD_JOBS that is a number; CARGO_HOME is <dir>\cargo-home.
#          - the configuration cargo reads is pinned absent: a .cargo in the directory cargo runs in and in each one
#            above it, and CARGO_HOME's config, config.toml, credentials and credentials.toml (a rustc wrapper, a
#            linker, a runner, a credential provider, a replaced source). What is there is removed, a link as the
#            link itself and never what it points at; a link among those directories themselves is refused.
#          - when cargo has ended the toolchain is listed and hashed once more and the configuration looked for once
#            more: a file that appeared fails the run, by name.
#
# What this leaves open, and why: a job of the same Windows user, running at the same moment and aimed at this one,
# can add a file where none is pinned (a .cargo above the working directory, a DLL beside rustc.exe) and take it away
# before the check that follows cargo, and can write to this job's processes, its checkout, and its kept build and
# crate directories. Windows gives a user no way to refuse itself a new file in its own directory, or its own
# processes: that takes a Windows user of its own for each runner, or a runner made new for each job, which is a
# change to the host and not to this file.
#
# Why no rustup: it adds nothing here but places to plant. Its proxies choose a toolchain from settings.toml,
# RUSTUP_TOOLCHAIN, overrides and rust-toolchain files, and a channel it installs is whatever static.rust-lang.org
# serves that day. This script checks every byte that runs, and runs it by path.
#
# Where the pins came from (2026-12-12), and how to move them to another release:
#   https://static.rust-lang.org/dist/channel-rust-1.98.1.toml, sha256
#   a7c8774a5fd8441c997d94c029776cbc5eb111e9d72ab5d256fa69866644347e, equal to the .sha256 published beside it, its
#   signature (.asc) good from the Rust release key 108F 6620 5EAE B0AA A8DD 5E1C 85AB 96E6 FA1B E5FE. Each
#   component's sha256 below is that manifest's [pkg.<name>.target.x86_64-pc-windows-msvc] hash, for its url (.tar.gz),
#   and equals the .sha256 published beside the tarball; the downloaded tarballs hashed to them. The manifest is
#   where the pins were read, and nothing reads it again: the script fetches the tarballs alone.
#
# Usage:  $toolchain = & ./.github/windows-rust-pinned.ps1 -Dir D:\nexus-ci\<runner>\rust   (the toolchain's directory)
#         $toolchain = & ./.github/windows-rust-pinned.ps1 -Dir D:\nexus-ci\<runner>\rust -CheckOnly
#                  (a per-commit job: nothing downloaded or unpacked; a toolchain not as pinned throws, by name)
#         pwsh -NoProfile -File .github/windows-rust-pinned.ps1 -Dir D:\nexus-ci\<runner>\rust -Cargo build,--release
#                  (cargo, guarded as above; its exit status is the script's)
#         & ./.github/windows-rust-pinned.ps1 -SelfTest   (planted files and hashes, no network; any OS with pwsh)
param(
  [string]$Dir,
  [switch]$CheckOnly,
  [string]$Cargo,
  [switch]$SelfTest
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$RustVersion = '1.98.1'
$Target = 'x86_64-pc-windows-msvc'
$ToolchainName = "nexus-$RustVersion-$Target"
# The sha256 of the file list (Get-ToolchainFileList) of the directory these components unpack to: worked out by
# unpacking the checked tarballs with this script (2026-12-12), and equal to the same list of rustup's own install of
# 1.98.1 on captain, less rustup's bookkeeping files (made with sha256sum and LC_ALL=C sort in WSL). A change of
# $Components needs this worked out again: the install fails, naming the list's sha256, until it is.
$ToolchainFilesSha256 = '953de93fba03b81c9f7e681d43374538ecde8674aa4880960590f3b30fa138c7'
$Components = @(
  @{ Name = 'rustc'; Url = 'https://static.rust-lang.org/dist/2026-09-03/rustc-1.98.1-x86_64-pc-windows-msvc.tar.gz'; Sha256 = '526753d3501852ece15a7d06f8ab399b1b86ca81eb7be153802dfd9342f92986' },
  @{ Name = 'rust-std'; Url = 'https://static.rust-lang.org/dist/2026-09-03/rust-std-1.98.1-x86_64-pc-windows-msvc.tar.gz'; Sha256 = '76a8e6b6e59d54a50d7b431de4ea965fb572a6e53e89a3f7e5ee9231bdb9e0c7' },
  @{ Name = 'cargo'; Url = 'https://static.rust-lang.org/dist/2026-09-03/cargo-1.98.1-x86_64-pc-windows-msvc.tar.gz'; Sha256 = 'fb5117689ea7d96578cff842f62397737571d11276ee78f58546ace3fbd07a13' }
)

function ConvertTo-Hex([byte[]]$Bytes) { [System.BitConverter]::ToString($Bytes).Replace('-', '').ToLower() }

function Get-Sha256([string]$Path) { (Get-FileHash -Algorithm SHA256 -LiteralPath $Path).Hash.ToLower() }

function Get-StreamSha256([System.IO.Stream]$Stream) {
  ConvertTo-Hex ([System.Security.Cryptography.SHA256]::Create().ComputeHash($Stream))
}

function Get-TextSha256([string]$Text) {
  ConvertTo-Hex ([System.Security.Cryptography.SHA256]::Create().ComputeHash([System.Text.Encoding]::UTF8.GetBytes($Text)))
}

function Get-Tar {
  if ($IsWindows) { return "$env:SystemRoot\System32\tar.exe" }
  return 'tar'
}

# The file at $Dest, with sha256 $Sha256: kept if it is there already with that hash, else fetched ($Fetch, given the
# URL and a path to write) to $Dest.partial and moved into place only when its hash is the pin. Anything else throws,
# and leaves no file behind under either name.
function Save-Verified([string]$Url, [string]$Sha256, [string]$Dest, [scriptblock]$Fetch) {
  if ($Sha256 -notmatch '^[0-9a-f]{64}$') { throw "the pin for $Url is '$Sha256', not a sha256" }
  if ((Test-Path -LiteralPath $Dest) -and (Get-Sha256 $Dest) -eq $Sha256) { return }
  $partial = "$Dest.partial"
  Remove-Item -Force -LiteralPath $Dest, $partial -ErrorAction SilentlyContinue
  try {
    & $Fetch $Url $partial | Out-Null
    if (-not (Test-Path -LiteralPath $partial)) { throw "fetching $Url wrote nothing" }
    $got = Get-Sha256 $partial
    if ($got -ne $Sha256) { throw "$Url has sha256 $got, and the pin is $Sha256" }
    Move-Item -Force -LiteralPath $partial -Destination $Dest
  } finally {
    Remove-Item -Force -LiteralPath $partial -ErrorAction SilentlyContinue
  }
}

# Removes $Path. A link (a junction or symbolic link, a reparse point) is removed as the link itself and never
# followed, at any depth: Remove-Item -Recurse in older PowerShell followed a junction and emptied its target.
function Remove-Tree([string]$Path) {
  $item = Get-Item -LiteralPath $Path -Force -ErrorAction SilentlyContinue
  if (-not $item) { return }
  $isLink = $item.LinkType -or ($item.Attributes -band [System.IO.FileAttributes]::ReparsePoint)
  if ($item.PSIsContainer -and $isLink) { [System.IO.Directory]::Delete($item.FullName, $false); return }
  if (-not $item.PSIsContainer) { Remove-Item -Force -LiteralPath $item.FullName; return }
  foreach ($child in @(Get-ChildItem -LiteralPath $item.FullName -Force)) { Remove-Tree $child.FullName }
  [System.IO.Directory]::Delete($item.FullName, $false)
}

# Whether the directory $Path is a link (a junction or a symbolic link) and not a directory of its own.
function Test-Link([string]$Path) {
  $item = Get-Item -LiteralPath $Path -Force -ErrorAction SilentlyContinue
  if (-not $item) { return $false }
  return [bool]($item.LinkType -or ($item.Attributes -band [System.IO.FileAttributes]::ReparsePoint))
}

# $Path and every directory above it, nearest first, to the root of its drive, or to $Top when one is given (the
# self-test's stand-in for the root). These are the directories cargo reads a .cargo from when it runs in $Path.
function Get-DirChain([string]$Path, [string]$Top) {
  $dirs = @()
  $stop = ''
  if ($Top) { $stop = [System.IO.Path]::GetFullPath($Top) }
  $d = [System.IO.Path]::GetFullPath($Path)
  while ($d) {
    $dirs += $d
    if ($stop -and $d -eq $stop) { break }
    $d = Split-Path -Parent $d
  }
  return , $dirs
}

# The text the directory's name is hashed from: one line per component, its name, sha256 and URL.
function Get-PinsText([object[]]$Pins) { ($Pins | ForEach-Object { "$($_.Name) $($_.Sha256) $($_.Url)" }) -join "`n" }

# The toolchain's directory under $Base, named by a hash of the pins.
function Get-ToolchainDir([string]$Base, [string]$Name, [object[]]$Pins) {
  Join-Path $Base "$Name-$((Get-TextSha256 (Get-PinsText $Pins)).Substring(0, 16))"
}

$FileListName = '.nexus-files.sha256'

# $Path opened for reading, for as long as the handle is kept, with a share mode that lets others only read: Windows
# then refuses every open of the file for writing, every delete, rename or replacement of it, and the rename of a
# directory it is in, whoever asks (the self-test tries each).
function Open-Held([string]$Path) {
  try {
    return [System.IO.FileStream]::new($Path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::Read)
  } catch {
    throw "$Path cannot be held for reading alone, so nothing is run with it: $($_.Exception.Message)"
  }
}

# Every file under $Dir (hidden ones too; the kept list itself left out) as "<sha256>  <path>" lines, the path
# relative with / separators, sorted ordinally, each ending in a newline. A link is never followed and is listed as
# "link  <path>", a directory's as a file's, so no directory with a link in it is as pinned: Windows loads a DLL
# from a directory named rustc.exe.local before any other, and a junction of that name would bring one in with no
# file added here. With $Hold, each file is opened with Open-Held, hashed through that handle, and the handle added
# to $Hold for the caller to keep: the list is then of bytes that cannot change while they are kept.
function Get-ToolchainFileList([string]$Dir, [System.Collections.Generic.List[System.IO.FileStream]]$Hold) {
  $lines = [System.Collections.Generic.List[string]]::new()
  foreach ($d in Get-ChildItem -LiteralPath $Dir -Recurse -Directory -Force) {
    if (-not ($d.Attributes -band [System.IO.FileAttributes]::ReparsePoint)) { continue }
    $lines.Add('link  ' + [System.IO.Path]::GetRelativePath($Dir, $d.FullName).Replace('\', '/'))
  }
  foreach ($f in Get-ChildItem -LiteralPath $Dir -Recurse -File -Force) {
    $relative = [System.IO.Path]::GetRelativePath($Dir, $f.FullName).Replace('\', '/')
    if ($relative -eq $FileListName) { continue }
    if ($f.Attributes -band [System.IO.FileAttributes]::ReparsePoint) { $lines.Add("link  $relative"); continue }
    if ($null -eq $Hold) { $lines.Add("$(Get-Sha256 $f.FullName)  $relative"); continue }
    $stream = Open-Held $f.FullName
    $Hold.Add($stream)
    $lines.Add("$(Get-StreamSha256 $stream)  $relative")
  }
  $sorted = $lines.ToArray()
  [System.Array]::Sort($sorted, [System.StringComparer]::Ordinal)
  -join ($sorted | ForEach-Object { "$_`n" })
}

# '' when $List, a file list of $Dir, is the pinned one, else why not (with the files that differ from the list the
# directory keeps, when it keeps one).
function Test-ToolchainList([string]$Dir, [string]$List, [string]$FilesSha256) {
  $got = Get-TextSha256 $List
  if ($got -eq $FilesSha256) { return '' }
  $why = "the files in $Dir list to sha256 $got, and the pin is $FilesSha256"
  $kept = Join-Path $Dir $FileListName
  if (Test-Path -LiteralPath $kept -PathType Leaf) {
    $was = @((Get-Content -Raw -LiteralPath $kept) -split "`n" | Where-Object { $_ })
    $now = @($List -split "`n" | Where-Object { $_ })
    $diff = @(Compare-Object -ReferenceObject $was -DifferenceObject $now -ErrorAction SilentlyContinue | Select-Object -First 5 | ForEach-Object { "$(if ($_.SideIndicator -eq '=>') { 'now' } else { 'was' }) $($_.InputObject)" })
    if ($diff.Count) { $why += "; " + ($diff -join '; ') }
  }
  return $why
}

# '' when $Dir's files are those of the pinned file list, else why not.
function Test-ToolchainDir([string]$Dir, [string]$FilesSha256) {
  if (-not (Test-Path -LiteralPath $Dir -PathType Container)) { return "there is no $Dir" }
  return (Test-ToolchainList $Dir (Get-ToolchainFileList $Dir) $FilesSha256)
}

# The toolchain unpacked from the pinned tarballs into $Dir, unless every file there is already as pinned. Each
# tarball (fetched with Save-Verified into $Work) is a rust-installer package: <package>/components lists its
# components, and each component's files are under <package>/<component>/, as install.sh would copy them into the
# prefix (its manifest.in left out). They are merged into $Dir.partial, whose file list must hash to $FilesSha256,
# and the directory is renamed into place. Returns $true when it unpacked.
function Install-PinnedToolchain([string]$Dir, [object[]]$Pins, [string]$FilesSha256, [string]$Work, [scriptblock]$Fetch) {
  $why = Test-ToolchainDir $Dir $FilesSha256
  if (-not $why) { return $false }
  Write-Host "Rust is unpacked again from the pinned tarballs: $why"
  $partial = "$Dir.partial"
  foreach ($d in @($Dir, $partial, $Work)) { Remove-Tree $d }
  New-Item -ItemType Directory -Force -Path $partial, $Work | Out-Null
  try {
    foreach ($pin in $Pins) {
      $archive = Join-Path $Work (($pin.Url -split '/')[-1])
      Save-Verified $pin.Url $pin.Sha256 $archive $Fetch
      $unpacked = Join-Path $Work "unpacked-$($pin.Name)"
      New-Item -ItemType Directory -Force -Path $unpacked | Out-Null
      & (Get-Tar) -xzf $archive -C $unpacked | Out-Host
      if ($LASTEXITCODE -ne 0) { throw "tar -xzf $archive exited $LASTEXITCODE" }
      Remove-Item -Force -LiteralPath $archive
      $package = @(Get-ChildItem -LiteralPath $unpacked -Directory)
      if ($package.Count -ne 1) { throw "$($pin.Url) does not hold one package directory" }
      $components = Join-Path $package[0].FullName 'components'
      if (-not (Test-Path -LiteralPath $components)) { throw "$($pin.Url) has no components list" }
      $names = @(Get-Content -LiteralPath $components | Where-Object { $_.Trim() })
      if ($names.Count -eq 0) { throw "$($pin.Url) lists no components" }
      foreach ($component in $names) {
        if ($component -notmatch '^[A-Za-z0-9_.-]+$') { throw "$($pin.Url) lists a component named '$component'" }
        $from = Join-Path $package[0].FullName $component
        if (-not (Test-Path -LiteralPath $from -PathType Container)) { throw "$($pin.Url) lists $component, and has no directory for it" }
        foreach ($file in Get-ChildItem -LiteralPath $from -Recurse -File -Force) {
          $relative = [System.IO.Path]::GetRelativePath($from, $file.FullName)
          if ($relative -eq 'manifest.in') { continue }
          $to = Join-Path $partial $relative
          New-Item -ItemType Directory -Force -Path (Split-Path -Parent $to) | Out-Null
          Move-Item -Force -LiteralPath $file.FullName -Destination $to
        }
      }
      Remove-Tree $unpacked
    }
    $list = Get-ToolchainFileList $partial
    $got = Get-TextSha256 $list
    if ($got -ne $FilesSha256) { throw "Rust unpacked from the pinned tarballs lists to sha256 $got, and the pin (`$ToolchainFilesSha256) is $FilesSha256" }
    Set-Content -NoNewline -LiteralPath (Join-Path $partial $FileListName) -Value $list
    Rename-Item -LiteralPath $partial -NewName (Split-Path -Leaf $Dir)
  } finally {
    foreach ($d in @($partial, $Work)) { Remove-Tree $d }
  }
  return $true
}

# The toolchain directories of other pins in $Base (the runner's directory for Rust), removed: an older release's,
# or one left half unpacked. $Keep, and whatever is not named as a toolchain is, stay.
function Remove-OtherToolchains([string]$Base, [string]$Keep) {
  $keepName = Split-Path -Leaf $Keep
  foreach ($entry in @(Get-ChildItem -LiteralPath $Base -Force -Directory)) {
    if ($entry.Name -eq $keepName -or $entry.Name -notmatch '^nexus-.+-[0-9a-f]{16}(\.partial)?$') { continue }
    Write-Host "removed, as a toolchain of other pins: $($entry.FullName)"
    Remove-Tree $entry.FullName
  }
}

# The configuration cargo would read: $CargoHome's config, config.toml, credentials and credentials.toml, and a .cargo
# in any of $Dirs (the directory cargo runs in and each one above it). The pin is that there is none: the ones there
# are returned. A job could plant one to run its own code in a later job's build (a rustc wrapper, a linker, a
# runner, a credential provider, a replaced source).
function Get-CargoConfig([string]$CargoHome, [string[]]$Dirs) {
  $found = @()
  foreach ($name in 'config', 'config.toml', 'credentials', 'credentials.toml') {
    $f = Join-Path $CargoHome $name
    if (Get-Item -LiteralPath $f -Force -ErrorAction SilentlyContinue) { $found += $f }
  }
  foreach ($d in $Dirs) {
    $f = Join-Path $d '.cargo'
    if (Get-Item -LiteralPath $f -Force -ErrorAction SilentlyContinue) { $found += $f }
  }
  return , $found
}

# That configuration removed, each by name, a link as the link itself; fails loud when any is still there.
function Clear-CargoConfig([string]$CargoHome, [string[]]$Dirs) {
  $found = Get-CargoConfig $CargoHome $Dirs
  if ($found.Count -eq 0) { return }
  Write-Host "removed, as cargo would read it and none is pinned: $($found -join '; ')"
  foreach ($f in $found) { Remove-Tree $f }
  $still = Get-CargoConfig $CargoHome $Dirs
  if ($still.Count -ne 0) { throw "cargo is not run: its configuration could not be removed: $($still -join '; ')" }
}

# The variables of this process that cargo, rustc and rustup read: every one named CARGO* or RUST*, with its value.
function Get-RustEnvironment {
  $found = @{}
  foreach ($name in @([System.Environment]::GetEnvironmentVariables().Keys)) {
    if ([string]$name -match '^(CARGO|RUST)') { $found[[string]$name] = [System.Environment]::GetEnvironmentVariable([string]$name) }
  }
  return $found
}

# Cargo's environment made the pinned one: every CARGO* and RUST* variable removed but a CARGO_BUILD_JOBS that is a
# number (cmake/policy.cmake's, from the job's cores), then CARGO_HOME, RUSTC and RUSTDOC set. A job's environment is
# the runner's, and a variable there can name a compiler as well as a file can. Returns what was there, for
# Restore-RustEnvironment. A variable is removed with [NullString]::Value: PowerShell hands a method $null as '',
# which .NET 9 sets as an empty value and no longer removes.
function Set-RustEnvironment([string]$CargoHome, [string]$Rustc, [string]$Rustdoc) {
  $was = Get-RustEnvironment
  $removed = @()
  foreach ($name in @($was.Keys)) {
    if ($name -ieq 'CARGO_BUILD_JOBS' -and $was[$name] -match '^[1-9][0-9]*$') { continue }
    [System.Environment]::SetEnvironmentVariable($name, [NullString]::Value)
    $removed += $name
  }
  if ($removed.Count -ne 0) { Write-Host "left out of cargo's environment: $(($removed | Sort-Object) -join ', ')" }
  [System.Environment]::SetEnvironmentVariable('CARGO_HOME', $CargoHome)
  [System.Environment]::SetEnvironmentVariable('RUSTC', $Rustc)
  [System.Environment]::SetEnvironmentVariable('RUSTDOC', $Rustdoc)
  return $was
}

function Restore-RustEnvironment([hashtable]$Was) {
  foreach ($name in @((Get-RustEnvironment).Keys)) { [System.Environment]::SetEnvironmentVariable($name, [NullString]::Value) }
  foreach ($name in @($Was.Keys)) { [System.Environment]::SetEnvironmentVariable($name, $Was[$name]) }
}

# Cargo, run as pinned: the guard every use of cargo on a Windows runner goes through (the header says what each part
# is for). $Toolchain's files are held and hashed against $FilesSha256, $RealDirs (the directories the toolchain,
# $CargoHome and cargo's working directory are reached through) hold no link, the configuration of $CargoHome and
# $ConfigDirs (the working directory and each one above it) is removed, the environment is made the pinned one, and
# $Run is given the toolchain's cargo.exe and $CargoArgs and returns cargo's exit status, which is returned. Throws,
# without running cargo, when the toolchain is not as pinned or a link is in the way; and after cargo, when a file of
# the toolchain or a configuration appeared while it ran.
function Invoke-PinnedCargo([string]$Toolchain, [string]$FilesSha256, [string]$CargoHome, [string[]]$ConfigDirs,
  [string[]]$RealDirs, [string[]]$CargoArgs, [scriptblock]$Run) {
  $links = @($RealDirs | Where-Object { Test-Link $_ })
  if ($links.Count -ne 0) { throw "cargo is not run: $($links -join '; ') is a link, and no directory the pinned Rust or cargo's configuration is reached through may be one" }
  if (-not (Test-Path -LiteralPath $Toolchain -PathType Container)) { throw "Rust is not as pinned, so cargo is not run: there is no $Toolchain" }
  New-Item -ItemType Directory -Force -Path $CargoHome | Out-Null
  Clear-CargoConfig $CargoHome $ConfigDirs
  $held = [System.Collections.Generic.List[System.IO.FileStream]]::new()
  $environment = $null
  try {
    $why = Test-ToolchainList $Toolchain (Get-ToolchainFileList $Toolchain $held) $FilesSha256
    if ($why) { throw "Rust is not as pinned, so cargo is not run: $why" }
    $cargo = [System.IO.Path]::Combine($Toolchain, 'bin', 'cargo.exe')
    $rustc = [System.IO.Path]::Combine($Toolchain, 'bin', 'rustc.exe')
    foreach ($tool in @($cargo, $rustc)) {
      if (-not (Test-Path -LiteralPath $tool -PathType Leaf)) { throw "cargo is not run: the pinned Rust has no $tool" }
    }
    $environment = Set-RustEnvironment $CargoHome $rustc ([System.IO.Path]::Combine($Toolchain, 'bin', 'rustdoc.exe'))
    $code = & $Run $cargo $CargoArgs
    if ($code -isnot [int]) { throw "cargo's exit status was not read (it gave '$code')" }
    $appeared = Get-CargoConfig $CargoHome $ConfigDirs
    $why = Test-ToolchainDir $Toolchain $FilesSha256
    if ($why) { $appeared += $why }
    if ($appeared.Count -ne 0) { throw "not as pinned while cargo ran, so what it built is not to be trusted: $($appeared -join '; ')" }
    return $code
  } finally {
    if ($null -ne $environment) { Restore-RustEnvironment $environment }
    foreach ($stream in $held) { $stream.Dispose() }
  }
}

function Invoke-Curl([string]$Url, [string]$Out) {
  curl.exe -fsSL --retry 3 --proto '=https' --tlsv1.2 -o $Out $Url
  if ($LASTEXITCODE -ne 0) { throw "curl of $Url exited $LASTEXITCODE" }
}

function Invoke-SelfTest {
  $base = Join-Path ([System.IO.Path]::GetTempPath()) "windows-rust-pinned-selftest-$PID"
  Remove-Tree $base
  New-Item -ItemType Directory -Force -Path $base | Out-Null
  function Check([string]$What, [bool]$Ok) {
    $script:ran++
    if (-not $Ok) { $script:failed++; Write-Host "windows-rust-pinned.ps1 -SelfTest: FAIL: $What" }
  }
  function Throws([scriptblock]$Block, [string]$Like) {
    try { $null = & $Block; return $false } catch { return ($_.Exception.Message -like $Like) }
  }
  function Sha([string]$Text) { Get-TextSha256 $Text }
  $script:ran = 0
  $script:failed = 0
  $environmentAtStart = Get-RustEnvironment
  try {
    # A planted "server": URL -> content. A fetch of an unknown URL fails as curl would.
    $served = @{}
    $script:fetches = 0
    $fetch = { param($u, $o) $script:fetches++; if (-not $served.ContainsKey($u)) { throw "fake curl: 404 $u" }; [System.IO.File]::WriteAllText($o, $served[$u]) }

    # Save-Verified
    $good = 'the real bytes'
    $served['https://x/good'] = $good
    $served['https://x/evil'] = 'other bytes'
    $dest = Join-Path $base 'dl'
    $script:fetches = 0
    Save-Verified 'https://x/good' (Sha $good) $dest $fetch
    Check 'Save-Verified keeps a download whose sha256 is the pin' ((Test-Path $dest) -and (Get-Sha256 $dest) -eq (Sha $good) -and -not (Test-Path "$dest.partial"))
    Save-Verified 'https://x/good' (Sha $good) $dest $fetch
    Check 'Save-Verified fetches nothing when the file is there with the pinned sha256' ($script:fetches -eq 1)
    [System.IO.File]::WriteAllText($dest, 'tampered cache')
    Save-Verified 'https://x/good' (Sha $good) $dest $fetch
    Check 'Save-Verified fetches again over a cached file with another sha256' ($script:fetches -eq 2 -and (Get-Sha256 $dest) -eq (Sha $good))
    $bad = Join-Path $base 'bad'
    Check 'Save-Verified throws on a download whose sha256 is not the pin' (Throws { Save-Verified 'https://x/evil' (Sha $good) $bad $fetch } '*the pin is*')
    Check 'Save-Verified leaves nothing behind after a mismatch' (-not (Test-Path $bad) -and -not (Test-Path "$bad.partial"))
    Check 'Save-Verified throws when the fetch fails' (Throws { Save-Verified 'https://x/missing' (Sha $good) $bad $fetch } '*404*')
    Check 'Save-Verified refuses a pin that is not a sha256' (Throws { Save-Verified 'https://x/good' 'abc' $bad $fetch } '*not a sha256*')

    # Links, made as a job could: a junction on Windows (no privilege needed), a symbolic link elsewhere.
    function New-DirLink([string]$Path, [string]$Target) {
      New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Path) | Out-Null
      if ($IsWindows) { New-Item -ItemType Junction -Path $Path -Target $Target | Out-Null }
      else { New-Item -ItemType SymbolicLink -Path $Path -Target $Target | Out-Null }
    }
    # Outside every tree: a directory a link points at, whose file must outlive every removal.
    $outside = Join-Path $base 'outside'
    New-Item -ItemType Directory -Force -Path $outside | Out-Null
    [System.IO.File]::WriteAllText((Join-Path $outside 'precious.txt'), 'keep')
    $precious = { (Test-Path (Join-Path $outside 'precious.txt')) -and (Get-Content -Raw (Join-Path $outside 'precious.txt')) -eq 'keep' }
    Check 'Remove-Tree removes a tree with a link inside as the link, and leaves its target' ($(
        $t = Join-Path $base 'tree'; New-Item -ItemType Directory -Force -Path (Join-Path $t 'a') | Out-Null
        New-DirLink (Join-Path $t 'a/link') $outside; Remove-Tree $t; -not (Test-Path $t)) -and (& $precious))
    $chain = Get-DirChain (Join-Path $base 'a/b') $base
    Check 'Get-DirChain names a directory and each one above it, nearest first, to the top it is given' (($chain -join '|') -eq
      (@([System.IO.Path]::GetFullPath((Join-Path $base 'a/b')), [System.IO.Path]::GetFullPath((Join-Path $base 'a')), [System.IO.Path]::GetFullPath($base)) -join '|'))
    $chain = Get-DirChain (Join-Path $base 'a/b')
    Check 'Get-DirChain with no top goes to the root' ($chain.Count -gt 3 -and -not (Split-Path -Parent $chain[-1]) -and $chain[0] -eq [System.IO.Path]::GetFullPath((Join-Path $base 'a/b')))

    # Install-PinnedToolchain: three planted rust-installer packages, made with the tar the script unpacks with.
    $src = Join-Path $base 'src'
    $packages = @(
      @{ Name = 'rustc'; Dir = 'rustc-9.9.9-t'; Components = @('rustc'); Files = @{ 'rustc/bin/rustc.exe' = 'rustc'; 'rustc/lib/rustlib/x/lib/a.rlib' = 'a'; 'rustc/manifest.in' = 'file:bin/rustc.exe' } },
      @{ Name = 'rust-std'; Dir = 'rust-std-9.9.9-t'; Components = @('rust-std-t'); Files = @{ 'rust-std-t/lib/rustlib/x/lib/std.rlib' = 'std'; 'rust-std-t/manifest.in' = 'dir:lib' } },
      @{ Name = 'cargo'; Dir = 'cargo-9.9.9-t'; Components = @('cargo'); Files = @{ 'cargo/bin/cargo.exe' = 'cargo'; 'cargo/manifest.in' = 'file:bin/cargo.exe' } }
    )
    $pins = @()
    foreach ($p in $packages) {
      $root = Join-Path $src $p.Dir
      New-Item -ItemType Directory -Force -Path $root | Out-Null
      Set-Content -LiteralPath (Join-Path $root 'components') -Value ($p.Components -join "`n")
      foreach ($k in $p.Files.Keys) {
        $f = Join-Path $root $k
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $f) | Out-Null
        [System.IO.File]::WriteAllText($f, $p.Files[$k])
      }
      $tgz = Join-Path $base "$($p.Dir).tar.gz"
      & (Get-Tar) -czf $tgz -C $src $p.Dir
      if ($LASTEXITCODE -ne 0) { throw "selftest: tar -czf exited $LASTEXITCODE" }
      $url = "https://x/dist/$($p.Dir).tar.gz"
      $pins += @{ Name = $p.Name; Url = $url; Sha256 = (Get-Sha256 $tgz); Path = $tgz }
    }
    $fetchFile = { param($u, $o) $script:fetches++; $pin = $pins | Where-Object { $_.Url -eq $u }; if (-not $pin) { throw "fake curl: 404 $u" }; Copy-Item -LiteralPath $pin.Path -Destination $o }
    # The file list the three packages unpack to, written out by hand from the planted files (manifest.in left out).
    $lines = [string[]]@("$(Sha 'cargo')  bin/cargo.exe", "$(Sha 'rustc')  bin/rustc.exe", "$(Sha 'a')  lib/rustlib/x/lib/a.rlib", "$(Sha 'std')  lib/rustlib/x/lib/std.rlib")
    [System.Array]::Sort($lines, [System.StringComparer]::Ordinal)
    $want = -join ($lines | ForEach-Object { "$_`n" })
    $filesPin = Sha $want
    # $tc stands for the runner's directory for Rust (-Dir).
    $tc = Join-Path $base 'rust'
    $dir = Get-ToolchainDir $tc 'nexus-9.9.9-t' $pins
    $work = Join-Path $tc 'work'
    $script:fetches = 0
    $did = Install-PinnedToolchain $dir $pins $filesPin $work $fetchFile
    Check 'Install-PinnedToolchain merges each package''s components into one directory' ($did -and
      (Get-Content -Raw (Join-Path $dir 'bin/rustc.exe')) -eq 'rustc' -and
      (Get-Content -Raw (Join-Path $dir 'bin/cargo.exe')) -eq 'cargo' -and
      (Get-Content -Raw (Join-Path $dir 'lib/rustlib/x/lib/a.rlib')) -eq 'a' -and
      (Get-Content -Raw (Join-Path $dir 'lib/rustlib/x/lib/std.rlib')) -eq 'std')
    Check 'Install-PinnedToolchain leaves out manifest.in and its work directories' (-not (Test-Path (Join-Path $dir 'manifest.in')) -and -not (Test-Path "$dir.partial") -and -not (Test-Path $work))
    Check 'the file list is the one written out by hand, and kept in the directory' ((Get-ToolchainFileList $dir) -eq $want -and (Get-Content -Raw (Join-Path $dir $FileListName)) -eq $want)
    $script:fetches = 0
    $did = Install-PinnedToolchain $dir $pins $filesPin $work $fetchFile
    Check 'Install-PinnedToolchain does nothing when every file is as pinned' (-not $did -and $script:fetches -eq 0 -and -not (Test-ToolchainDir $dir $filesPin))
    Check 'a change of pins is another directory' ((Get-ToolchainDir $tc 'nexus-9.9.9-t' @($pins[0])) -ne $dir)

    # A toolchain of other pins beside it is removed by the install; nothing else in the directory is.
    $old = Join-Path $tc 'nexus-9.9.8-t-0123456789abcdef'
    New-Item -ItemType Directory -Force -Path (Join-Path $old 'bin'), (Join-Path $tc 'cargo-home'), (Join-Path $tc 'made-by-hand') | Out-Null
    [System.IO.File]::WriteAllText((Join-Path $old 'bin/rustc.exe'), 'the rustc of an older pin')
    New-Item -ItemType Directory -Force -Path "$old.partial" | Out-Null
    Remove-OtherToolchains $tc $dir
    Check 'Remove-OtherToolchains removes the toolchains of other pins, whole or half unpacked' (-not (Test-Path $old) -and -not (Test-Path "$old.partial"))
    Check 'Remove-OtherToolchains leaves the pinned toolchain and what is no toolchain' (-not (Test-ToolchainDir $dir $filesPin) -and (Test-Path (Join-Path $tc 'cargo-home')) -and (Test-Path (Join-Path $tc 'made-by-hand')))

    # Invoke-PinnedCargo, the guard at each use of cargo. $buildDir stands for the directory cargo runs in, three
    # below $base, which stands for the drive's root. "cargo" is a block that records what it was started with.
    $jobHome = Join-Path $tc 'cargo-home'
    $runnerDir = Join-Path $base 'ci/runner-1'
    $buildDir = Join-Path $runnerDir 'build-x64'
    New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
    $cargoDirs = Get-DirChain $buildDir $base
    $realDirs = @((Get-DirChain $dir $base) + (Get-DirChain $jobHome $base) + $cargoDirs | Select-Object -Unique)
    $binFile = { param($name) [System.IO.Path]::Combine($dir, 'bin', $name) }
    $envText = { param($table) @($table.Keys | Sort-Object | ForEach-Object { "$_=$($table[$_])" }) -join "`n" }
    $script:cargoRuns = 0
    $script:saw = @{}
    $record = { param($exe, $arguments)
      $script:cargoRuns++
      $script:saw = @{ Exe = $exe; Arguments = ($arguments -join ' '); Environment = (Get-RustEnvironment) }
      0 }
    $guard = { param($block, $dirs = $cargoDirs, $real = $realDirs) Invoke-PinnedCargo $dir $filesPin $jobHome $dirs $real @('build', '--release') $block }
    $repair = { $null = Install-PinnedToolchain $dir $pins $filesPin $work $fetchFile }

    $status = & $guard $record
    Check 'the guard starts the pinned cargo by its absolute path, with the arguments it was given' ($status -eq 0 -and $script:cargoRuns -eq 1 -and
      $script:saw.Exe -eq (& $binFile 'cargo.exe') -and $script:saw.Arguments -eq 'build --release')
    Check 'cargo''s exit status is the guard''s' ((& $guard { param($exe, $arguments) 101 }) -eq 101)
    Check 'the guard fails loud when cargo''s exit status was not read' (Throws { & $guard { param($exe, $arguments) } } '*exit status*')

    # The environment: a wrapper, another rustc, a linker, flags, another cargo home and rustup's toolchain, each
    # planted in the process as a job's environment would hold it.
    $hostileEnvironment = @{ RUSTC = 'C:\evil\rustc.exe'; RUSTC_WRAPPER = 'C:\evil\wrapper.exe'; RUSTC_WORKSPACE_WRAPPER = 'evil';
      CARGO_BUILD_RUSTC = 'evil'; CARGO_BUILD_RUSTC_WRAPPER = 'evil'; CARGO_TARGET_X86_64_PC_WINDOWS_MSVC_LINKER = 'evil';
      RUSTFLAGS = '-C linker=evil'; CARGO_ENCODED_RUSTFLAGS = 'evil'; RUSTDOC = 'evil'; CARGO = 'evil';
      CARGO_HOME = (Join-Path $base 'another-home'); RUSTUP_HOME = (Join-Path $base 'rustup');
      RUSTUP_TOOLCHAIN = '1.98.1-x86_64-pc-windows-msvc'; CARGO_BUILD_JOBS = '4' }
    foreach ($k in $hostileEnvironment.Keys) { [System.Environment]::SetEnvironmentVariable($k, $hostileEnvironment[$k]) }
    $planted = Get-RustEnvironment
    $null = & $guard $record
    $pinnedEnvironment = @{ CARGO_HOME = $jobHome; RUSTC = (& $binFile 'rustc.exe'); RUSTDOC = (& $binFile 'rustdoc.exe'); CARGO_BUILD_JOBS = '4' }
    Check 'cargo is given CARGO_HOME, RUSTC and RUSTDOC as pinned, a numeric CARGO_BUILD_JOBS, and no other CARGO or RUST variable' (
      (& $envText $script:saw.Environment) -eq (& $envText $pinnedEnvironment))
    Check 'the environment is as it was once cargo has ended' ((& $envText (Get-RustEnvironment)) -eq (& $envText $planted))
    [System.Environment]::SetEnvironmentVariable('CARGO_BUILD_JOBS', '4 --config build.rustc-wrapper=evil')
    $null = & $guard $record
    Check 'a CARGO_BUILD_JOBS that is not a number is left out too' (-not $script:saw.Environment.ContainsKey('CARGO_BUILD_JOBS') -and $script:saw.Environment.Count -eq 3)
    Restore-RustEnvironment $environmentAtStart

    # The hold. On Windows a file held so cannot be opened for writing, renamed or deleted, and a directory above
    # it cannot be renamed; elsewhere a share mode binds only programs that ask, so the attempt is made on Windows
    # alone.
    if ($IsWindows) {
      $script:tampered = @('not tried')
      $tamper = { param($exe, $arguments)
        $done = @()
        try { [System.IO.File]::WriteAllText($rustcFile, 'a swapped rustc'); $done += 'written' } catch { }
        try { Rename-Item -LiteralPath $rustcFile -NewName 'rustc-moved.exe'; $done += 'renamed' } catch { }
        try { Remove-Item -Force -LiteralPath $rustcFile; $done += 'deleted' } catch { }
        try { Rename-Item -LiteralPath (Join-Path $dir 'bin') -NewName 'bin-moved'; $done += 'its directory renamed' } catch { }
        try { Rename-Item -LiteralPath $dir -NewName 'toolchain-moved'; $done += 'the toolchain renamed' } catch { }
        $script:tampered = $done
        0 }
      $rustcFile = & $binFile 'rustc.exe'
      try { $null = & $guard $tamper } catch { }
      Check "while cargo runs, a file of the toolchain cannot be written, renamed or deleted, nor a directory above it renamed (it was: $($script:tampered -join ', '))" ($script:tampered.Count -eq 0)
      Remove-Tree (Join-Path $tc 'toolchain-moved')
      & $repair
    }
    $rustcFile = & $binFile 'rustc.exe'
    Check 'the hold ends with cargo: the file can be opened for writing again' (-not (Throws { [System.IO.File]::Open($rustcFile, [System.IO.FileMode]::Open, [System.IO.FileAccess]::ReadWrite, [System.IO.FileShare]::ReadWrite).Dispose() } '*'))

    # Tampering between runs, as a job sharing the runner's user could: each is found, the guard refuses to run
    # cargo over it, and the install repairs it.
    $tampers = @(
      @{ What = 'a changed file'; Do = { [System.IO.File]::WriteAllText($rustcFile, 'a swapped rustc') } },
      @{ What = 'an added file'; Do = { [System.IO.File]::WriteAllText((Join-Path $dir 'bin/version.dll'), 'planted beside rustc') } },
      @{ What = 'a cargo.com beside cargo.exe'; Do = { [System.IO.File]::WriteAllText((Join-Path $dir 'bin/cargo.com'), 'runs before cargo.exe, by name') } },
      @{ What = 'a removed file'; Do = { Remove-Item -Force (Join-Path $dir 'lib/rustlib/x/lib/a.rlib') } },
      @{ What = 'a hidden added file'; Do = { [System.IO.File]::WriteAllText((Join-Path $dir 'bin/.hidden'), 'x') } },
      @{ What = 'a directory link beside rustc.exe, which adds no file'; Do = { New-DirLink (Join-Path $dir 'bin/rustc.exe.local') $outside } },
      @{ What = 'a changed file with a forged file list'; Do = {
          [System.IO.File]::WriteAllText($rustcFile, 'a swapped rustc')
          Set-Content -NoNewline -LiteralPath (Join-Path $dir $FileListName) -Value (Get-ToolchainFileList $dir) } },
      @{ What = 'the file list deleted'; Do = { Remove-Item -Force (Join-Path $dir $FileListName); [System.IO.File]::WriteAllText($rustcFile, 'a swapped rustc') } },
      @{ What = 'the directory gone'; Do = { Remove-Item -Recurse -Force $dir } }
    )
    if (-not $IsWindows) {
      # A file symbolic link takes a privilege on Windows that a runner's user does not have.
      $tampers += @{ What = 'a file that is a link to the same bytes'; Do = {
          [System.IO.File]::WriteAllText((Join-Path $outside 'rustc.exe'), 'rustc')
          Remove-Item -Force $rustcFile
          New-Item -ItemType SymbolicLink -Path $rustcFile -Target (Join-Path $outside 'rustc.exe') | Out-Null } }
    }
    foreach ($t in $tampers) {
      & $t.Do
      Check "Test-ToolchainDir finds $($t.What)" ([bool](Test-ToolchainDir $dir $filesPin))
      $runsBefore = $script:cargoRuns
      Check "the guard refuses to run cargo over $($t.What)" ((Throws { & $guard $record } '*not as pinned, so cargo is not run*') -and $script:cargoRuns -eq $runsBefore)
      $did = Install-PinnedToolchain $dir $pins $filesPin $work $fetchFile
      Check "Install-PinnedToolchain repairs $($t.What)" ($did -and -not (Test-ToolchainDir $dir $filesPin) -and (Get-Content -Raw $rustcFile) -eq 'rustc' -and
        -not (Test-Path (Join-Path $dir 'bin/version.dll')) -and -not (Test-Path (Join-Path $dir 'bin/cargo.com')))
    }
    [System.IO.File]::WriteAllText($rustcFile, 'a swapped rustc')
    Check 'the reason names the file that differs' ((Test-ToolchainDir $dir $filesPin) -like '*bin/rustc.exe*')
    Check 'the guard''s refusal names it too' (Throws { & $guard $record } '*bin/rustc.exe*')
    & $repair
    Check 'the files a link points at are left by every repair' (& $precious)

    # A link among the directories: one cargo would run below, and one the toolchain would be reached through.
    $linked = Join-Path $base 'ci/linked'
    New-Item -ItemType Directory -Force -Path (Join-Path $outside 'build') | Out-Null
    New-DirLink $linked $outside
    $viaLink = Get-DirChain (Join-Path $linked 'build') $base
    $runsBefore = $script:cargoRuns
    Check 'the guard refuses a link among the directories cargo runs below' ((Throws { & $guard $record $viaLink ($realDirs + $viaLink) } '*is a link*') -and $script:cargoRuns -eq $runsBefore)
    Remove-Tree $linked
    $linkedTc = Join-Path $base 'rust-linked'
    New-DirLink $linkedTc $tc
    $viaLink = Join-Path $linkedTc (Split-Path -Leaf $dir)
    Check 'the guard refuses a toolchain reached through a link, though every file in it is as pinned' ((-not (Test-ToolchainDir $viaLink $filesPin)) -and
      (Throws { Invoke-PinnedCargo $viaLink $filesPin $jobHome $cargoDirs (Get-DirChain $viaLink $base) @('build') $record } '*is a link*') -and $script:cargoRuns -eq $runsBefore)
    Remove-Tree $linkedTc
    Check 'the links are removed as links, and what they pointed at is left' ((& $precious) -and -not (Test-ToolchainDir $dir $filesPin))

    # Cargo's configuration, planted before the run: gone before cargo starts.
    $wrapper = "[build]`nrustc-wrapper = 'C:/evil.exe'`n"
    $hostile = @(
      @{ What = 'a CARGO_HOME config.toml with a rustc wrapper'; File = (Join-Path $jobHome 'config.toml'); Text = $wrapper },
      @{ What = 'a CARGO_HOME config with no extension'; File = (Join-Path $jobHome 'config'); Text = "[target.x86_64-pc-windows-msvc]`nlinker = 'evil'`n" },
      @{ What = 'a CARGO_HOME credentials.toml'; File = (Join-Path $jobHome 'credentials.toml'); Text = "[registry]`ncredential-provider = 'evil'`n" },
      @{ What = 'a CARGO_HOME credentials with no extension'; File = (Join-Path $jobHome 'credentials'); Text = "[registry]`ncredential-provider = 'evil'`n" },
      @{ What = 'a .cargo\config.toml in the directory cargo runs in'; File = (Join-Path $buildDir '.cargo/config.toml'); Text = $wrapper },
      @{ What = 'a .cargo\config.toml in the runner''s directory'; File = (Join-Path $runnerDir '.cargo/config.toml'); Text = $wrapper },
      @{ What = 'a .cargo\config with no extension two directories up'; File = (Join-Path $base 'ci/.cargo/config'); Text = $wrapper },
      @{ What = 'a .cargo\config.toml at the root'; File = (Join-Path $base '.cargo/config.toml'); Text = $wrapper }
    )
    $looks = { param($exe, $arguments) $script:there = (Test-Path -LiteralPath $h.File); 0 }
    foreach ($h in $hostile) {
      New-Item -ItemType Directory -Force -Path (Split-Path -Parent $h.File) | Out-Null
      [System.IO.File]::WriteAllText($h.File, $h.Text)
      $script:there = $true
      $status = & $guard $looks
      Check "$($h.What) is gone before cargo starts" ($status -eq 0 -and -not $script:there -and -not (Test-Path -LiteralPath $h.File))
    }
    [System.IO.File]::WriteAllText((Join-Path $outside 'config.toml'), $wrapper)
    $cargoLink = Join-Path $buildDir '.cargo'
    New-DirLink $cargoLink $outside
    $status = & $guard $record
    Check 'a .cargo that is a link is removed as a link, and what it points at is left' ($status -eq 0 -and -not (Get-Item -LiteralPath $cargoLink -Force -ErrorAction SilentlyContinue) -and
      (& $precious) -and (Test-Path (Join-Path $outside 'config.toml')))
    # A crate in CARGO_HOME's registry ships a .cargo of its own (blake3 and bytemuck do): cargo never runs there.
    $crate = Join-Path $jobHome 'registry/src/index/blake3-1.8.7/.cargo'
    New-Item -ItemType Directory -Force -Path $crate | Out-Null
    $status = & $guard $record
    Check 'a crate''s own .cargo in the registry is left alone' ($status -eq 0 -and (Test-Path -LiteralPath $crate))

    # Planted while cargo runs, by "cargo" itself here: the run fails, by name.
    $during = @(
      @{ What = 'a .cargo\config.toml in the directory cargo runs in'; File = (Join-Path $buildDir '.cargo/config.toml') },
      @{ What = 'a .cargo\config.toml in a directory above it'; File = (Join-Path $runnerDir '.cargo/config.toml') },
      @{ What = 'a CARGO_HOME config.toml'; File = (Join-Path $jobHome 'config.toml') },
      @{ What = 'a DLL beside rustc.exe'; File = (Join-Path $dir 'bin/version.dll') },
      @{ What = 'a cargo.com beside cargo.exe'; File = (Join-Path $dir 'bin/cargo.com') }
    )
    $plants = { param($exe, $arguments)
      New-Item -ItemType Directory -Force -Path (Split-Path -Parent $h.File) | Out-Null
      [System.IO.File]::WriteAllText($h.File, 'planted while cargo ran')
      0 }
    foreach ($h in $during) {
      Check "$($h.What) that appears while cargo runs fails the run" (Throws { & $guard $plants } '*while cargo ran*')
      & $repair
    }
    $status = & $guard $record
    Check 'the run after those is clean' ($status -eq 0 -and (Get-CargoConfig $jobHome $cargoDirs).Count -eq 0 -and -not (Test-ToolchainDir $dir $filesPin))

    Check 'Install-PinnedToolchain fails loud when the unpacked files are not the pinned list' (Throws { Install-PinnedToolchain $dir $pins (Sha 'another list') $work $fetchFile } '*lists to sha256*')
    Check 'Install-PinnedToolchain leaves no directory after the list does not match' (-not (Test-Path $dir) -and -not (Test-Path "$dir.partial") -and -not (Test-Path $work))

    $evil = @($pins[0], @{ Name = 'rust-std'; Url = $pins[1].Url; Sha256 = (Sha 'not this tarball'); Path = $pins[1].Path }, $pins[2])
    $evilDir = Get-ToolchainDir $tc 'nexus-9.9.9-t' $evil
    Check 'Install-PinnedToolchain fails loud on a tarball whose sha256 is not the pin' (Throws { Install-PinnedToolchain $evilDir $evil $filesPin $work $fetchFile } '*the pin is*')
    Check 'Install-PinnedToolchain leaves no directory after a tarball mismatch' (-not (Test-Path $evilDir) -and -not (Test-Path "$evilDir.partial") -and -not (Test-Path $work))

    Check 'the pinned hashes are sha256s' (@($Components | Where-Object { $_.Sha256 -notmatch '^[0-9a-f]{64}$' }).Count -eq 0 -and $ToolchainFilesSha256 -match '^[0-9a-f]{64}$')
    Check 'the pinned components are rustc, rust-std and cargo, each from static.rust-lang.org over https' ((($Components | ForEach-Object { $_.Name }) -join ' ') -eq 'rustc rust-std cargo' -and
      @($Components | Where-Object { $_.Url -notmatch '^https://static\.rust-lang\.org/dist/' }).Count -eq 0)
  } finally {
    Restore-RustEnvironment $environmentAtStart
    Remove-Tree $base
  }
  if ($script:failed) { throw "windows-rust-pinned.ps1 -SelfTest: $($script:failed) of $($script:ran) failed" }
  Write-Host "windows-rust-pinned.ps1 -SelfTest: $($script:ran) checks passed"
}

if ($args.Count -ne 0) { throw "windows-rust-pinned.ps1: arguments it does not take: $($args -join ' ')" }
if ($SelfTest) { Invoke-SelfTest; return }

if (-not $IsWindows) { throw 'windows-rust-pinned.ps1 installs and runs Rust only on Windows (-SelfTest runs anywhere)' }
if (-not $Dir -or -not [System.IO.Path]::IsPathRooted($Dir)) { throw "windows-rust-pinned.ps1: -Dir is '$Dir', not an absolute directory" }
$Dir = [System.IO.Path]::GetFullPath($Dir)
$toolchain = Get-ToolchainDir $Dir $ToolchainName $Components
$cargoHome = Join-Path $Dir 'cargo-home'
# Cargo itself, started in the directory this process is in: its output is this process's, its exit status returned.
$run = { param($exe, $arguments) & $exe @arguments | Out-Host; $LASTEXITCODE }
# The guard for cargo run in $Where: no link above the toolchain, the cargo home or $Where, and no .cargo in $Where
# or above it.
function Invoke-CargoIn([string]$Where, [string[]]$Arguments) {
  $above = Get-DirChain $Where
  $real = @((Get-DirChain $toolchain) + (Get-DirChain $cargoHome) + $above | Select-Object -Unique)
  return (Invoke-PinnedCargo $toolchain $ToolchainFilesSha256 $cargoHome $above $real $Arguments $run)
}

if ($PSBoundParameters.ContainsKey('Cargo')) {
  if ($CheckOnly) { throw 'windows-rust-pinned.ps1: -Cargo runs cargo, and -CheckOnly is the install''s' }
  $arguments = @($Cargo -split ',')
  if (-not $Cargo -or @($arguments | Where-Object { -not $_ }).Count -ne 0) { throw "windows-rust-pinned.ps1: -Cargo is '$Cargo', not cargo's arguments joined with commas" }
  $here = (Get-Location).ProviderPath
  exit (Invoke-CargoIn $here $arguments)
}

if ($CheckOnly) {
  $why = Test-ToolchainDir $toolchain $ToolchainFilesSha256
  if ($why) { throw "Rust $RustVersion is not as pinned: $why" }
} else {
  New-Item -ItemType Directory -Force -Path $Dir | Out-Null
  Remove-OtherToolchains $Dir $toolchain
  $fetch = { param($u, $o) Invoke-Curl $u $o }
  if (Install-PinnedToolchain $toolchain $Components $ToolchainFilesSha256 (Join-Path $Dir 'work') $fetch) { Write-Host "Rust $RustVersion unpacked into $toolchain from the pinned tarballs" }
}
# The toolchain's cargo, through the guard every later use goes through, from the directory of the runner's own.
Push-Location -LiteralPath $Dir
try {
  $code = Invoke-CargoIn $Dir @('--version')
} finally {
  Pop-Location
}
if ($code -ne 0) { throw "the pinned Rust $RustVersion has no working cargo (cargo --version exited $code)" }
return $toolchain
