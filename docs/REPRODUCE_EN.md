# Reproduction and Safety Guide

[English README](../README.md) · [한국어 원문](REPRODUCE_KO.md)

## Host tests

From the repository root, run:

```sh
python3 tests/run_tests.py
# Optional: choose another available compiler
CC=gcc python3 tests/run_tests.py
```

The test runner compiles synthetic fixtures with strict compiler warnings. These tests verify CRC rejection, retry-gate combinations, window/gap boundaries and the monotonic token timer. They are not a hardware emulator and do not validate signal integrity.

## Suggested hardware qualification sequence

1. Use a dedicated expendable card with a verified backup. Record its geometry, supported modes, actual clock and existing firmware recovery method. Start at 20MHz and compare three reads against a reference checksum.
2. Validate CMD9, CMD13/SCR and other response framing. Do not turn off CRC or apply an unconditional bit shift. Progress through diagnostic CMD18 sizes 4/8/16/32/64/128 and check CMD12 termination and subsequent CMD17 health.
3. Mount FAT32 read-only. Verify 64MiB of repeated reads, keeping file-read time separate from hashes and diagnostic overhead. Preserve the successful read-only candidate.
4. On dedicated media, use exclusive new test paths for 32KiB and then 1MiB cumulative writes. Verify each written sector and complete file. Record whether sync, close, rename and verification are included in timing. PH108I writes 16 × 64KiB, not one 1MiB file; rename time is excluded from the accumulated write measurement.
5. Never overwrite a pre-existing test directory. Stop further writes on a failure and inspect the card separately. FAT metadata is also written; a new directory and sector budget do not guarantee protection against unexpected power loss.
6. Preserve a recoverable baseline and verify restoration. Do not use a historical snapshot as a general-purpose writable firmware. Raw card data, private backups and device-specific flashing automation are not published here.

## Acceptance targets and remaining work

| Criterion | Target | Recorded status |
|---|---|---|
| Read rate | Minimum 512KiB/s; preferred 1MiB/s | Achieved in repeated-file test |
| Write rate | Minimum 100KiB/s; preferred 256KiB/s | Achieved in scoped 1MiB cumulative write |
| Repeated read | 64MiB | Passed |
| Cumulative write | 1MiB | Passed |
| Persistence after reset | 22 files | One reset passed |
| Cold power cycles | Three | Not verified |
| Concurrent LCD/audio and SD I/O | Mixed workload | Not verified |
| File deletion and general runtime updates | Scoped safe API | Not verified |

The successful stages are separate hardware experiments. PH109 has not been qualified as a complete general-purpose write-enabled release. See [evidence guide](EVIDENCE.md) and [stage results](../evidence/).
