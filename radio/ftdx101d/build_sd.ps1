param(
    [string]$Toolchain = "",
    [switch]$Install
)

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "..\..\tools\build\common.ps1")
$Toolchain = Resolve-ArmToolchain $Toolchain
$Python = Resolve-FtsPython
$OutDir = Join-Path $PSScriptRoot "..\..\build\ftdx101d"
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
$loaderElf = Join-Path $OutDir "loader_ftdx101d.elf"
$loaderBin = Join-Path $OutDir "loader_ftdx101d.bin"
& $gcc @common -T (Join-Path $PSScriptRoot "loader.ld") `
    "-Wl,-Map=$(Join-Path $OutDir 'loader_ftdx101d.map')" -o $loaderElf `
    (Join-Path $PSScriptRoot "loader.c") (Join-Path $CommonDir "spot_api.S") -lgcc
if ($LASTEXITCODE -ne 0) { throw "loader build failed" }
& $objcopy -O binary $loaderElf $loaderBin
if ($LASTEXITCODE -ne 0) { throw "loader objcopy failed" }

function Build-Plugin([int]$Index, [string]$ApiAsm, [string[]]$Sources) {
    $base = 0x209A20C0
    $bss = 0x209AA0C0
    $elf = Join-Path $OutDir "plugin${Index}_ftdx101d.elf"
    $bin = Join-Path $OutDir "PLUGIN$Index.BIN"
    $src = $Sources | ForEach-Object { Join-Path $PSScriptRoot $_ }
    & $gcc @common -T (Join-Path $PSScriptRoot "sd_plugin.ld") `
        "-Wl,--defsym,PLUGIN_BASE=0x$('{0:X8}' -f $base)" `
        "-Wl,--defsym,BSS_BASE=0x$('{0:X8}' -f $bss)" `
        "-Wl,-Map=$(Join-Path $OutDir "plugin${Index}_ftdx101d.map")" -o $elf `
        $src (Join-Path $PSScriptRoot $ApiAsm) -lgcc
    if ($LASTEXITCODE -ne 0) { throw "PLUGIN$Index build failed" }
    & $objcopy -O binary $elf $bin
    if ($LASTEXITCODE -ne 0) { throw "PLUGIN$Index objcopy failed" }
    Write-Host ("PLUGIN{0}.BIN: {1} bytes @ 0x{2:X8}, bss 0x{3:X8}" -f `
        $Index, (Get-Item $bin).Length, $base, $bss)
    return $bin
}

# 2. Plugin 0: DX spots.  The FTDX101D waterfall variant is not mapped yet.
$spotBin = Build-Plugin 0 "..\common\spot_api.S" @(
    "..\common\spot_overlay.c", "spot_plugin.c", "..\common\minilibc.c")

if (Test-Path $size) {
    Write-Host "loader:"
    & $size $loaderElf
}

$loaderLen = (Get-Item $loaderBin).Length
Write-Host ("loader.bin: {0} bytes @ 0x20436B00 (limit 2500)" -f $loaderLen)
if ($loaderLen -gt 2500) { throw "loader exceeds the 2500-byte budget" }

# 3. Patch the stock SFL with the loader.
$nm = Join-Path $Toolchain "arm-none-eabi-nm.exe"
$touchLine = & $nm $loaderElf | Select-String -Pattern 'spot_plugin_touch$'
if (-not $touchLine) { throw "loader is missing spot_plugin_touch" }
$touchAddr = [Convert]::ToUInt32((($touchLine.Line -split '\s+')[0]),16) -bor 1
$encLine = & $nm $loaderElf | Select-String -Pattern 'spot_enc_e1$'
if (-not $encLine) { throw "loader is missing spot_enc_e1" }
$encAddr = [Convert]::ToUInt32((($encLine.Line -split '\s+')[0]),16) -bor 1

$stock = Resolve-StockFirmware -Name "FTDX101_DISPLAY_V0151.SFL" -EnvVar "FTDX101D_STOCK"
$patcher = Join-Path $PSScriptRoot "..\..\tools\patcher\patch_display.py"
$sfl = Join-Path $OutDir "FTDX101_DISPLAY_V0151_sd.SFL"
if (!(Test-Path $stock)) { throw "stock SFL not found: $stock" }
& $Python $patcher --model ftdx101d $stock $sfl --loader $loaderBin --touch-entry ("0x{0:X}" -f $touchAddr) --enc-entry ("0x{0:X}" -f $encAddr)
if ($LASTEXITCODE -ne 0) { throw "patcher failed" }

Write-Host ""
Write-Host "To install on the SD card:"
Write-Host "  Copy $spotBin -> I:\FTDX101D\PLUGINS\PLUGIN0.BIN"
Write-Host "  Copy $sfl    -> I:\FTDX101D\FTDX101_DISPLAY_V0151.SFL"

if ($Install) {
    $dir = "I:\FTDX101D"
    $pdir = Join-Path $dir "PLUGINS"
    if (!(Test-Path $dir)) { throw "SD path not found: $dir" }
    New-Item -ItemType Directory -Force -Path $pdir | Out-Null
    Copy-Item -Force $spotBin (Join-Path $pdir "PLUGIN0.BIN")
    Copy-Item -Force $sfl (Join-Path $dir "FTDX101_DISPLAY_V0151.SFL")
    Write-Host "Installed plugins and loader SFL in $dir"
}


