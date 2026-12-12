# Rust on a fleet Windows runner (captain), every byte checked against a sha256 pinned in this file: rustup itself, and
# the Rust toolchain the windows-build action, .github/windows-rust.ps1 (v2's Rust layers) and the nightly's
# windows-from-source job build with. Shared by the
# machine's runners in D:\nexus-ci: rustup in D:\nexus-ci\cargo and D:\nexus-ci\rustup, the toolchain in
# D:\nexus-ci\rust\<name>-<pins>.
#
# Before this, `rustup toolchain install 1.98.1` took whatever channel manifest static.rust-lang.org served, and
# rustup-init came from the moving dist/ URL under the sha256 served beside it: a sha256 from the same host proves only
# that the download was whole. Now nothing fetched is trusted until its sha256 equals one written here.
#
# rustup     rustup-init $RustupVersion from its release's own URL, checked against $RustupInitSha256. rustup-init
#            installs itself as cargo\bin\rustup.exe and hard-links every proxy (cargo.exe, rustc.exe, ...) to it, so
#            each is byte-for-byte rustup-init. Each run checks cargo\bin as a set: exactly rustup.exe and its 13
#            proxies, each hashing to the pin, and nothing else (Windows runs a cargo.com or cargo.bat before
#            cargo.exe). Anything else (captain's first rustup came from the old unpinned path) and bin is emptied and
#            rustup installed again from the checked installer; bin must then be exact, or the job fails.
# config     Files that would make cargo or rustup run something else are pinned as absent. Cargo reads
#            .cargo\config(.toml) from the directory it runs in and every one above it, and it runs deep inside the
#            kept build directories (a Rust layer's binary directory, Prax's checkout, _deps), so all of D:\nexus-ci is
#            walked on every run (directory names only, never following a link; CARGO_HOME, RUSTUP_HOME and the
#            pinned toolchains left out) and must hold no .cargo and no link: 69,277 directories (six runners' trees
#            as large as captain's biggest) in 2.0 s on a fleet bench. Also absent: CARGO_HOME's config, config.toml,
#            credentials and credentials.toml, and a .cargo in any directory above D:\nexus-ci or above the job's
#            checkout. rustup's settings.toml may hold only what rustup writes, with no override. The install removes
#            what is there (a link as the link itself, never what it points at); -CheckOnly fails loud.
#
# Why components rather than a pinned channel manifest handed to rustup: rustup fetches the manifest itself, and the
# only ways to make it install from a checked copy are a file:// mirror of static.rust-lang.org (which must hold
# every tarball rustup picks, by URL rewriting inside rustup) or trusting the copy rustup stores afterwards (which it
# re-serialises, so it never hashes to the published one). Pinning the three tarballs needs neither: this script
# checks every byte that runs, and rustup's part is only `toolchain link`.
#
# Where the pins came from (2026-12-12), and how to move them to another release:
#   channel-rust-1.98.1.toml  https://static.rust-lang.org/dist/channel-rust-1.98.1.toml, sha256 $ChannelManifestSha256,
#                             equal to https://static.rust-lang.org/dist/channel-rust-1.98.1.toml.sha256, and its
#                             signature (channel-rust-1.98.1.toml.asc) good from the Rust release key
#                             108F 6620 5EAE B0AA A8DD 5E1C 85AB 96E6 FA1B E5FE. Each component's sha256 below is the
#                             manifest's [pkg.<name>.target.x86_64-pc-windows-msvc] hash, for its url (.tar.gz), and
#                             equals the .sha256 published beside the tarball; the downloaded tarballs hashed to them.
#   rustup-init 1.29.3        https://static.rust-lang.org/rustup/archive/1.29.3/x86_64-pc-windows-msvc/rustup-init.exe.sha256
#                             (1.29.3 is https://static.rust-lang.org/rustup/release-stable.toml's version that day).
#
# Usage:  $toolchain = & ./.github/windows-rust-pinned.ps1 -Root D:\nexus-ci -Runner <name>   (the toolchain's name)
#         $toolchain = & ./.github/windows-rust-pinned.ps1 -Root D:\nexus-ci -Runner <name> -CheckOnly
#                  (a per-commit job: nothing downloaded or installed; anything not as pinned throws, by name)
#         & ./.github/windows-rust-pinned.ps1 -SelfTest   (planted files and hashes, no network; any OS with pwsh)
[CmdletBinding(DefaultParameterSetName = 'Install')]
param(
  [Parameter(Mandatory = $true, ParameterSetName = 'Install')][string]$Root,
  [Parameter(Mandatory = $true, ParameterSetName = 'Install')][string]$Runner,
  [Parameter(ParameterSetName = 'Install')][switch]$CheckOnly,
  [Parameter(Mandatory = $true, ParameterSetName = 'SelfTest')][switch]$SelfTest
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$RustupVersion = '1.29.3'
$RustupInitUrl = "https://static.rust-lang.org/rustup/archive/$RustupVersion/x86_64-pc-windows-msvc/rustup-init.exe"
$RustupInitSha256 = '38027d51d69a5d05493627a0634dbea52d6cd793c8f072d2373d3f4163eec7db'
$ChannelManifestSha256 = 'a7c8774a5fd8441c997d94c029776cbc5eb111e9d72ab5d256fa69866644347e'
$RustVersion = '1.98.1'
$Target = 'x86_64-pc-windows-msvc'
$ToolchainName = "nexus-$RustVersion-$Target"
# The sha256 of the file list (Get-ToolchainFileList) of the directory these components unpack to: worked out by
# unpacking the checked tarballs with this script (2026-12-12), and equal to the same list of rustup's own install of
# 1.98.1 on captain, less rustup's bookkeeping files (made with sha256sum and LC_ALL=C sort in WSL). A change of $Components needs this worked out again: the install
# fails, naming the list's sha256, until it is.
$ToolchainFilesSha256 = '953de93fba03b81c9f7e681d43374538ecde8674aa4880960590f3b30fa138c7'
$Components = @(
  @{ Name = 'rustc'; Url = 'https://static.rust-lang.org/dist/2026-09-03/rustc-1.98.1-x86_64-pc-windows-msvc.tar.gz'; Sha256 = '526753d3501852ece15a7d06f8ab399b1b86ca81eb7be153802dfd9342f92986' },
  @{ Name = 'rust-std'; Url = 'https://static.rust-lang.org/dist/2026-09-03/rust-std-1.98.1-x86_64-pc-windows-msvc.tar.gz'; Sha256 = '76a8e6b6e59d54a50d7b431de4ea965fb572a6e53e89a3f7e5ee9231bdb9e0c7' },
  @{ Name = 'cargo'; Url = 'https://static.rust-lang.org/dist/2026-09-03/cargo-1.98.1-x86_64-pc-windows-msvc.tar.gz'; Sha256 = 'fb5117689ea7d96578cff842f62397737571d11276ee78f58546ace3fbd07a13' }
)
# The proxies rustup-init links to itself in cargo\bin (rustup's src/lib.rs TOOLS and DUPLICATE_TOOLS).
$RustupProxies = @('cargo', 'cargo-clippy', 'cargo-fmt', 'cargo-miri', 'clippy-driver', 'rls', 'rust-analyzer', 'rust-gdb',
  'rust-gdbgui', 'rust-lldb', 'rustc', 'rustdoc', 'rustfmt')

function Get-Sha256([string]$Path) { (Get-FileHash -Algorithm SHA256 -LiteralPath $Path).Hash.ToLower() }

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

# What in $CargoHome\bin is not the pinned rustup installation, which is exactly rustup.exe and its proxies, every one
# byte-for-byte rustup-init: a file that differs or is missing, and anything else at all there (Windows runs cargo.com
# or cargo.bat before cargo.exe from the same directory, so a file beside the proxies is as good as a swapped proxy).
function Get-RustupMismatches([string]$CargoHome, [string]$Sha256) {
  $bin = Join-Path $CargoHome 'bin'
  $bad = @()
  $expected = @(@('rustup') + $RustupProxies | ForEach-Object { "$_.exe" })
  if (Test-Path -LiteralPath $bin) {
    foreach ($entry in Get-ChildItem -LiteralPath $bin -Force) {
      if ($expected -notcontains $entry.Name -or $entry.PSIsContainer) { $bad += "$($entry.FullName) (not rustup's)" }
    }
  }
  foreach ($name in $expected) {
    $file = Join-Path $bin $name
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { if (-not (Test-Path -LiteralPath $file)) { $bad += "$file (missing)" }; continue }
    $got = Get-Sha256 $file
    if ($got -ne $Sha256) { $bad += "$file (sha256 $got)" }
  }
  return , $bad
}

# rustup.exe and its proxies as the pinned rustup-init, installed again when they are not: the installer fetched with
# Save-Verified, everything in $CargoHome\bin removed, and $RunInit run on the checked installer. Fails loud when the
# installer does not verify, when $RunInit fails, or when $CargoHome\bin is still not exactly the pinned installation.
# Returns $true when it installed.
function Assert-Rustup([string]$CargoHome, [string]$Sha256, [string]$Url, [string]$InitPath, [scriptblock]$Fetch,
  [scriptblock]$RunInit) {
  $bad = Get-RustupMismatches $CargoHome $Sha256
  if ($bad.Count -eq 0) { return $false }
  Write-Host "$CargoHome\bin is not exactly rustup-init $Sha256 and its proxies, so rustup is installed again from the pinned installer:"
  $bad | ForEach-Object { Write-Host "  $_" }
  Save-Verified $Url $Sha256 $InitPath $Fetch
  try {
    $bin = Join-Path $CargoHome 'bin'
    if (Test-Path -LiteralPath $bin) { Get-ChildItem -LiteralPath $bin -Force | ForEach-Object { Remove-Tree $_.FullName } }
    & $RunInit $InitPath | Out-Host
  } finally {
    Remove-Item -Force -LiteralPath $InitPath -ErrorAction SilentlyContinue
  }
  $still = Get-RustupMismatches $CargoHome $Sha256
  if ($still.Count -ne 0) { throw "rustup installed from the pinned installer still differs from it: $($still -join '; ')" }
  return $true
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

# Every entry named .cargo (cargo reads .cargo\config(.toml) from the directory it runs in and every one above it),
# and every link, in the trees under $Trees, $Skip left out: a bounded walk of directory names (no file is read or
# hashed) that never follows a link, as a link could make a directory below a tree have its parents elsewhere. Cargo
# runs deep inside the kept build directories (a Rust layer's binary directory, Prax's checkout, _deps), so nothing
# short of the whole tree will do. Returns the paths and how many directories were walked.
function Find-CargoDirsAndLinks([string[]]$Trees, [string[]]$Skip) {
  $options = [System.IO.EnumerationOptions]::new()
  $options.AttributesToSkip = 0
  $options.IgnoreInaccessible = $false
  $options.RecurseSubdirectories = $false
  $reparse = [System.IO.FileAttributes]::ReparsePoint
  $skipped = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
  foreach ($k in $Skip) { $null = $skipped.Add([System.IO.Path]::GetFullPath($k).TrimEnd('\', '/')) }
  $found = [System.Collections.Generic.List[string]]::new()
  $stack = [System.Collections.Generic.Stack[string]]::new()
  foreach ($t in $Trees) { if (Test-Path -LiteralPath $t -PathType Container) { $stack.Push([System.IO.Path]::GetFullPath($t)) } }
  $walked = 0
  while ($stack.Count) {
    $d = $stack.Pop()
    $walked++
    # Directories only (a link to a directory is listed as one, with the reparse-point attribute, on Windows and
    # elsewhere): only a directory can hold a config cargo reads or stand in for a parent.
    foreach ($e in [System.IO.DirectoryInfo]::new($d).EnumerateDirectories('*', $options)) {
      if ($e.Name -ieq '.cargo' -or ($e.Attributes -band $reparse)) { $found.Add($e.FullName); continue }
      if ($skipped.Count -eq 0 -or -not $skipped.Contains($e.FullName)) { $stack.Push($e.FullName) }
    }
  }
  return @{ Found = $found.ToArray(); Walked = $walked }
}

# Cargo configuration a job could plant to run code in a later one (a rustc wrapper, a linker, a runner, a credential
# provider): $CargoHome's config, config.toml, credentials and credentials.toml; a .cargo in any of $Ancestors (the
# directories above where cargo runs that are outside the trees); and any .cargo or link anywhere in $Trees, $Skip
# left out. The pin is that there are none: the ones there are returned.
function Get-CargoConfigFiles([string]$CargoHome, [string[]]$Ancestors, [string[]]$Trees, [string[]]$Skip) {
  $found = @()
  foreach ($name in 'config', 'config.toml', 'credentials', 'credentials.toml') {
    $f = Join-Path $CargoHome $name
    if (Test-Path -LiteralPath $f) { $found += $f }
  }
  foreach ($d in $Ancestors) {
    $f = Join-Path $d '.cargo'
    if (Get-Item -LiteralPath $f -Force -ErrorAction SilentlyContinue) { $found += $f }
  }
  $start = Get-Date
  $walk = Find-CargoDirsAndLinks $Trees $Skip
  $script:LastWalk = "walked $($walk.Walked) directories in $([math]::Round(((Get-Date) - $start).TotalSeconds, 2)) s"
  $found += $walk.Found
  return , @($found | Select-Object -Unique)
}

# '' when rustup's settings.toml in $RustupHome is absent or holds only what rustup itself writes (version, the default
# toolchain and host, the profile, the update switches, and an empty [overrides]), else why not. The jobs set
# RUSTUP_TOOLCHAIN, which outranks a default or an override, so this is defence in depth: an override, another table or
# key, or a line this does not read is refused.
function Test-RustupSettings([string]$RustupHome) {
  $file = Join-Path $RustupHome 'settings.toml'
  if (-not (Test-Path -LiteralPath $file)) { return '' }
  $keys = @('version', 'default_toolchain', 'default_host_triple', 'profile', 'auto_self_update', 'auto_install')
  $section = ''
  foreach ($line in Get-Content -LiteralPath $file) {
    $t = $line.Trim()
    if (-not $t -or $t.StartsWith('#')) { continue }
    if ($t -match '^\[([^\]]*)\]$') {
      $section = $Matches[1].Trim()
      if ($section -ne 'overrides') { return "$file has a table [$section]" }
      continue
    }
    if ($section) { return "$file has an override ($t)" }
    if ($t -notmatch '^([A-Za-z_]+)\s*=\s*"[A-Za-z0-9_.-]*"$') { return "$file has a line this does not read ($t)" }
    if ($keys -notcontains $Matches[1]) { return "$file sets $($Matches[1])" }
  }
  return ''
}

# The directories above where cargo runs that lie outside $Root (which is walked whole): $Root's own parents to the
# drive root, and the parents of the job's checkout.
function Get-CargoConfigDirs([string]$Root, [string]$Workspace) {
  $dirs = @()
  foreach ($start in @($Root, $Workspace)) {
    if (-not $start) { continue }
    $d = Split-Path -Parent ([System.IO.Path]::GetFullPath($start))
    while ($d) { $dirs += $d; $d = Split-Path -Parent $d }
  }
  return , @($dirs | Select-Object -Unique)
}

# The files above made as pinned: planted cargo configuration removed, and a settings.toml rustup would not write
# removed (rustup starts a new one), or with -CheckOnly a loud failure naming them.
function Assert-NoOverrides([string]$CargoHome, [string]$RustupHome, [string[]]$Ancestors, [string[]]$Trees,
  [string[]]$Skip, [switch]$CheckOnly) {
  $config = Get-CargoConfigFiles $CargoHome $Ancestors $Trees $Skip
  Write-Host "cargo configuration: $script:LastWalk"
  $settings = Test-RustupSettings $RustupHome
  if ($config.Count -eq 0 -and -not $settings) { return $false }
  $what = @($config | ForEach-Object { "cargo configuration $_" }) + @($settings | Where-Object { $_ })
  if ($CheckOnly) { throw "not as pinned: $($what -join '; ')" }
  Write-Host "removed, as not pinned: $($what -join '; ')"
  $config | ForEach-Object { Remove-Tree $_ }
  if ($settings) { Remove-Item -Force -LiteralPath (Join-Path $RustupHome 'settings.toml') }
  $config = Get-CargoConfigFiles $CargoHome $Ancestors $Trees $Skip
  if ($config.Count -ne 0 -or (Test-RustupSettings $RustupHome)) { throw "could not remove: $($config -join '; ')" }
  return $true
}

# The text the directory's name is hashed from: one line per component, its name, sha256 and URL.
function Get-PinsText([object[]]$Pins) { ($Pins | ForEach-Object { "$($_.Name) $($_.Sha256) $($_.Url)" }) -join "`n" }

function Get-TextSha256([string]$Text) {
  $bytes = [System.Text.Encoding]::UTF8.GetBytes($Text)
  [System.BitConverter]::ToString([System.Security.Cryptography.SHA256]::Create().ComputeHash($bytes)).Replace('-', '').ToLower()
}

# The toolchain's directory under $Base, named by a hash of the pins.
function Get-ToolchainDir([string]$Base, [string]$Name, [object[]]$Pins) {
  Join-Path $Base "$Name-$((Get-TextSha256 (Get-PinsText $Pins)).Substring(0, 16))"
}

$FileListName = '.nexus-files.sha256'

# Every file under $Dir (hidden ones too; the kept list itself left out) as "<sha256>  <path>" lines, the path
# relative with / separators, sorted ordinally, each ending in a newline. A directory link inside is not followed, so
# what it hides is missing from the list.
function Get-ToolchainFileList([string]$Dir) {
  $lines = [System.Collections.Generic.List[string]]::new()
  foreach ($f in Get-ChildItem -LiteralPath $Dir -Recurse -File -Force) {
    $relative = [System.IO.Path]::GetRelativePath($Dir, $f.FullName).Replace('\', '/')
    if ($relative -eq $FileListName) { continue }
    $lines.Add("$(Get-Sha256 $f.FullName)  $relative")
  }
  $sorted = $lines.ToArray()
  [System.Array]::Sort($sorted, [System.StringComparer]::Ordinal)
  -join ($sorted | ForEach-Object { "$_`n" })
}

# '' when $Dir's files are those of the pinned file list, else why not (with the files that differ from the list the
# directory keeps, when it keeps one).
function Test-ToolchainDir([string]$Dir, [string]$FilesSha256) {
  if (-not (Test-Path -LiteralPath $Dir -PathType Container)) { return "there is no $Dir" }
  $list = Get-ToolchainFileList $Dir
  $got = Get-TextSha256 $list
  if ($got -eq $FilesSha256) { return '' }
  $why = "the files in $Dir list to sha256 $got, and the pin is $FilesSha256"
  $kept = Join-Path $Dir $FileListName
  if (Test-Path -LiteralPath $kept) {
    $was = @((Get-Content -Raw -LiteralPath $kept) -split "`n" | Where-Object { $_ })
    $now = @($list -split "`n" | Where-Object { $_ })
    $diff = @(Compare-Object -ReferenceObject $was -DifferenceObject $now -ErrorAction SilentlyContinue | Select-Object -First 5 | ForEach-Object { "$(if ($_.SideIndicator -eq '=>') { 'now' } else { 'was' }) $($_.InputObject)" })
    if ($diff.Count) { $why += "; " + ($diff -join '; ') }
  }
  return $why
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

    # Assert-Rustup: a planted cargo home, a planted installer whose "install" copies itself to rustup.exe and the proxies.
    $initBytes = 'pinned rustup-init'
    $initSha = Sha $initBytes
    $served['https://x/rustup-init.exe'] = $initBytes
    $cargo = Join-Path $base 'cargo'
    $bin = Join-Path $cargo 'bin'
    $initPath = Join-Path $base 'rustup-init.exe'
    $script:inits = 0
    $runInit = { param($p) $script:inits++; New-Item -ItemType Directory -Force -Path $bin | Out-Null
      foreach ($n in @('rustup') + $RustupProxies) { Copy-Item -Force -LiteralPath $p -Destination (Join-Path $bin "$n.exe") } }
    function Plant([string]$Rustup, [hashtable]$Proxies) {
      Remove-Tree $bin
      New-Item -ItemType Directory -Force -Path $bin | Out-Null
      if ($Rustup) { [System.IO.File]::WriteAllText((Join-Path $bin 'rustup.exe'), $Rustup) }
      foreach ($k in $Proxies.Keys) { [System.IO.File]::WriteAllText((Join-Path $bin "$k.exe"), $Proxies[$k]) }
    }
    $installed = $true
    $full = @{}; foreach ($n in $RustupProxies) { $full[$n] = $initBytes }
    Plant $initBytes $full
    $script:inits = 0; $script:fetches = 0
    $installed = Assert-Rustup $cargo $initSha 'https://x/rustup-init.exe' $initPath $fetch $runInit
    Check 'Assert-Rustup leaves a rustup that matches the pin alone (no fetch, no install)' (-not $installed -and $script:inits -eq 0 -and $script:fetches -eq 0)

    Plant 'old unpinned rustup' @{ cargo = 'old unpinned rustup'; rustc = 'old unpinned rustup'; 'cargo-installed-tool' = 'x' }
    $script:inits = 0
    $installed = Assert-Rustup $cargo $initSha 'https://x/rustup-init.exe' $initPath $fetch $runInit
    Check 'Assert-Rustup installs again over a rustup.exe that differs' ($installed -and $script:inits -eq 1)
    Check 'Assert-Rustup ends with rustup.exe and every proxy at the pin' ((Get-RustupMismatches $cargo $initSha).Count -eq 0 -and (Get-Sha256 (Join-Path $bin 'cargo.exe')) -eq $initSha)
    Check 'Assert-Rustup removes files that are not rustup''s' (-not (Test-Path (Join-Path $bin 'cargo-installed-tool.exe')))
    Check 'Assert-Rustup removes the installer it ran' (-not (Test-Path $initPath))

    $swapped = $full.Clone(); $swapped['rustc'] = 'a swapped rustc proxy'
    Plant $initBytes $swapped
    $script:inits = 0
    $installed = Assert-Rustup $cargo $initSha 'https://x/rustup-init.exe' $initPath $fetch $runInit
    Check 'Assert-Rustup installs again when only a proxy differs' ($installed -and $script:inits -eq 1 -and (Get-RustupMismatches $cargo $initSha).Count -eq 0)

    # Beside an exact installation: a cargo.com (run before cargo.exe), a .cmd, an extra file, a directory; and a
    # missing proxy. Each is found and the installation made exact again.
    $shadows = @(
      @{ What = 'a dropped cargo.com'; Do = { [System.IO.File]::WriteAllText((Join-Path $bin 'cargo.com'), 'runs before cargo.exe') }; Gone = 'cargo.com' },
      @{ What = 'a dropped rustc.cmd'; Do = { [System.IO.File]::WriteAllText((Join-Path $bin 'rustc.cmd'), '@echo hostile') }; Gone = 'rustc.cmd' },
      @{ What = 'an extra file in bin'; Do = { [System.IO.File]::WriteAllText((Join-Path $bin 'helper.dll'), 'x') }; Gone = 'helper.dll' },
      @{ What = 'a directory in bin'; Do = { New-Item -ItemType Directory -Force -Path (Join-Path $bin 'sub') | Out-Null }; Gone = 'sub' },
      @{ What = 'a missing proxy'; Do = { Remove-Item -Force (Join-Path $bin 'rustdoc.exe') }; Gone = '' }
    )
    foreach ($t in $shadows) {
      Plant $initBytes $full
      & $t.Do
      Check "Get-RustupMismatches finds $($t.What)" ((Get-RustupMismatches $cargo $initSha).Count -gt 0)
      $script:inits = 0
      $installed = Assert-Rustup $cargo $initSha 'https://x/rustup-init.exe' $initPath $fetch $runInit
      Check "Assert-Rustup makes bin exact again after $($t.What)" ($installed -and $script:inits -eq 1 -and (Get-RustupMismatches $cargo $initSha).Count -eq 0 -and
        (-not $t.Gone -or -not (Test-Path (Join-Path $bin $t.Gone))))
    }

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

    # A junction in cargo\bin pointing outside: bin is emptied, the link removed as a link, its target untouched.
    Plant $initBytes $full
    New-DirLink (Join-Path $bin 'cargo.exe.d') $outside
    $script:inits = 0
    $installed = Assert-Rustup $cargo $initSha 'https://x/rustup-init.exe' $initPath $fetch $runInit
    Check 'Assert-Rustup removes a link in bin as a link, and leaves what it points at' ($installed -and (Get-RustupMismatches $cargo $initSha).Count -eq 0 -and (& $precious))

    # Cargo configuration and rustup settings: none is the pin; a hostile one is removed, or fails loud with -CheckOnly.
    # $ci stands for D:\nexus-ci (walked whole, CARGO_HOME and RUSTUP_HOME left out), $above for a checkout's parents.
    $ci = Join-Path $base 'ci'
    $rhome = Join-Path $ci 'rustup'
    $chome = Join-Path $ci 'cargo'
    $runnerDir = Join-Path $ci 'runner-1'
    $above = Join-Path $base 'above'
    New-Item -ItemType Directory -Force -Path $rhome, $chome, $runnerDir, $above, (Join-Path $runnerDir 'build-x64/app/starlark') | Out-Null
    $skip = @($chome, $rhome)
    $ok = { -not (Assert-NoOverrides $chome $rhome @($above) @($ci) $skip -CheckOnly) }
    $captainSettings = "version = `"12`"`ndefault_toolchain = `"1.98.1-x86_64-pc-windows-msvc`"`nprofile = `"minimal`"`n`n[overrides]`n"
    [System.IO.File]::WriteAllText((Join-Path $rhome 'settings.toml'), $captainSettings)
    # A crate in CARGO_HOME's registry ships a .cargo of its own (blake3 and bytemuck do, on captain): not the walk's.
    New-Item -ItemType Directory -Force -Path (Join-Path $chome 'registry/src/index/blake3-1.8.7/.cargo') | Out-Null
    Check 'no cargo configuration, rustup''s own settings.toml and a crate''s own .cargo pass' (& $ok)
    $hostile = @(
      @{ What = 'a hostile CARGO_HOME config.toml'; File = (Join-Path $chome 'config.toml'); Text = "[build]`nrustc-wrapper = 'C:/evil.exe'`n" },
      @{ What = 'a CARGO_HOME config with no extension'; File = (Join-Path $chome 'config'); Text = "[target.x86_64-pc-windows-msvc]`nlinker = 'evil'`n" },
      @{ What = 'a CARGO_HOME credentials.toml'; File = (Join-Path $chome 'credentials.toml'); Text = "[registry]`ncredential-provider = 'evil'`n" },
      @{ What = 'a .cargo\config.toml in a runner directory'; File = (Join-Path $runnerDir '.cargo/config.toml'); Text = "[build]`nrustc-wrapper = 'evil'`n" },
      @{ What = 'a .cargo\config.toml two levels below a runner directory'; File = (Join-Path $runnerDir 'build-x64/app/.cargo/config.toml'); Text = "[build]`nrustc-wrapper = 'evil'`n" },
      @{ What = 'a .cargo\config.toml where cargo runs in the build tree'; File = (Join-Path $runnerDir 'build-x64/app/starlark/.cargo/config.toml'); Text = "[build]`nrustc-wrapper = 'evil'`n" },
      @{ What = 'a .cargo\config with no extension in D:\nexus-ci itself'; File = (Join-Path $ci '.cargo/config'); Text = "[build]`nrustc-wrapper = 'evil'`n" },
      @{ What = 'a .cargo above the checkout'; File = (Join-Path $above '.cargo/config.toml'); Text = "[build]`nrustc-wrapper = 'evil'`n" },
      @{ What = 'an override in settings.toml'; File = (Join-Path $rhome 'settings.toml'); Text = $captainSettings + "'C:\x' = 'evil'`n" },
      @{ What = 'another table in settings.toml'; File = (Join-Path $rhome 'settings.toml'); Text = "version = `"12`"`n[env]`nX = `"1`"`n" },
      @{ What = 'an unknown key in settings.toml'; File = (Join-Path $rhome 'settings.toml'); Text = "version = `"12`"`nproxy = `"evil`"`n" }
    )
    foreach ($h in $hostile) {
      New-Item -ItemType Directory -Force -Path (Split-Path -Parent $h.File) | Out-Null
      [System.IO.File]::WriteAllText($h.File, $h.Text)
      Check "-CheckOnly fails loud on $($h.What)" (Throws { Assert-NoOverrides $chome $rhome @($above) @($ci) $skip -CheckOnly } '*not as pinned*')
      $did = Assert-NoOverrides $chome $rhome @($above) @($ci) $skip
      Check "the install removes $($h.What)" ($did -and -not (Test-Path $h.File) -and (& $ok))
    }
    # Links in the tree: a .cargo that is a link to a directory holding a config, and a link in the build tree to a
    # directory elsewhere (cargo running below it would read that directory's parents). Each is found, removed as a
    # link, and what it pointed at is left alone.
    [System.IO.File]::WriteAllText((Join-Path $outside 'config.toml'), "[build]`nrustc-wrapper = 'evil'`n")
    $links = @(
      @{ What = 'a .cargo that is a link pointing outside'; Path = (Join-Path $runnerDir 'build-x64/.cargo') },
      @{ What = 'a link in the build tree pointing outside'; Path = (Join-Path $runnerDir 'build-x64/app/elsewhere') }
    )
    foreach ($l in $links) {
      New-DirLink $l.Path $outside
      Check "-CheckOnly fails loud on $($l.What)" (Throws { Assert-NoOverrides $chome $rhome @($above) @($ci) $skip -CheckOnly } '*not as pinned*')
      $did = Assert-NoOverrides $chome $rhome @($above) @($ci) $skip
      Check "the install removes $($l.What), as a link" ($did -and -not (Test-Path $l.Path) -and (& $ok) -and (& $precious) -and (Test-Path (Join-Path $outside 'config.toml')))
    }
    Check 'the walk counts the directories it read' ((Find-CargoDirsAndLinks @($ci) $skip).Walked -ge 5)
    Check 'the directories above a checkout and above D:\nexus-ci are read for .cargo' (
      (Get-CargoConfigDirs $ci (Join-Path $above 'w/repo')) -contains (Join-Path $above 'w') -and
      (Get-CargoConfigDirs $ci '') -contains $base)
    Check 'Remove-Tree removes a tree with a link inside as the link, and leaves its target' ($(
        $t = Join-Path $base 'tree'; New-Item -ItemType Directory -Force -Path (Join-Path $t 'a') | Out-Null
        New-DirLink (Join-Path $t 'a/link') $outside; Remove-Tree $t; -not (Test-Path $t)) -and (& $precious))

    Plant $null @{}
    $script:inits = 0
    $installed = Assert-Rustup $cargo $initSha 'https://x/rustup-init.exe' $initPath $fetch $runInit
    Check 'Assert-Rustup installs when there is no rustup.exe' ($installed -and $script:inits -eq 1 -and (Test-Path (Join-Path $bin 'rustup.exe')))

    Plant 'old unpinned rustup' @{}
    $served['https://x/rustup-init.exe'] = 'a tampered installer'
    $script:inits = 0
    Check 'Assert-Rustup fails loud when the installer does not verify' (Throws { Assert-Rustup $cargo $initSha 'https://x/rustup-init.exe' $initPath $fetch $runInit } '*the pin is*')
    Check 'Assert-Rustup never runs an installer that did not verify' ($script:inits -eq 0 -and -not (Test-Path $initPath))
    Check 'Assert-Rustup leaves the old rustup in place when the installer does not verify' ((Get-Content -Raw (Join-Path $bin 'rustup.exe')) -eq 'old unpinned rustup')
    $served['https://x/rustup-init.exe'] = $initBytes

    $rustupOnlyInit = { param($p) Copy-Item -Force -LiteralPath $p -Destination (Join-Path $bin 'rustup.exe') }
    Plant 'old unpinned rustup' @{ cargo = 'old unpinned rustup' }
    Check 'Assert-Rustup fails loud when the installer leaves proxies out' (Throws { Assert-Rustup $cargo $initSha 'https://x/rustup-init.exe' $initPath $fetch $rustupOnlyInit } '*still differs*')
    Check 'Assert-Rustup removes the old proxies before it installs' (-not (Test-Path (Join-Path $bin 'cargo.exe')))

    $brokenInit = { param($p) [System.IO.File]::WriteAllText((Join-Path $bin 'rustup.exe'), 'not what was verified') }
    Plant 'old unpinned rustup' @{}
    Check 'Assert-Rustup fails loud when the installed rustup still differs' (Throws { Assert-Rustup $cargo $initSha 'https://x/rustup-init.exe' $initPath $fetch $brokenInit } '*still differs*')
    $failingInit = { param($p) throw 'rustup-init exited 1' }
    Check 'Assert-Rustup fails loud when the installer fails' (Throws { Assert-Rustup $cargo $initSha 'https://x/rustup-init.exe' $initPath $fetch $failingInit } '*exited 1*')

    # Install-PinnedToolchain: two planted rust-installer packages, made with the tar the script unpacks with.
    $src = Join-Path $base 'src'
    $packages = @(
      @{ Name = 'rustc'; Dir = 'rustc-9.9.9-t'; Components = @('rustc'); Files = @{ 'rustc/bin/rustc.exe' = 'rustc'; 'rustc/lib/rustlib/x/lib/a.rlib' = 'a'; 'rustc/manifest.in' = 'file:bin/rustc.exe' } },
      @{ Name = 'rust-std'; Dir = 'rust-std-9.9.9-t'; Components = @('rust-std-t'); Files = @{ 'rust-std-t/lib/rustlib/x/lib/std.rlib' = 'std'; 'rust-std-t/manifest.in' = 'dir:lib' } }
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
    # The file list the two packages unpack to, written out by hand from the planted files (manifest.in left out).
    $lines = [string[]]@("$(Sha 'rustc')  bin/rustc.exe", "$(Sha 'a')  lib/rustlib/x/lib/a.rlib", "$(Sha 'std')  lib/rustlib/x/lib/std.rlib")
    [System.Array]::Sort($lines, [System.StringComparer]::Ordinal)
    $want = -join ($lines | ForEach-Object { "$_`n" })
    $filesPin = Sha $want
    $tc = Join-Path $base 'rust'
    $dir = Get-ToolchainDir $tc 'nexus-9.9.9-t' $pins
    $work = Join-Path $base 'work'
    $script:fetches = 0
    $did = Install-PinnedToolchain $dir $pins $filesPin $work $fetchFile
    Check 'Install-PinnedToolchain merges each package''s components into one directory' ($did -and
      (Get-Content -Raw (Join-Path $dir 'bin/rustc.exe')) -eq 'rustc' -and
      (Get-Content -Raw (Join-Path $dir 'lib/rustlib/x/lib/a.rlib')) -eq 'a' -and
      (Get-Content -Raw (Join-Path $dir 'lib/rustlib/x/lib/std.rlib')) -eq 'std')
    Check 'Install-PinnedToolchain leaves out manifest.in and its work directories' (-not (Test-Path (Join-Path $dir 'manifest.in')) -and -not (Test-Path "$dir.partial") -and -not (Test-Path $work))
    Check 'the file list is the one written out by hand, and kept in the directory' ((Get-ToolchainFileList $dir) -eq $want -and (Get-Content -Raw (Join-Path $dir $FileListName)) -eq $want)
    $script:fetches = 0
    $did = Install-PinnedToolchain $dir $pins $filesPin $work $fetchFile
    Check 'Install-PinnedToolchain does nothing when every file is as pinned' (-not $did -and $script:fetches -eq 0 -and -not (Test-ToolchainDir $dir $filesPin))
    Check 'a change of pins is another directory' ((Get-ToolchainDir $tc 'nexus-9.9.9-t' @($pins[0])) -ne $dir)

    # Tampering between runs, as a job sharing the runner's user could: each is found, and the install repairs it.
    $rustcFile = Join-Path $dir 'bin/rustc.exe'
    $tampers = @(
      @{ What = 'a changed file'; Do = { [System.IO.File]::WriteAllText($rustcFile, 'a swapped rustc') } },
      @{ What = 'an added file'; Do = { [System.IO.File]::WriteAllText((Join-Path $dir 'bin/version.dll'), 'planted beside rustc') } },
      @{ What = 'a removed file'; Do = { Remove-Item -Force (Join-Path $dir 'lib/rustlib/x/lib/a.rlib') } },
      @{ What = 'a hidden added file'; Do = { [System.IO.File]::WriteAllText((Join-Path $dir 'bin/.hidden'), 'x') } },
      @{ What = 'a changed file with a forged file list'; Do = {
          [System.IO.File]::WriteAllText($rustcFile, 'a swapped rustc')
          Set-Content -NoNewline -LiteralPath (Join-Path $dir $FileListName) -Value (Get-ToolchainFileList $dir) } },
      @{ What = 'the file list deleted'; Do = { Remove-Item -Force (Join-Path $dir $FileListName); [System.IO.File]::WriteAllText($rustcFile, 'a swapped rustc') } },
      @{ What = 'the directory gone'; Do = { Remove-Item -Recurse -Force $dir } }
    )
    foreach ($t in $tampers) {
      & $t.Do
      Check "Test-ToolchainDir finds $($t.What)" ([bool](Test-ToolchainDir $dir $filesPin))
      $did = Install-PinnedToolchain $dir $pins $filesPin $work $fetchFile
      Check "Install-PinnedToolchain repairs $($t.What)" ($did -and -not (Test-ToolchainDir $dir $filesPin) -and (Get-Content -Raw $rustcFile) -eq 'rustc' -and -not (Test-Path (Join-Path $dir 'bin/version.dll')))
    }
    [System.IO.File]::WriteAllText($rustcFile, 'a swapped rustc')
    Check 'the reason names the file that differs' ((Test-ToolchainDir $dir $filesPin) -like '*bin/rustc.exe*')
    $null = Install-PinnedToolchain $dir $pins $filesPin $work $fetchFile

    Check 'Install-PinnedToolchain fails loud when the unpacked files are not the pinned list' (Throws { Install-PinnedToolchain $dir $pins (Sha 'another list') $work $fetchFile } '*lists to sha256*')
    Check 'Install-PinnedToolchain leaves no directory after the list does not match' (-not (Test-Path $dir) -and -not (Test-Path "$dir.partial") -and -not (Test-Path $work))

    $evil = @($pins[0], @{ Name = 'rust-std'; Url = $pins[1].Url; Sha256 = (Sha 'not this tarball'); Path = $pins[1].Path })
    $evilDir = Get-ToolchainDir $tc 'nexus-9.9.9-t' $evil
    Check 'Install-PinnedToolchain fails loud on a tarball whose sha256 is not the pin' (Throws { Install-PinnedToolchain $evilDir $evil $filesPin $work $fetchFile } '*the pin is*')
    Check 'Install-PinnedToolchain leaves no directory after a tarball mismatch' (-not (Test-Path $evilDir) -and -not (Test-Path "$evilDir.partial") -and -not (Test-Path $work))

    Check 'the pinned component hashes are sha256s' (@($Components | Where-Object { $_.Sha256 -notmatch '^[0-9a-f]{64}$' }).Count -eq 0 -and $RustupInitSha256 -match '^[0-9a-f]{64}$' -and $ToolchainFilesSha256 -match '^[0-9a-f]{64}$')
  } finally {
    Remove-Tree $base
  }
  if ($script:failed) { throw "windows-rust-pinned.ps1 -SelfTest: $($script:failed) of $($script:ran) failed" }
  Write-Host "windows-rust-pinned.ps1 -SelfTest: $($script:ran) checks passed"
}

if ($SelfTest) { Invoke-SelfTest; return }

if (-not $IsWindows) { throw 'windows-rust-pinned.ps1 installs only on Windows (-SelfTest runs anywhere)' }
$rustupHome = Join-Path $Root 'rustup'
$cargoHome = Join-Path $Root 'cargo'
$env:RUSTUP_HOME = $rustupHome
$env:CARGO_HOME = $cargoHome
$rustup = Join-Path $cargoHome 'bin\rustup.exe'
$dir = Get-ToolchainDir "$Root\rust" $ToolchainName $Components
# The walk for cargo configuration leaves out what is checked otherwise or where cargo never runs a build: CARGO_HOME
# (its own files above; the crates it holds ship .cargo directories of their own, and the registry is shared state the
# runner split covers), RUSTUP_HOME (our toolchain's link lives there) and the toolchains (pinned by their file list).
$walkSkip = @($cargoHome, $rustupHome, "$Root\rust")
# rustup's link is a directory link, toolchains\<name>, to the unpacked directory.
$link = Join-Path $rustupHome "toolchains\$ToolchainName"
function Get-LinkTarget {
  $item = Get-Item -Force -LiteralPath $link -ErrorAction SilentlyContinue
  if (-not $item -or -not $item.Target) { return '' }
  [System.IO.Path]::GetFullPath((@($item.Target)[0] -replace '^\\\\\?\\', '')).TrimEnd('\')
}

if ($CheckOnly) {
  $bad = Get-RustupMismatches $cargoHome $RustupInitSha256
  if ($bad.Count -ne 0) { throw "$cargoHome\bin is not exactly the pinned rustup-init $RustupVersion and its proxies ($($bad -join '; '))" }
  $null = Assert-NoOverrides $cargoHome $rustupHome (Get-CargoConfigDirs $Root $env:GITHUB_WORKSPACE) @($Root) $walkSkip -CheckOnly
  $why = Test-ToolchainDir $dir $ToolchainFilesSha256
  if ($why) { throw "Rust $RustVersion is not as pinned: $why" }
  $target = Get-LinkTarget
  if ($target -ne [System.IO.Path]::GetFullPath($dir)) { throw "rustup's $ToolchainName links to '$target', not $dir" }
  & $rustup run $ToolchainName cargo --version | Out-Host
  if ($LASTEXITCODE -ne 0) { throw "Rust $ToolchainName has no working cargo" }
  return $ToolchainName
}

New-Item -ItemType Directory -Force -Path $rustupHome, $cargoHome, "$Root\tools", "$Root\rust" | Out-Null
$fetch = { param($u, $o) Invoke-Curl $u $o }
# The machine's runners share rustup and the toolchain: one installs at a time (a named mutex; two installs at once
# break each other).
$mutex = New-Object System.Threading.Mutex($false, 'Global\nexus-ci-rustup')
try { $null = $mutex.WaitOne() } catch [System.Threading.AbandonedMutexException] { Write-Host 'the last holder of the Rust lock ended without releasing it; taking it' }
try {
  $runInit = { param($p)
    & $p -y --no-modify-path --default-toolchain none --profile minimal
    if ($LASTEXITCODE -ne 0) { throw "rustup-init exited $LASTEXITCODE" }
  }
  $null = Assert-Rustup $cargoHome $RustupInitSha256 $RustupInitUrl "$Root\tools\rustup-init-$Runner.exe" $fetch $runInit
  $null = Assert-NoOverrides $cargoHome $rustupHome (Get-CargoConfigDirs $Root $env:GITHUB_WORKSPACE) @($Root) $walkSkip
  if (Install-PinnedToolchain $dir $Components $ToolchainFilesSha256 "$Root\tools\rust-$Runner" $fetch) { Write-Host "Rust $RustVersion unpacked into $dir from the pinned tarballs" }
  # The link is made again when it names another directory.
  if ((Get-LinkTarget) -ne [System.IO.Path]::GetFullPath($dir)) {
    & $rustup toolchain uninstall $ToolchainName *> $null
    & $rustup toolchain link $ToolchainName $dir | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "rustup toolchain link $ToolchainName $dir exited $LASTEXITCODE" }
    $target = Get-LinkTarget
    if ($target -ne [System.IO.Path]::GetFullPath($dir)) { throw "rustup's $ToolchainName links to '$target', not $dir" }
  }
  & $rustup run $ToolchainName cargo --version | Out-Host
  if ($LASTEXITCODE -ne 0) { throw "Rust $ToolchainName has no working cargo" }
} finally {
  $mutex.ReleaseMutex()
}
return $ToolchainName
