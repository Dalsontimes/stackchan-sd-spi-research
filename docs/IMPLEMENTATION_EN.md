# Implementation and Porting Guide

[English README](../README.md) · [한국어 원문](IMPLEMENTATION_KO.md)

## 1. Hardware and clock negotiation

The tested CoreS3 SD SPI mapping is CS GPIO4, SCK GPIO36, MISO GPIO35 and MOSI GPIO37. GPIO35 is shared with LCD D/C. Finish LCD transfers, deassert LCD CS, switch the pin to SD MISO, and restore LCD pin configuration after SD access. Shared GPIO is an investigation target, not a proven cause of the one-bit shift.

With the studied 80MHz APB/40MHz XTAL divider configuration, a 25MHz request need not produce exactly 25MHz. Record the driver's actual frequency, not just the requested value. Verify card capability, CSD/SCR/SSR, CRC and reference sectors before switching to high-speed mode.

## 2. Core recovery code

| File | Responsibility |
|---|---|
| alignment.c/h | Bounded bit-alignment recovery with strict R1/R2 state, FF gap, FE token, payload size and CRC16. CSD/CID CRC7 and geometry are higher-layer checks. |
| stream.c/h | Maintain a bit cursor across transfer boundaries. |
| window.c/h | Stage complete blocks in scratch storage and commit only after the required checks; do not expose partial corrupted data. |
| boundary_plan.h | Determine bounded transfers around token/payload boundaries. |
| retry_policy.h | Gate retries on known decoder errors, clean stop, idle state, no commit and remaining attempts. |
| token_timer.h | Monotonic timeout per data token. |

Never disable CRC or blindly shift all responses by one bit. Do not turn an error response into a successful status. A valid CRC does not eliminate the need for command semantics and card-state validation.

## 3. Multi-block reads and termination

The production path uses CMD18 for 2–32 blocks (up to 16KiB). The 64/128-block experiments are separate diagnostic paths. Poll tokens in 16-byte chunks; boundary-safe payload transfers are limited to 514 bytes. Verify CMD12 R1 and busy release before releasing staged data.

PH108D permits at most two retries after a decoder failure only when stop/idle conditions are known and nothing has been committed. PH108G uses a 100ms monotonic token deadline, a 1s CMD18 transaction deadline and a secondary 4.1M-bit guard. Token time starts with the first polling check; this is not a precise electrical measurement. CMD17 fallback remains at 40MHz and stages the entire requested window before commit. It was not exercised on hardware in the successful endurance run. Automatic downshifting to 20MHz is not implemented.

## 4. Multi-block writes and FAT32

The modified diskio_sdmmc.c batches 2–16 data sectors and uses single-sector writes for metadata. The CMD25 path allocates its transfer buffer before issuing the command, sends FC tokens with 512-byte data and CRC16, checks the accepted response and busy release, and validates the FD stop. CMD13 status and readback comparisons are part of the verification workflow. Uncertain writes lock the write path; automatic write retry is not allowed.

A task-owner gate and attempted-sector budget limit the experimental write path. These are not a substitute for a general filesystem authorization layer. Card-specific assumptions include 125171712 sectors, FAT32 volume start 63, FAT base 95 and data start 30655. Derive and validate geometry for your own card instead of copying these values into a general driver.

## 5. Content and endurance workflows

PH108H creates a new PH108H00 directory, exclusively creates files, synchronizes, closes, renames, verifies every byte and checks EOF, stat and directory listing.

PH108I verifies the previous six files before creating PH108I00. It writes sixteen distinct 64KiB files, allowing 256 attempted sectors per scope and 4,096 total. Actual verified writes numbered 2,216 sectors including filesystem overhead. Existing directory mode is read-only; it does not resume partial writes or overwrite files.

PH108J disables the physical write test and checks all 22 files. The MIDI fixture is a minimal test track, MOD is a silent pattern and BMP is a 16×16 image. Storage integrity, not playback or display, was demonstrated.

## 6. Porting to ESP-IDF

1. Start with an isolated ESP-IDF 6.1 / Moddable CoreS3 host project and a recoverable original firmware.
2. Compare the local upstream component files against integration/sdk_reference.json. The recorded hashes identify the local SDK baseline, not necessarily every upstream release.
3. Inspect the five modified component files in integration/PH07_108G, PH07_108I or PH07_108J. Choose the read-only variant first. Compare against your SDK and port the changes selectively.
4. Add dependent C/H files under headers to the sdspi component source/include lists. Link alignment.c, stream.c and window.c. Add the esp_timer dependency and include path.
5. Make fs_workflow.h and content_fixtures.h (where present) accessible to the FatFs VFS component.
6. Build and validate the partition size before any installation. In the original research, isolated object/archive replacement was followed by relinking xs_esp32.elf, esptool elf2image and partition size validation.

The complete Moddable application, SDK, partition image and device-specific build configuration are not included. There is no one-command hardware build or flashing procedure in this repository. The historical snapshots are reference material and must be adapted to your own system.

## Research references

- ESP-IDF upstream: https://github.com/espressif/esp-idf
- Linux mmc_spi response structure (reference only; independent implementation): https://github.com/torvalds/linux/blob/master/drivers/mmc/host/mmc_spi.c
- M5Stack StackChan SD example: https://docs.m5stack.com/en/arduino/stackchan/sdcard
- ESP32-S3 sampling discussion: https://github.com/espressif/esp-idf/issues/8815

These are references recorded during the research, not a fresh verification of their current revisions.
