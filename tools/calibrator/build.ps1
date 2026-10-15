<#
.SYNOPSIS
  Build a portable Windows version of the datalogger calibrator.

.DESCRIPTION
  Creates (or reuses) a virtual environment in .venv, installs the app's
  requirements plus PyInstaller and pytest, runs the tests, freezes the app into
  dist\DataloggerCalibrator\ and zips that folder. The zip runs on a PC without
  Python: unzip it anywhere (a USB stick works) and start DataloggerCalibrator.exe.

  One folder rather than one file on purpose: a one-file exe unpacks itself to a
  temp folder on every launch, which is slow and regularly trips antivirus.

.PARAMETER Python
  Python to build the venv with. By default: the py launcher, then python on
  PATH, then the Python that PlatformIO installs for itself.

.PARAMETER SkipTests
  Build even if the tests fail or cannot run.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\calibrator\build.ps1
#>
param(
  [string]$Python = "",
  [switch]$SkipTests
)

$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
$venv = Join-Path $here ".venv"
$vpy  = Join-Path $venv "Scripts\python.exe"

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
  throw "No Python found. Install Python 3.11+ or pass -Python <path to python.exe>."
}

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
Invoke-Checked "Installing requirements" {
  & $vpy -m pip install --quiet -r (Join-Path $here "requirements.txt") pyinstaller pytest
}

if (-not $SkipTests) {
  Write-Host "Running tests"
  Invoke-Checked "Tests" { & $vpy -m pytest -q (Join-Path $here "tests") }
}

Push-Location $here
try {
  Write-Host "Freezing the app"
  Invoke-Checked "PyInstaller" {
    & $vpy -m PyInstaller --noconfirm --clean --onedir --windowed `
      --name DataloggerCalibrator `
      --collect-submodules pyqtgraph `
      --exclude-module PyQt5 --exclude-module PyQt6 --exclude-module tkinter `
      --exclude-module pyqtgraph.opengl `
      calibrator.py
  }

  $hash = (& git -C $here rev-parse --short HEAD 2>$null)
  if (-not $hash) { $hash = "local" }
  $zip = Join-Path $here "dist\DataloggerCalibrator-$hash-win64.zip"
  if (Test-Path $zip) { Remove-Item $zip -Force }
  Compress-Archive -Path (Join-Path $here "dist\DataloggerCalibrator") -DestinationPath $zip
  Write-Host ""
  Write-Host "Built $zip"
  Write-Host "Unzip it anywhere and run DataloggerCalibrator\DataloggerCalibrator.exe"
}
finally {
  Pop-Location
}
