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

`false_firmware.bin` is the boot-attempt rollback image. Its signed package
sidecars are `firmware/tests/rollback/false_firmware.manifest` and
`false_firmware.sig`. The `.build.cfg` records compiler flags, and the `.map`
records linked sections and source symbols. It can be sent to either inactive
slot because the updater chooses the destination at runtime. Do not use this
image as normal firmware.

Other runtime health test packages can be built with
`scripts/build_health_test_firmware.sh`:

```bash
bash scripts/build_health_test_firmware.sh never-confirm
bash scripts/build_health_test_firmware.sh wifi-unavailable
bash scripts/build_health_test_firmware.sh init-failure
bash scripts/build_health_test_firmware.sh progress-stall
bash scripts/build_health_test_firmware.sh service-failure
```

Each command creates a `.bin`, `.build.cfg`, and `.map` in this directory, then
restores the normal Slot A build outputs. Sign each test image with a unique,
nonzero build ID before upload, for example:

```powershell
python sign_firmware.py firmware/tests/rollback/never-confirm.bin `
  --private-key keys/dev_firmware_signing_private.pem --build-id 539366112
```

The generated `.manifest` and `.sig` sidecars are required by the signed OTA
uploader. `never-confirm` and `wifi-unavailable` use a 20-second test-only
confirmation deadline. `progress-stall` uses a 10-second progress deadline.
`service-failure` keeps Wi-Fi and OTA running but forces the required-service
health callback to fail. `wifi-unavailable` simulates a missing Wi-Fi health
signal by not starting the service that reports station connectivity; it is not
a real access-point outage test.

These test hooks are enabled only by build macros and are absent from normal
builds. A passing fault test means the previous confirmed slot recovered; it
does not mean the test image itself is usable.
