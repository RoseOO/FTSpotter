param(
    [string]$Toolchain = "",
    [switch]$Install
)

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "..\..\tools\build\common.ps1")
$Toolchain = Resolve-ArmToolchain $Toolchain
$Python = Resolve-FtsPython
$OutDir = Join-Path $PSScriptRoot "..\..\build\ftdx10"
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$CommonDir = Join-Path $PSScriptRoot "..\common"

$gcc = Join-Path $Toolchain "arm-none-eabi-gcc.exe"
$objcopy = Join-Path $Toolchain "arm-none-eabi-objcopy.exe"
$size = Join-Path $Toolchain "arm-none-eabi-size.exe"
foreach ($exe in @($gcc, $objcopy)) {
    if (!(Test-Path $exe)) { throw "Toolchain not found: $exe" }
}

$common = @(
    "-mcpu=cortex-a9", "-mthumb", "-Os", "-Wall", "-Wextra",
    "-ffreestanding", "-fno-builtin", "-fno-pic", "-fno-common",
    "-ffunction-sections", "-fdata-sections", "-flto",
    "-I$PSScriptRoot", "-I$CommonDir", "-nostdlib", "-Wl,--gc-sections"
)

# 1. Loader, live in the image free hole.
$loaderElf = Join-Path $OutDir "loader_ftdx10.elf"
$loaderBin = Join-Path $OutDir "loader_ftdx10.bin"
& $gcc @common -T (Join-Path $PSScriptRoot "loader.ld") `
    "-Wl,-Map=$(Join-Path $OutDir 'loader_ftdx10.map')" -o $loaderElf `
    (Join-Path $PSScriptRoot "loader.c") (Join-Path $CommonDir "spot_api.S") -lgcc
if ($LASTEXITCODE -ne 0) { throw "loader build failed" }
& $objcopy -O binary $loaderElf $loaderBin
if ($LASTEXITCODE -ne 0) { throw "loader objcopy failed" }

function Build-Plugin([int]$Index, [string]$ApiAsm, [string[]]$Sources) {
    # Slot 0 gets the MPF block; the optional waterfall (slot 1) is placed in
    # the free tail of the same block so the other four MPF blocks stay free
    # for the VFO snapshot buffer.
    if ($Index -eq 0) {
        $base = 0x209820C0
        $bss = 0x2098A0C0
    } else {
        $base = 0x2098F000
        $bss = 0x2098F800
    }
    $elf = Join-Path $OutDir "plugin${Index}_ftdx10.elf"
    $bin = Join-Path $OutDir "PLUGIN$Index.BIN"
    $src = $Sources | ForEach-Object { Join-Path $PSScriptRoot $_ }
    & $gcc @common -T (Join-Path $PSScriptRoot "sd_plugin.ld") `
        "-Wl,--defsym,PLUGIN_BASE=0x$('{0:X8}' -f $base)" `
        "-Wl,--defsym,BSS_BASE=0x$('{0:X8}' -f $bss)" `
        "-Wl,-Map=$(Join-Path $OutDir "plugin${Index}_ftdx10.map")" -o $elf `
        $src (Join-Path $PSScriptRoot $ApiAsm) -lgcc
    if ($LASTEXITCODE -ne 0) { throw "PLUGIN$Index build failed" }
    & $objcopy -O binary $elf $bin
    if ($LASTEXITCODE -ne 0) { throw "PLUGIN$Index objcopy failed" }
    Write-Host ("PLUGIN{0}.BIN: {1} bytes @ 0x{2:X8}, bss 0x{3:X8}" -f `
        $Index, (Get-Item $bin).Length, $base, $bss)
    return $bin
}

# 2. Plugin 0: DX spots.  Plugin 1: optional waterfall (1:1 + SCROLL).
$spotBin = Build-Plugin 0 "..\common\spot_api.S" @(
    "..\common\spot_overlay.c", "spot_plugin.c", "..\common\minilibc.c")
$wfBin = Build-Plugin 1 "..\common\spot_api.S" @("wf_plugin.c")

if (Test-Path $size) {
    Write-Host "loader:"
    & $size $loaderElf
}

$loaderLen = (Get-Item $loaderBin).Length
Write-Host ("loader.bin: {0} bytes @ 0x204259EC (limit 900)" -f $loaderLen)
if ($loaderLen -gt 900) { throw "loader exceeds the 900-byte budget" }

# 3. Patch the stock SFL with the loader.
$nm = Join-Path $Toolchain "arm-none-eabi-nm.exe"
$touchLine = & $nm $loaderElf | Select-String -Pattern 'spot_plugin_touch$'
if (-not $touchLine) { throw "loader is missing spot_plugin_touch" }
$touchAddr = [Convert]::ToUInt32((($touchLine.Line -split '\s+')[0]),16) -bor 1
$encLine = & $nm $loaderElf | Select-String -Pattern 'spot_enc_e1$'
if (-not $encLine) { throw "loader is missing spot_enc_e1" }
$encAddr = [Convert]::ToUInt32((($encLine.Line -split '\s+')[0]),16) -bor 1

$stock = Resolve-StockFirmware -Name "FTDX10_DISPLAY_V0106.SFL" -EnvVar "FTDX10_STOCK"
$patcher = Join-Path $PSScriptRoot "..\..\tools\patcher\patch_display.py"
$sfl = Join-Path $OutDir "FTDX10_DISPLAY_V0106_sd.SFL"
& $Python $patcher --model ftdx10 $stock $sfl --loader $loaderBin --touch-entry ("0x{0:X}" -f $touchAddr) --enc-entry ("0x{0:X}" -f $encAddr)
if ($LASTEXITCODE -ne 0) { throw "patcher failed" }

Write-Host ""
Write-Host "To install on the SD card:"
Write-Host "  Copy $spotBin -> I:\FTDX10\PLUGINS\PLUGIN0.BIN"
Write-Host "  Copy $wfBin   -> I:\FTDX10\PLUGINS\PLUGIN1.BIN"
Write-Host "  Copy $sfl    -> I:\FTDX10\FTDX10_DISPLAY_V0106.SFL"

if ($Install) {
    $dir = "I:\FTDX10"
    $pdir = Join-Path $dir "PLUGINS"
    if (!(Test-Path $dir)) { throw "SD path not found: $dir" }
    New-Item -ItemType Directory -Force -Path $pdir | Out-Null
    Copy-Item -Force $spotBin (Join-Path $pdir "PLUGIN0.BIN")
    Copy-Item -Force $wfBin (Join-Path $pdir "PLUGIN1.BIN")
    Copy-Item -Force $sfl (Join-Path $dir "FTDX10_DISPLAY_V0106.SFL")
    Write-Host "Installed plugins and loader SFL in $dir"
}


