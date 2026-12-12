# The pinned Rust on a fleet Windows runner (captain) for the v2 layers that compile Rust (app/starlark's host, under
# app/ui_kit and game/views), and the crates their Cargo.lock files name, kept in the machine's nexus-ci cache:
# D:\nexus-ci\rustup and D:\nexus-ci\cargo, shared by the machine's runners.
#
#   -Mode install   cache-warm.yml's windows-rust job, with no per-commit limit: rustup and the toolchain from
#                   .github/windows-rust-pinned.ps1 (every byte checked against a sha256 pinned there), then
#                   `cargo fetch --locked` for each lock file, so a per-commit build runs cargo --offline
#                   (NEXUS_STARLARK_CARGO_OFFLINE=ON).
#   -Mode check     a per-commit job: nothing is downloaded or installed; rustup or a toolchain not as pinned fails at
#                   once, by name, with the command that provisions it. A per-commit job that installed Rust or fetched
#                   crates spent its 2 minutes on the network (the v2 review, build-ci-provenance H1).
#
# Either way it sets RUSTUP_HOME, CARGO_HOME, RUSTUP_TOOLCHAIN and the toolchain's bin directory on PATH, for the
# calling step and (GITHUB_ENV, GITHUB_PATH) the steps after it.
param([Parameter(Mandatory = $true)][ValidateSet('install', 'check')][string]$Mode)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
if ($env:RUNNER_ENVIRONMENT -ne 'self-hosted') { throw "windows-rust.ps1 runs only on the fleet's own runners, not on $($env:RUNNER_ENVIRONMENT) ones" }
$locks = @('app/starlark/rust/Cargo.lock', 'game/views/rust/Cargo.lock')
$root = 'D:\nexus-ci'
$rustupHome = "$root\rustup"
$cargoHome = "$root\cargo"
$rustup = "$cargoHome\bin\rustup.exe"
$env:RUSTUP_HOME = $rustupHome
$env:CARGO_HOME = $cargoHome
$provision = "gh workflow run cache-warm.yml --ref v2 -f only=windows-rust"

$runner = $env:RUNNER_NAME -replace '[^A-Za-z0-9_.-]', '_'
if ($Mode -eq 'install') {
  $toolchain = & "$PSScriptRoot/windows-rust-pinned.ps1" -Root $root -Runner $runner
  if ($toolchain -isnot [string] -or -not $toolchain) { throw "windows-rust-pinned.ps1 named no toolchain ('$toolchain')" }
  foreach ($lock in $locks) {
    & $rustup run $toolchain cargo fetch --locked --manifest-path ((Split-Path -Parent $lock) + '/Cargo.toml')
    if ($LASTEXITCODE -ne 0) { throw "cargo fetch --locked for $lock exited $LASTEXITCODE" }
  }
} else {
  try {
    $toolchain = & "$PSScriptRoot/windows-rust-pinned.ps1" -Root $root -Runner $runner -CheckOnly
  } catch {
    throw "$($_.Exception.Message) on $($env:RUNNER_NAME): provision it with '$provision'"
  }
  if ($toolchain -isnot [string] -or -not $toolchain) { throw "windows-rust-pinned.ps1 named no toolchain ('$toolchain')" }
  if (-not (Test-Path "$cargoHome\registry\cache")) { throw "no crates in $cargoHome on $($env:RUNNER_NAME): provision them with '$provision'" }
}
$cargoBin = Split-Path -Parent (& $rustup which --toolchain $toolchain cargo)
if ($LASTEXITCODE -ne 0) { throw "rustup which cargo exited $LASTEXITCODE" }
& "$cargoBin\cargo.exe" --version
# This step's own environment (pwsh runs this script in its process), and the steps' after it.
$env:PATH = "$cargoBin;$env:PATH"
$env:RUSTUP_TOOLCHAIN = $toolchain
if ($env:GITHUB_PATH) { $cargoBin >> $env:GITHUB_PATH }
if ($env:GITHUB_ENV) {
  "RUSTUP_HOME=$rustupHome" >> $env:GITHUB_ENV
  "CARGO_HOME=$cargoHome" >> $env:GITHUB_ENV
  "RUSTUP_TOOLCHAIN=$toolchain" >> $env:GITHUB_ENV
}
