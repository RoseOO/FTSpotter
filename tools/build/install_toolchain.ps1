# Install or locate the tools needed to build FTSpotter.
#
#   powershell -ExecutionPolicy Bypass -File tools\build\install_toolchain.ps1
#
# Installs:
#   - Arm GNU Toolchain (arm-none-eabi) for the DISPLAY plugins
#   - PlatformIO Core for the ESP32 firmware
#   - Python 3 is required; install it first if this script says it is missing.
#
# Only user-level locations are used.  Nothing is written outside your profile
# and the PlatformIO package directory.

param(
    [switch]$Force,
    [string]$ToolchainVersion = ""
)

$ErrorActionPreference = "Stop"

function Write-Step($msg) { Write-Host "==> $msg" -ForegroundColor Cyan }
function Write-Ok($msg) { Write-Host "    $msg" -ForegroundColor Green }

function Find-ArmGcc {
    $onPath = Get-Command arm-none-eabi-gcc -ErrorAction SilentlyContinue
    if ($onPath) { return (Split-Path -Parent $onPath.Source) }

    $pio = Join-Path $env:USERPROFILE ".platformio\packages\toolchain-gccarmnoneeabi\bin"
    if (Test-Path (Join-Path $pio "arm-none-eabi-gcc.exe")) { return $pio }

    foreach ($root in @(
            (Join-Path $env:ProgramFiles "Arm GNU Toolchain arm-none-eabi"),
            (Join-Path ${env:ProgramFiles(x86)} "Arm GNU Toolchain arm-none-eabi"))) {
        if ($root -and (Test-Path $root)) {
            $dir = Get-ChildItem $root -Directory -ErrorAction SilentlyContinue |
                Sort-Object Name -Descending | Select-Object -First 1
            if ($dir -and (Test-Path (Join-Path $dir.FullName "bin\arm-none-eabi-gcc.exe"))) {
                return (Join-Path $dir.FullName "bin")
            }
        }
    }
    return $null
}

function Find-Python {
    $py = Get-Command py -ErrorAction SilentlyContinue
    if ($py) {
        $exe = & $py.Source -3 -c "import sys; print(sys.executable)" 2>$null
        if ($LASTEXITCODE -eq 0 -and $exe) { return $exe.Trim() }
    }
    $python = Get-Command python -ErrorAction SilentlyContinue
    if ($python) { return $python.Source }
    return $null
}

function Find-PlatformIO {
    $cmd = Get-Command platformio -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $venv = Join-Path $env:USERPROFILE ".platformio\penv\Scripts\platformio.exe"
    if (Test-Path $venv) { return $venv }
    return $null
}

# --- Python ---------------------------------------------------------------
Write-Step "Checking Python 3"
$python = Find-Python
if (-not $python) {
    throw "Python 3 not found. Install it from https://www.python.org/downloads/ (check 'Add to PATH') and run this script again."
}
Write-Ok $python

# --- Python packages used by the patchers --------------------------------
Write-Step "Checking Python build dependencies (keystone-engine)"
& $python -c "import keystone" 2>$null
if ($LASTEXITCODE -ne 0) {
    Write-Step "Installing keystone-engine"
    & $python -m pip install --user keystone-engine
    if ($LASTEXITCODE -ne 0) { throw "pip install keystone-engine failed" }
}
Write-Ok "keystone-engine"

# --- Arm GNU toolchain ----------------------------------------------------
Write-Step "Checking Arm GNU toolchain (arm-none-eabi-gcc)"
$arm = if ($Force) { $null } else { Find-ArmGcc }
if ($arm) {
    Write-Ok $arm
} else {
    Write-Step "Installing Arm GNU toolchain with PlatformIO"
    $pio = Find-PlatformIO
    if (-not $pio) {
        Write-Step "Installing PlatformIO Core (user install)"
        & $python -m pip install --user --upgrade platformio
        if ($LASTEXITCODE -ne 0) { throw "pip install platformio failed" }
        $pio = Find-PlatformIO
        if (-not $pio) { throw "PlatformIO installed but platformio.exe was not found" }
    }
    $spec = if ($ToolchainVersion) { "platformio/toolchain-gccarmnoneeabi@$ToolchainVersion" } else { "platformio/toolchain-gccarmnoneeabi" }
    & $pio pkg install -g --tool $spec
    if ($LASTEXITCODE -ne 0) { throw "PlatformIO toolchain install failed" }

    $arm = Find-ArmGcc
    if (-not $arm) { throw "Toolchain installed but arm-none-eabi-gcc.exe was not found" }
    Write-Ok $arm
}

# --- PlatformIO (ESP32) ---------------------------------------------------
Write-Step "Checking PlatformIO Core (ESP32)"
$pio = Find-PlatformIO
if ($pio) {
    Write-Ok $pio
} else {
    Write-Step "Installing PlatformIO Core (user install)"
    & $python -m pip install --user --upgrade platformio
    if ($LASTEXITCODE -ne 0) { throw "pip install platformio failed" }
    $pio = Find-PlatformIO
    if (-not $pio) { throw "PlatformIO installed but platformio.exe was not found" }
    Write-Ok $pio
}

Write-Host ""
Write-Host "Toolchain ready." -ForegroundColor Green
Write-Host "  Arm GNU : $arm"
Write-Host "  Python  : $python"
Write-Host "  PIO     : $pio"
Write-Host ""
Write-Host "Build examples:"
Write-Host "  powershell -File radio\ftdx10\build_sd.ps1"
Write-Host "  powershell -File radio\ft710\build_sd.ps1"
Write-Host "  cd esp32; platformio run"
Write-Host ""
Write-Host "The DISPLAY builds also need your own copy of the stock Yaesu"
Write-Host "firmware. Set FTDX10_STOCK / FT710_STOCK / FTDX101D_STOCK, or put the"
Write-Host ".SFL file in .\firmware\."
