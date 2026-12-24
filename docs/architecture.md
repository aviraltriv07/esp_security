# Architecture and build foundation

## Selected framework

Use Sming 6.2.0 with its integrated rBoot component. A normal PlatformIO Arduino image is not automatically linked for rBoot. PlatformIO stays installed and is not replaced.

The official source is pinned at `deps/Sming` tag `6.2.0`. The build dependencies initialized for the sample include the ESP8266 NONOS SDK, rBoot, esptool2, ESP8266 networking, and the sample's C/C++ components.

## Environment findings

- Git 2.55.0
- Python 3.14.6
- MinGW GNU Make 3.81 at `C:\MinGW\msys\1.0\bin\make.exe`
- PlatformIO Core 6.2.0
- PlatformIO LX106 GCC 10.3.0 package at `%USERPROFILE%\.platformio\packages\toolchain-xtensa`
- Sming was not installed before this step. Sming 6.2.0 source is now in `deps\Sming`.
- CMake, Ninja, and 7-Zip are not on PATH. Sming's documented Windows installer checks for these along with Python, MinGW and Git. The sample build was invoked directly with the available Make/compiler rather than running the system-wide Chocolatey bootstrap. Environment variables were temporary to that build process; PlatformIO was left in place.

Official Windows installation instructions: [Sming Windows installation](https://sming.readthedocs.io/en/stable/getting-started/windows/index.html). That installer is system-level: it uses an administrative bootstrap for dependencies, then asks for a regular shell to install Sming toolchains. Sming's ESP8266 toolchain installer targets ESP Quick Toolchain GCC 10.3.0. The existing PlatformIO compiler is GCC 10.3.0, and it compiled Sming framework components in this attempt.

## Stock sample build attempt

The official `deps\Sming\samples\Basic_Ota` sample uses `HWCONFIG := ota` and its official `ota.hw`/`spiffs-two-roms` configuration. The generated `out\Esp8266\debug\hwconfig.mk` and `firmware\partitions.bin` exist.

Build invocation used:

```powershell
$Repo = 'C:\Users\Admin\OneDrive\Desktop\esp_security\deps\Sming'
$env:SMING_HOME = Join-Path $Repo 'Sming'
$env:ESP_HOME = "$env:USERPROFILE\.platformio\packages\toolchain-xtensa"
$env:C_INCLUDE_PATH = Join-Path $env:ESP_HOME 'include'
$env:CPLUS_INCLUDE_PATH = $env:C_INCLUDE_PATH
$env:Path = "C:\MinGW\msys\1.0\bin;$env:ESP_HOME\bin;$env:Path"
make -j2 'SHELL=/C/MinGW/msys/1.0/bin/sh.exe' `
  'XTENSA_TOOLS_ROOT=C:/Users/Admin/.platformio/packages/toolchain-xtensa/bin' `
  'MAKE=/C/MinGW/msys/1.0/bin/make.exe' `
  'RBOOT_BIG_FLASH=1'
```

The first successful compile pass reached rBoot image generation. Windows Application Control blocked the newly built `Sming\out\Esp8266\debug\tools\esptool2.exe`; PowerShell reported that an Application Control policy blocked the file. The ROM-generation step therefore stopped. No `rboot.bin`, `rom0.bin`, or `rom1.bin` was produced. Do not try to disable or bypass that policy. An approved build environment or an administrator-approved Sming helper is required to complete this stage.

The Windows MinGW awk on this machine treats `0x00102000` as zero in Sming's `RBOOT_BIG_FLASH` comparison. The generated configuration showed `RBOOT_BIG_FLASH=0`, which is wrong for the `0x102000` ROM. Build commands must explicitly pass `RBOOT_BIG_FLASH=1` and the resolved configuration must be checked before accepting artifacts.

## Slot and selection behavior

The official Sming rBoot API available in the checked-out source includes:

- `rboot_get_current_rom()` for the running ROM index.
- `rboot_get_config()` to read configured ROM addresses and count.
- `rboot_set_current_rom(index)` to select the next ROM and persist the rBoot configuration.

The later UART manager should use the active index, select the other configured address, and only call `rboot_set_current_rom()` after all transfer and readback checks pass. Sming's `Ota::RbootUpgrader` demonstrates the supported rBoot/partition mapping. No UART updater is implemented in this foundation step.

## LED variants

Firmware A/B have not been added yet because the required stock rBoot sample did not produce a complete image. Once approved build helper execution is available, keep the exact same slot/link configuration and build two separate app variants (fast and slow blink). With these slots at matching offsets in adjacent 1 MiB windows, both app variants use the same linker address; rBoot big-flash support handles the second bank.
