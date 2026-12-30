# Trial boot rollback test image

`false_firmware.bin` is a deliberately failing test image. Its source hook is
`firmware/common/TrialFailureTest.cpp`; the normal Slot A and Slot B application
entry points call that hook, and it is enabled only when the build defines
`HEALTH_TEST_RESTART_DURING_TRIAL`.

The hook restarts only while the firmware health journal says the current image
is pending trial. It does not pick a slot or write the boot configuration. On
each restart, rBoot records one failed trial boot. After the configured maximum
of three attempts, rBoot restores the journal's previously confirmed slot. This
tests the bootloader recovery path for an application that repeatedly resets
before it can pass its health check.

The test image is intentionally based on the Slot A app variant (A label and
100 ms LED interval), but its upload destination is selected by the running
updater. The binary is intended to be usable in either slot; the test target
does not pass a flash address.

Build with the project MSYS shell:

```bash
export SMING_HOME=/c/Users/Admin/OneDrive/Desktop/esp_security/deps/Sming/Sming
export ESP_HOME=/c/Users/Admin/.platformio/packages/toolchain-xtensa
export PYTHON=/e/anaconda3/python.exe
bash scripts/build_false_firmware.sh
```

`false_firmware.bin` is the only artifact passed to `ota_uploader.py`. The
`.cfg` records the compiler/build flags, and the `.map` records linked sections
and source symbols. The source remains in the common application tree so the
test hook is reviewable and rebuildable.
