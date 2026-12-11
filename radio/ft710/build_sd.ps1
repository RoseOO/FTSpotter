param(
    [string]$Toolchain = "",
    [int]$Slot = -1,
    [switch]$Install
)

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "..\..\tools\build\common.ps1")
$Toolchain = Resolve-ArmToolchain $Toolchain
$Python = Resolve-FtsPython
if ($Slot -lt -1 -or $Slot -gt 1) {
    throw "Slot must be -1 (both), 0 (spot plugin) or 1 (waterfall plugin)"
}
$OutDir = Join-Path $PSScriptRoot "..\..\build\ft710"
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
$loaderElf = Join-Path $OutDir "loader.elf"
$loaderBin = Join-Path $OutDir "loader.bin"
& $gcc @common -T (Join-Path $PSScriptRoot "loader.ld") `
    "-Wl,-Map=$(Join-Path $OutDir 'loader.map')" -o $loaderElf `
    (Join-Path $PSScriptRoot "loader.c") (Join-Path $CommonDir "spot_api.S") -lgcc
if ($LASTEXITCODE -ne 0) { throw "loader build failed" }
& $objcopy -O binary $loaderElf $loaderBin
if ($LASTEXITCODE -ne 0) { throw "loader objcopy failed" }

function Build-Plugin([int]$Index, [string]$ApiAsm, [string[]]$Sources) {
    $base = 0x20920000 + $Index * 0x10000
    $bss = 0x20960000 + $Index * 0x4000
    $elf = Join-Path $OutDir "plugin$Index.elf"
    $bin = Join-Path $OutDir "PLUGIN$Index.BIN"
    $src = $Sources | ForEach-Object { Join-Path $PSScriptRoot $_ }
    & $gcc @common -T (Join-Path $PSScriptRoot "sd_plugin.ld") `
        "-Wl,--defsym,PLUGIN_BASE=0x$('{0:X8}' -f $base)" `
        "-Wl,--defsym,BSS_BASE=0x$('{0:X8}' -f $bss)" `
        "-Wl,-Map=$(Join-Path $OutDir "plugin$Index.map")" -o $elf `
        $src (Join-Path $PSScriptRoot $ApiAsm) -lgcc
    if ($LASTEXITCODE -ne 0) { throw "PLUGIN$Index build failed" }
    & $objcopy -O binary $elf $bin
    if ($LASTEXITCODE -ne 0) { throw "PLUGIN$Index objcopy failed" }
    Write-Host ("PLUGIN{0}.BIN: {1} bytes @ 0x{2:X8}, bss 0x{3:X8}" -f `
        $Index, (Get-Item $bin).Length, $base, $bss)
    return $bin
}

# 2. Plugin 0: DX spots.  Plugin 1: optional waterfall (1:1 + SCROLL).
$spotBin = $null
$wfBin = $null
if ($Slot -eq -1 -or $Slot -eq 0) {
    $spotBin = Build-Plugin 0 "..\common\spot_api.S" @(
        "..\common\spot_overlay.c", "spot_plugin.c", "..\common\minilibc.c")
}
if ($Slot -eq -1 -or $Slot -eq 1) {
    $wfBin = Build-Plugin 1 "..\common\spot_api.S" @("wf_plugin.c")
}

if (Test-Path $size) {
    Write-Host "loader:"
    & $size $loaderElf
}

$loaderLen = (Get-Item $loaderBin).Length
Write-Host ("loader.bin: {0} bytes @ 0x20425A20 (limit 2736)" -f $loaderLen)
if ($loaderLen -gt 2736) { throw "loader exceeds the 2736-byte hole" }

$nm = Join-Path $Toolchain "arm-none-eabi-nm.exe"
$menuLine = & $nm $loaderElf | Select-String -Pattern 'spot_plugin_draw_menu$'
if (-not $menuLine) { throw "loader is missing spot_plugin_draw_menu" }
$menuAddr = [Convert]::ToUInt32((($menuLine.Line -split '\s+')[0]),16) -bor 1
$ledLine = & $nm $loaderElf | Select-String -Pattern 'spot_led_mask$'
if (-not $ledLine) { throw "loader is missing spot_led_mask" }
$ledAddr = [Convert]::ToUInt32((($ledLine.Line -split '\s+')[0]),16) -bor 1
$touchLine = & $nm $loaderElf | Select-String -Pattern 'spot_touch$'
if (-not $touchLine) { throw "loader is missing spot_touch" }
$touchAddr = [Convert]::ToUInt32((($touchLine.Line -split '\s+')[0]),16) -bor 1
$encLine = & $nm $loaderElf | Select-String -Pattern 'spot_enc$'
if (-not $encLine) { throw "loader is missing spot_enc" }
$encAddr = [Convert]::ToUInt32((($encLine.Line -split '\s+')[0]),16) -bor 1
$keyLine = & $nm $loaderElf | Select-String -Pattern 'spot_key$'
if (-not $keyLine) { throw "loader is missing spot_key" }
$keyAddr = [Convert]::ToUInt32((($keyLine.Line -split '\s+')[0]),16) -bor 1

# 3. Patch the stock SFL with the loader and the 213-row waterfall ring.
$stock = Resolve-StockFirmware -Name "FT-710_DISPLAY_V0108.SFL" -EnvVar "FT710_STOCK"
$patcher = Join-Path $PSScriptRoot "..\..\tools\patcher\patch_display.py"
$sfl = Join-Path $OutDir "FT-710_DISPLAY_V0108_sd.SFL"
& $Python $patcher --model ft710 $stock $sfl --loader $loaderBin --menu-draw ("0x{0:X}" -f $menuAddr) --led-entry ("0x{0:X}" -f $ledAddr) --touch-entry ("0x{0:X}" -f $touchAddr) --enc-entry ("0x{0:X}" -f $encAddr) --key-entry ("0x{0:X}" -f $keyAddr)
if ($LASTEXITCODE -ne 0) { throw "patcher failed" }

Write-Host ""
Write-Host "To install on the SD card:"
if ($spotBin) { Write-Host "  Copy $spotBin -> I:\FT-710\PLUGINS\PLUGIN0.BIN" }
if ($wfBin)   { Write-Host "  Copy $wfBin   -> I:\FT-710\PLUGINS\PLUGIN1.BIN" }
Write-Host "  Copy $sfl    -> I:\FT-710\FT-710_DISPLAY_V0108.SFL"

if ($Install) {
    $dir = "I:\FT-710"
    $pdir = Join-Path $dir "PLUGINS"
    if (!(Test-Path $dir)) { throw "SD path not found: $dir" }
    New-Item -ItemType Directory -Force -Path $pdir | Out-Null
    if ($spotBin) { Copy-Item -Force $spotBin (Join-Path $pdir "PLUGIN0.BIN") }
    if ($wfBin)   { Copy-Item -Force $wfBin (Join-Path $pdir "PLUGIN1.BIN") }
    Copy-Item -Force $sfl (Join-Path $dir "FT-710_DISPLAY_V0108.SFL")
    Write-Host "Installed plugins and loader SFL in $dir"
}

