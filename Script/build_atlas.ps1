# J13更新用のブート、スロット別アプリと初回導入BINを生成する。
param([switch]$Spi)
$ErrorActionPreference = 'Stop'
Set-Location (Join-Path $PSScriptRoot '..')
New-Item -ItemType Directory -Force build | Out-Null
function Invoke-AtlasBuild {
    $arguments = $args[1..($args.Count-1)]
    & $args[0] @arguments
    if ($LASTEXITCODE) { throw "Build failed: $($args[0])" }
}
$files = (Get-ChildItem Bootloader/Src/*.c).FullName
Invoke-AtlasBuild arm-none-eabi-gcc -mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard -std=gnu11 -DSTM32G474xx -O2 -g3 -Wall -Wextra -Werror -ffunction-sections -fdata-sections -IBootloader/Inc -IDrivers/CMSIS/Device/ST/STM32G4xx/Include -IDrivers/CMSIS/Include "-TBootloader/STM32G474RETX_BOOT.ld" -nostartfiles --specs=nano.specs --specs=nosys.specs "-Wl,-Map=build/atlas-boot.map,--gc-sections" startup_stm32g474xx.s @files -o build/atlas-boot.elf
Invoke-AtlasBuild arm-none-eabi-objcopy -O binary build/atlas-boot.elf build/atlas-boot.bin
$buildId = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
foreach ($slot in 0,1) {
    $d = "build/slot$slot"
    Invoke-AtlasBuild cmake --preset Release -B $d "-DATLAS_SLOT=$slot" "-DATLAS_SPI=$($Spi.IsPresent)" "-DATLAS_BUILD_ID=$buildId"
    Invoke-AtlasBuild cmake --build $d -j 8
    Invoke-AtlasBuild arm-none-eabi-objcopy -O binary "$d/4WS_MainFW.elf" "$d/app.bin"
}
Invoke-AtlasBuild python Script/atlas_factory.py
