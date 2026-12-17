<#
.SYNOPSIS
指定したSTLINK-V3からSTM32G474のUIDを読み取る。
.DESCRIPTION
Windowsで指定したUSB複合デバイスを確認し、明示指定時だけ再起動する。MCUのリセットや書き込みは行わない。
.PARAMETER Serial
ST-Linkの24桁のシリアル番号。
.PARAMETER RestartUsb
管理者権限で対象のUSB複合デバイスを再起動する。-WhatIf で対象だけ確認できる。
.PARAMETER Frequency
SWDの要求周波数（kHz）。1000または400を指定する。
.PARAMETER ProgrammerPath
STM32_Programmer_CLI.exeのパス。
#>
[CmdletBinding(SupportsShouldProcess)]
param(
  [Parameter(Mandatory = $true)][ValidatePattern('^[0-9A-Fa-f]{24}$')][string]$Serial,
  [switch]$RestartUsb,
  [ValidateSet(400, 1000)][int]$Frequency = 1000,
  [string]$ProgrammerPath = ""
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
. (Join-Path $PSScriptRoot '..\..\Script\common.ps1')

# この機体で確認したUSB構成だけを扱う。デバッグやVCPの子デバイス、ハブは指定しない。
$instance = 'USB\VID_0483&PID_3754\' + $Serial.ToUpperInvariant()
$probe = Get-PnpDevice -PresentOnly -InstanceId $instance -ErrorAction SilentlyContinue
if (-not $probe) { throw "STLINK-V3 not found: $instance" }
$probe | Format-List Status, FriendlyName, InstanceId | Out-Host
if ($probe.InstanceId -ne $instance -or $probe.Class -ne 'USB') {
  throw 'Unexpected USB device. Check the ST-Link serial number.'
}

$cli = Resolve-Executable -Name 'STM32_Programmer_CLI' -ExplicitPath $ProgrammerPath -SearchRoots @(Get-CubeCLTRoots) -RelativePaths @(
  'STM32CubeProgrammer\bin\STM32_Programmer_CLI.exe', 'bin\STM32_Programmer_CLI.exe'
) -PreferSearchRoots

if ($RestartUsb) {
  if (-not $PSCmdlet.ShouldProcess($instance, 'Restart ST-Link USB device including VCP')) { return }
  $user = [Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
  if (-not $user.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'RestartUsb requires an elevated PowerShell.'
  }
  Invoke-NativeCommand -Executable "$env:SystemRoot\System32\pnputil.exe" -Arguments @('/restart-device', $instance) -FailureMessage 'USB restart failed'
  $until = [DateTime]::UtcNow.AddSeconds(10)
  do {
    Start-Sleep -Milliseconds 500
    $probe = Get-PnpDevice -PresentOnly -InstanceId $instance -ErrorAction SilentlyContinue
    if ($probe -and $probe.Status -eq 'OK') { break }
  } while ([DateTime]::UtcNow -lt $until)
  if (-not $probe -or $probe.Status -ne 'OK') { throw 'ST-Link did not return. Check USB connection.' }
}

$arguments = @('-c', 'port=SWD', "sn=$Serial", 'mode=HOTPLUG', "freq=$Frequency", '-r32', '0x1FFF7590', '0xC')
if ($PSCmdlet.ShouldProcess($Serial, 'Read STM32G474 UID via SWD Hot Plug')) {
  Invoke-NativeCommand -Executable $cli -Arguments $arguments -FailureMessage 'SWD Hot Plug failed'
}
