# StackChan SD SPI Research — PH07

**English | [한국어](README_KO.md)**

An experimental SD-over-SPI storage stack for ESP32-S3 / M5Stack CoreS3 StackChan. This repository documents two days of hardware debugging (December 16–17, 2026), from failed FAT32 mounting and misaligned SPI responses to CRC-checked multi-block transfers and verified file I/O.

Test environment: ESP-IDF 6.1, Moddable SDK, Samsung EVO Plus 64GB card formatted as FAT32.

## Measured results

| Experiment | Hardware result |
|---|---|
| PH108G — 64MiB repeated read | **1.871 MiB/s**, 34.201724 s accumulated read time, no uncorrectable errors or retries |
| PH108H — mixed content | Six files, 35,915 bytes, 179/179 written sectors verified |
| PH108I — cumulative 1MiB write | **404.216 KiB/s**, 16 × 64KiB files, 2.533300 s accumulated write time, 2,216/2,216 written sectors verified |
| PH108I — 1MiB readback | 0.541918 s, 1.845 MiB/s |
| PH108J — persistence | 22/22 files matched after one hardware reset; second reset stopped at bootloader connection; baseline restored |

The SPI driver reported an actual 40MHz clock. This was not an oscilloscope measurement. Read and write results come from separate experiments on one card. The 64MiB test repeatedly read two small files; it was not a full-card scan. Write timing includes synchronization and close but excludes rename and unrelated setup.

## Why this research may be useful

- Strict bit-alignment recovery for shifted SD responses without disabling CRC.
- Streaming CMD18 decoding with window-wide staging and validated CMD12 termination.
- Boundary-aware transfers and a monotonic token timeout instead of a short fixed bit-count budget.
- Limited CMD25 batching with sector readback and explicit write-fault handling.
- A documented record of unsuccessful approaches, successful hardware tests and safe rollback.

## Quick start: host-only tests

Clone the repository and run the synthetic tests. Python 3 and Clang or GCC are required; an SD card or StackChan is not required.

```sh
git clone https://github.com/Dalsontimes/stackchan-sd-spi-research.git
cd stackchan-sd-spi-research
python3 tests/run_tests.py
```

The tests cover 512 retry-gate combinations, CRC rejection and no partial commit, gap/window boundaries, and the 100ms monotonic timer. They do not verify electrical behavior or card compatibility.

## Documentation

| English | 한국어 |
|---|---|
| [Development log and failure analysis](docs/DEVELOPMENT_LOG_EN.md) | [개발일지](docs/DEVELOPMENT_LOG_KO.md) |
| [Implementation and porting guide](docs/IMPLEMENTATION_EN.md) | [구현 지침](docs/IMPLEMENTATION_KO.md) |
| [Reproduction and safety guide](docs/REPRODUCE_EN.md) | [재현 및 안전](docs/REPRODUCE_KO.md) |
| [Evidence guide](docs/EVIDENCE.md) | |
| [Attribution and licensing](NOTICE.md) | |

## Repository map

| Directory | Purpose |
|---|---|
| src/core | Independent C framing, streaming/window decoder, retry and timer policy |
| tests | Runnable synthetic host tests |
| integration | Modified ESP-IDF driver snapshots for PH108G, PH108I and PH108J; supporting headers |
| history | Selected exact historical source snapshots |
| evidence | Sanitized hardware results, audit summaries, build hashes and acceptance criteria |
| licenses | Existing ESP-IDF license text |

## Scope and limitations

This is a research source repository, not a flash-ready firmware release, complete Moddable project or general-purpose write driver. The integration snapshots contain card-specific geometry and test paths. Do not flash them onto an unrelated device or run write experiments on valuable media without adapting and reviewing the code.

Cold power-loss recovery, concurrent LCD/audio operation, a general runtime write API, and actual MIDI/MOD playback and BMP display remain unverified. CMD17 fallback exists but did not trigger during the successful hardware endurance test. The three-reset qualification was not completed. Raw sector captures, device identifiers, private backups and firmware binaries are intentionally excluded.

See NOTICE.md for attribution and licensing. Public source visibility is not an additional license grant for independent research code.
