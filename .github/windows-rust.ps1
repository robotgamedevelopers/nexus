# The pinned Rust on a fleet Windows runner (captain) for the v2 layers that compile Rust (app/starlark's host, under
# app/ui_kit and game/views), and the crates their Cargo.lock files name, kept in the machine's nexus-ci cache:
# D:\nexus-ci\rustup and D:\nexus-ci\cargo, shared by the machine's runners.
#
#   -Mode install   cache-warm.yml's windows-rust job, with no per-commit limit: rustup-init 1.29.3 from rustup's own site,
#                   checked against the sha256 pinned here, then the toolchain, then `cargo fetch --locked`
#                   for each lock file, so a per-commit build runs cargo --offline (NEXUS_STARLARK_CARGO_OFFLINE=ON).
#   -Mode check     a per-commit job: nothing is downloaded or installed; a missing toolchain fails at once, by name,
#                   with the command that provisions it. A per-commit job that installed Rust or fetched crates spent
#                   its 2 minutes on the network (the v2 review, build-ci-provenance H1).
#
# Either way it sets RUSTUP_HOME, CARGO_HOME, RUSTUP_TOOLCHAIN and the toolchain's bin directory on PATH, for the
# calling step and (GITHUB_ENV, GITHUB_PATH) the steps after it.
param([Parameter(Mandatory = $true)][ValidateSet('install', 'check')][string]$Mode)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
if ($env:RUNNER_ENVIRONMENT -ne 'self-hosted') { throw "windows-rust.ps1 runs only on the fleet's own runners, not on $($env:RUNNER_ENVIRONMENT) ones" }
$toolchain = '1.98.1-x86_64-pc-windows-msvc'
$locks = @('app/starlark/rust/Cargo.lock', 'game/views/rust/Cargo.lock')
$root = 'D:\nexus-ci'
$rustupHome = "$root\rustup"
$cargoHome = "$root\cargo"
$rustup = "$cargoHome\bin\rustup.exe"
$env:RUSTUP_HOME = $rustupHome
$env:CARGO_HOME = $cargoHome
$provision = "gh workflow run cache-warm.yml --ref v2 -f only=windows-rust"

if ($Mode -eq 'install') {
  New-Item -ItemType Directory -Force -Path $rustupHome, $cargoHome, "$root\tools" | Out-Null
  # The machine's runners share rustup and the toolchain: one installs at a time (a named mutex).
  $mutex = New-Object System.Threading.Mutex($false, 'Global\nexus-ci-rustup')
  try { $null = $mutex.WaitOne() } catch [System.Threading.AbandonedMutexException] { Write-Host "the last holder of the Rust lock ended without releasing it; taking it" }
  try {
    if (-not (Test-Path $rustup)) {
      # A release's own URL and its digest, pinned here (audit r2, supply): the moving dist/ URL with the digest
      # fetched beside it held whatever that host served, under the digest it served.
      $url = 'https://static.rust-lang.org/rustup/archive/1.29.3/x86_64-pc-windows-msvc/rustup-init.exe'
      $want = '38027d51d69a5d05493627a0634dbea52d6cd793c8f072d2373d3f4163eec7db'
      $runner = $env:RUNNER_NAME -replace '[^A-Za-z0-9_.-]', '_'
      $init = "$root\tools\rustup-init-$runner.exe"
      curl.exe -fsSL --retry 3 -o $init $url
      if ($LASTEXITCODE -ne 0) { throw "curl of rustup-init exited $LASTEXITCODE" }
      $got = (Get-FileHash -Algorithm SHA256 $init).Hash.ToLower()
      if ($got -ne $want) { Remove-Item -Force $init; throw "rustup-init has sha256 $got, and the pin is $want" }
      & $init -y --no-modify-path --default-toolchain none --profile minimal
      if ($LASTEXITCODE -ne 0) { throw "rustup-init exited $LASTEXITCODE" }
      Remove-Item -Force $init
    }
    & $rustup run $toolchain cargo --version *> $null
    if ($LASTEXITCODE -ne 0) {
      & $rustup toolchain install $toolchain --profile minimal --no-self-update
      if ($LASTEXITCODE -ne 0) { throw "rustup toolchain install $toolchain exited $LASTEXITCODE" }
    }
    foreach ($lock in $locks) {
      & $rustup run $toolchain cargo fetch --locked --manifest-path ((Split-Path -Parent $lock) + '/Cargo.toml')
      if ($LASTEXITCODE -ne 0) { throw "cargo fetch --locked for $lock exited $LASTEXITCODE" }
    }
  } finally {
    $mutex.ReleaseMutex()
  }
} else {
  if (-not (Test-Path $rustup)) { throw "no rustup at $rustup on $($env:RUNNER_NAME): provision it with '$provision'" }
  & $rustup run $toolchain cargo --version *> $null
  if ($LASTEXITCODE -ne 0) { throw "no Rust $toolchain in $rustupHome on $($env:RUNNER_NAME): provision it with '$provision'" }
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
