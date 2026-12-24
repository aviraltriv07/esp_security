param(
    [string]$Port = 'COM8',
    [long]$FlashSizeBytes = 4194304,
    [string]$OutputDirectory = (Join-Path $PSScriptRoot '..\backups')
)
$ErrorActionPreference = 'Stop'
$tool = Join-Path $env:USERPROFILE '.platformio\packages\tool-esptoolpy\esptool.py'
if (-not (Test-Path -LiteralPath $tool)) { throw "PlatformIO esptool.py not found: $tool" }
if ($FlashSizeBytes -le 0 -or ($FlashSizeBytes % 4096) -ne 0) { throw 'Flash size must be a positive multiple of the 4 KiB sector size.' }
New-Item -ItemType Directory -Force -Path $OutputDirectory | Out-Null
$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
$backup = Join-Path $OutputDirectory "esp8266_flash_$stamp.bin"
$sizeHex = '0x{0:X}' -f $FlashSizeBytes
python $tool --port $Port read_flash 0 $sizeHex $backup
if ($LASTEXITCODE -ne 0) { throw "esptool read_flash failed with exit code $LASTEXITCODE" }
$file = Get-Item -LiteralPath $backup
if ($file.Length -ne $FlashSizeBytes) { throw "Backup size mismatch: expected $FlashSizeBytes bytes, got $($file.Length)" }
Get-FileHash -LiteralPath $backup -Algorithm SHA256 | Format-List Algorithm,Hash,Path
Write-Output "Verified backup length: $($file.Length) bytes"
