# Sming image-helper block diagnosis

## Exact helper and failing operation

Sming built this helper from the pinned `deps/Sming/Sming/Components/rboot/esptool2` source:

`C:\Users\Admin\OneDrive\Desktop\esp_security\deps\Sming\Sming\out\Esp8266\debug\tools\esptool2.exe`

The rBoot Makefile first needs it to convert the small stage-two bootloader ELF into a C header embedded in the main rBoot image. The failed recipe was:

```text
esptool2.exe -quiet -header <build>\rboot-stage2a.elf <build>\rboot-hex2a.h .text
```

For this build, `<build>` resolves to:

`C:\Users\Admin\OneDrive\Desktop\esp_security\deps\Sming\Sming\out\Esp8266\debug\build\rboot\1d069bfda4488f70cc98e80d35a2cc8e`

Later recipes use the same tool to package the rBoot ELF as `rboot.bin` and app ELF files as `rom0.bin`/`rom1.bin`. esptool2 is an image creator, not a serial flasher; it creates ESP8266 bootable ROM image formats and the embedded stage-two data required by rBoot. Sming's rBoot component requires it for those outputs.

## Which policy blocked it

The Windows Code Integrity Operational log contains Event IDs **3077** (enforced block) and **3033** for this exact helper and launch process. The events identify policy ID `{0283AC0F-FFF1-49AE-ADA1-8A933130CAD6}` and state the image did not meet Enterprise signing-level requirements or violated code-integrity policy. There were no matching AppLocker EXE/DLL events.

Read-only registry inspection returned `HKLM\SYSTEM\CurrentControlSet\Control\CI\Policy\VerifiedAndReputablePolicyState = 1`. Microsoft documents `1` as Smart App Control enforcement, and event 3077 is its enforced Code Integrity block event. This is Smart App Control / Code Integrity enforcement, not an ordinary AppLocker rule. Do not disable it or alter its policy for this build.

## Trusted prebuilt check

The upstream `raburton/esptool2` GitHub repository publishes source and build files but has no GitHub Releases or Packages section containing an official prebuilt Windows binary. The original author’s 2015 article links a Dropbox executable, but that is not a current repository release or a verifiable signed build. It is not being downloaded or used.

## WSL check and next action

`wsl --status` reports that Windows Subsystem for Linux is not installed, and there is no installed distro. Sming documents WSL2 as a supported Linux build route; its docs note that WSL2 does not natively access USB serial ports, which is not an issue for this build-only stage.

**Manual action needed:** from an Administrator PowerShell, install WSL2 and Ubuntu using Microsoft's `wsl --install` command, restart if Windows requests it, then launch Ubuntu once to complete the distro setup. This enables Windows features and may require a reboot, so it was not run automatically. After WSL/Ubuntu is ready, confirm in chat. Then the Basic_Ota build can be retried in Linux while leaving Smart App Control enabled.

Until then the stock sample has no completed `rboot.bin`, `rom0.bin`, or `rom1.bin`. The generated `partitions.bin` and `hwconfig.mk` remain available. No device flash was written or erased.
