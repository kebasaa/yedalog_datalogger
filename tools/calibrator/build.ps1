<#
.SYNOPSIS
  Build YedaCalibrator, the portable Windows version of the datalogger calibrator.

.DESCRIPTION
  Creates (or reuses) a virtual environment in .venv, installs the app's
  requirements plus PyInstaller and pytest, runs the tests, freezes the app into
  dist\YedaCalibrator\ and zips that folder.

  Double-click dist\YedaCalibrator\YedaCalibrator.exe to start it. The zip runs
  on a PC without Python: unpack it anywhere (a USB stick works) and start
  YedaCalibrator\YedaCalibrator.exe from there.

  One folder rather than one file on purpose: a one-file exe unpacks itself to a
  temp folder on every launch, which is slow and regularly trips antivirus.

.PARAMETER Python
  Python to build the venv with. By default: uv (with its own Python 3.11) when
  it is installed, else the py launcher, python on PATH, then the Python that
  PlatformIO installs for itself.

.PARAMETER Version
  Goes into the zip's name. Default: git describe of the checkout.

.PARAMETER SkipTests
  Build even if the tests fail or cannot run.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\calibrator\build.ps1
#>
param(
  [string]$Python = "",
  [string]$Version = "",
  [switch]$SkipTests
)

$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
$name = "YedaCalibrator"
$venv = Join-Path $here ".venv"
$vpy  = Join-Path $venv "Scripts\python.exe"
$uv   = if (-not $Python) { Get-Command uv -ErrorAction SilentlyContinue } else { $null }

function Invoke-Checked([string]$what, [scriptblock]$cmd) {
  & $cmd
  if ($LASTEXITCODE -ne 0) { throw "$what failed (exit code $LASTEXITCODE)" }
}

function Find-Python {
  if ($Python) { return @($Python) }
  if (Get-Command py -ErrorAction SilentlyContinue) { return @("py", "-3") }
  $p = Get-Command python -ErrorAction SilentlyContinue
  # Skip the Microsoft Store placeholder, which only opens the Store
  if ($p -and $p.Source -notlike "*WindowsApps*") { return @($p.Source) }
  $pio = Join-Path $env:USERPROFILE ".platformio\penv\Scripts\python.exe"
  if (Test-Path $pio) { return @($pio) }
  throw "No Python found. Install uv or Python 3.11+, or pass -Python <path to python.exe>."
}

$packages = @("-r", (Join-Path $here "requirements.txt"), "pyinstaller", "pytest")

if ($uv) {
  if (-not (Test-Path $vpy)) {
    Write-Host "Creating virtual environment with uv (Python 3.11)"
    Invoke-Checked "Creating the venv" { & $uv.Source venv --quiet --python 3.11 $venv }
  }
  Invoke-Checked "Installing requirements" {
    & $uv.Source pip install --quiet --python $vpy @packages
  }
}
else {
  if (-not (Test-Path $vpy)) {
    # @() because PowerShell unrolls a one-element array on return, which would
    # leave a plain string - and $py[0] its first character.
    $py = @(Find-Python)
    Write-Host "Creating virtual environment with $($py -join ' ')"
    $exe = $py[0]
    $pre = @()
    if ($py.Count -gt 1) { $pre = $py[1..($py.Count - 1)] }
    Invoke-Checked "Creating the venv" { & $exe @pre -m venv $venv }
  }
  Invoke-Checked "Upgrading pip" { & $vpy -m pip install --quiet --upgrade pip }
  Invoke-Checked "Installing requirements" { & $vpy -m pip install --quiet @packages }
}

if (-not $SkipTests) {
  Write-Host "Running tests"
  Invoke-Checked "Tests" { & $vpy -m pytest -q (Join-Path $here "tests") }
}

Push-Location $here
# PyInstaller replaces dist\YedaCalibrator\ whole, which would throw away the
# settings of the copy run from there. Keep them, but out of the zip.
$ini = Join-Path $here "dist\$name\$name.ini"
$kept = if (Test-Path $ini) { [IO.File]::ReadAllBytes($ini) } else { $null }
try {
  Write-Host "Freezing the app"
  Invoke-Checked "PyInstaller" {
    & $vpy -m PyInstaller --noconfirm --clean --onedir --windowed `
      --name $name `
      --specpath build `
      --collect-submodules pyqtgraph `
      --exclude-module PyQt5 --exclude-module PyQt6 --exclude-module tkinter `
      --exclude-module pyqtgraph.opengl `
      calibrator.py
  }

  if (-not $Version) { $Version = (& git -C $here describe --tags --always 2>$null) }
  if (-not $Version) { $Version = "local" }
  $zip = Join-Path $here "dist\$name-$Version-win64.zip"
  if (Test-Path $zip) { Remove-Item $zip -Force }
  Compress-Archive -Path (Join-Path $here "dist\$name") -DestinationPath $zip
  Write-Host ""
  Write-Host "Start it:  $(Join-Path $here "dist\$name\$name.exe")"
  Write-Host "Portable:  $zip"
  Write-Host "           (unpack anywhere, then run $name\$name.exe from there)"
}
finally {
  if ($null -ne $kept -and (Test-Path (Split-Path $ini))) {
    [IO.File]::WriteAllBytes($ini, $kept)
  }
  Pop-Location
}
