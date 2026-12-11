# Shared helpers for the FTSpotter build scripts.  Dot-source this file:
#   . (Join-Path $PSScriptRoot "..\..\tools\build\common.ps1")
#
# Nothing here writes outside the repository.  Run tools\build\install_toolchain.ps1
# if Resolve-ArmToolchain cannot find a compiler.

function Resolve-ArmToolchain {
    param([string]$Requested)

    $candidates = New-Object System.Collections.Generic.List[string]
    if ($Requested) { $candidates.Add($Requested) }
    if ($env:FTS_ARM_TOOLCHAIN) { $candidates.Add($env:FTS_ARM_TOOLCHAIN) }

    $onPath = Get-Command arm-none-eabi-gcc -ErrorAction SilentlyContinue
    if ($onPath) { $candidates.Add((Split-Path -Parent $onPath.Source)) }

    $candidates.Add((Join-Path $env:USERPROFILE ".platformio\packages\toolchain-gccarmnoneeabi\bin"))

    foreach ($root in @(
            (Join-Path $env:ProgramFiles "Arm GNU Toolchain arm-none-eabi"),
            (Join-Path ${env:ProgramFiles(x86)} "Arm GNU Toolchain arm-none-eabi"))) {
        if ($root -and (Test-Path $root)) {
            Get-ChildItem $root -Directory -ErrorAction SilentlyContinue |
                ForEach-Object { $candidates.Add((Join-Path $_.FullName "bin")) }
        }
    }

    foreach ($dir in $candidates) {
        if ($dir -and (Test-Path (Join-Path $dir "arm-none-eabi-gcc.exe"))) {
            return (Resolve-Path $dir).Path
        }
    }

    throw ("Arm GNU toolchain (arm-none-eabi-gcc) not found.`n" +
        "Run 'powershell -ExecutionPolicy Bypass -File tools\build\install_toolchain.ps1'`n" +
        "or set FTS_ARM_TOOLCHAIN to the folder containing arm-none-eabi-gcc.exe.")
}

function Resolve-FtsPython {
    param([string]$Requested)

    $candidates = New-Object System.Collections.Generic.List[string]
    if ($Requested) { $candidates.Add($Requested) }
    if ($env:FTS_PYTHON) { $candidates.Add($env:FTS_PYTHON) }

    $py = Get-Command py -ErrorAction SilentlyContinue
    if ($py) {
        $exe = & $py.Source -3 -c "import sys; print(sys.executable)" 2>$null
        if ($LASTEXITCODE -eq 0 -and $exe) { $candidates.Add($exe.Trim()) }
    }

    $python = Get-Command python -ErrorAction SilentlyContinue
    if ($python) { $candidates.Add($python.Source) }

    foreach ($exe in $candidates) {
        if ($exe -and (Test-Path $exe)) { return (Resolve-Path $exe).Path }
    }

    throw ("Python 3 not found. Install it from https://www.python.org/downloads/`n" +
        "or set FTS_PYTHON to python.exe.")
}

# The stock Yaesu DISPLAY firmware is never redistributed.  The caller points at
# its own copy with an environment variable or drops it in .\firmware\.
function Resolve-StockFirmware {
    param(
        [Parameter(Mandatory = $true)][string]$Name,
        [Parameter(Mandatory = $true)][string]$EnvVar
    )

    $repoRoot = Resolve-Path (Join-Path $PSScriptRoot "..")
    $candidates = New-Object System.Collections.Generic.List[string]
    $fromEnv = [Environment]::GetEnvironmentVariable($EnvVar)
    if ($fromEnv) { $candidates.Add($fromEnv) }
    $candidates.Add((Join-Path $repoRoot "firmware\$Name"))
    $candidates.Add((Join-Path $repoRoot $Name))

    foreach ($path in $candidates) {
        if ($path -and (Test-Path $path)) { return (Resolve-Path $path).Path }
    }

    throw ("Stock firmware '$Name' not found.`n" +
        "Download the original DISPLAY firmware from Yaesu yourself, then either`n" +
        "  set $EnvVar to the .SFL path, or`n" +
        "  copy it to .\firmware\$Name")
}
