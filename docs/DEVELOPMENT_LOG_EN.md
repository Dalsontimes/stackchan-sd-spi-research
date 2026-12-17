# Development Log — December 16–17, 2026

[English README](../README.md) · [한국어 원문](DEVELOPMENT_LOG_KO.md)

## December 16 — From a logical storage design to physical media

PH07.69–69C designed a 48KiB logical limit, dual files, generation numbers, checksums, bounded areas and offline backups. Physical power-loss endurance had not been verified. PH07.90 could access the 64GB card and read boot signatures but reported FR_NO_FILESYSTEM (13). An early format attempt lacked a confirmed completion response; further formatting was prohibited during later research.

## December 17 — Mounting, alignment, transfers and filesystem I/O

| Stage | Finding and limitation |
|---|---|
| 103 | Recovered boot power initialization and preserved the existing baseline. |
| 104A–D | Examined FatFs check_fs/find_volume; did not assume MBR type alone explained failure. Added BPB, FSInfo and backup VBR analysis. 104D successfully mounted and unmounted FAT32 on hardware. |
| 105 | File I/O passed at 4MHz; reference FNV checksum 28509dc5. |
| 106A/B | Requested 25MHz trial failed; verified 20MHz read baseline. Distinguished requested and actual clocks. |
| 106C/D | CMD9 CSD response failed after CMD6 high-speed switch; investigated SPI framing. |
| 106E/F | Found a unique CRC16/CRC7-valid candidate in a one-bit-shifted CSD; bounded CMD9 recovery. |
| 106G/H/I | Traced ACMD13 SSR, separated early clock changes and investigated MISO delay. Electrical cause unresolved. |
| 107 | Independent C bit-alignment engine with strict R1, token, length and CRC checks. |
| 107A/B | Integrated CMD9 and ACMD13 recovery; then encountered SCR failure. |
| 107C/C2 | Investigated ACMD51 SCR response length, waiting and register validation. |
| 107D/D2/D3 | Recovered CMD17 512-byte sectors; compared reference data across 128 sampled LBAs, three trials per LBA. Distinguished low-level success from application qualification. |
| 107E/E1/E2 | CMD18 stream, CMD12 termination, busy release and subsequent CMD17 health checks. |
| 107E3/E4/E5 | Byte fast path, multiple blocks, boundary-aware planner and error injection. |
| 107E6/E6A/B/B1/B2/B3 | Window staging, internal bounce buffers, longer CMD17 token waits and DMA boundaries. 20MHz diagnostic 64/128-block times: 41.625/81.608ms. |
| 107E6C1 | ESP ROM CRC16 equivalence test; logging-format limitation noted. |
| 107F01/02/03 | 40MHz diagnostics progressed from 4/8 to 16/32 to 64/128 blocks. Phase 0 observed at 40MHz versus phase 7 at 20MHz; cause not established. |
| 108 | 40MHz FAT32 mount and file reads; initial 128KiB read approximately 615ms excluding verification. |
| 108A | Filesystem CMD18 batching build candidate. |
| 108B | Scoped CMD24 writes, new 32KiB test file, 139/139 written sectors verified. |
| 108C | CMD25 2–16-block batching, approximately 495KiB/s for a 32KiB file excluding fsync. Write succeeded but later read failed; overall candidate rejected. |
| 108D | Up to two retries only after clean CMD12, idle and no commit. 2MiB read passed. |
| 108E | 32MiB repeated reads in 16.625988s; eight actual GAP errors recovered. |
| 108F | Increased fixed gap limit from 4,096 to 16,384 bits. Failed after 272KiB with recurrent GAP at LBA31263, first block. |
| 108G | Monotonic 100ms token limit, 1s CMD18 deadline and bounded CMD17 fallback. 64MiB in 34.201724s; 12 extended gaps accepted without retries. Fallback not triggered on hardware. |
| 108H | Six actual TXT/JSON/MIDI/MOD/BMP/BIN fixture files; 179/179 sectors verified. 32KiB write including sync: 335.873KiB/s. |
| 108I | Six prior files survived reboot. 16 × 64KiB, 1MiB written in 2.533300s and read back in 0.541918s; 2,216/2,216 sectors verified. |
| 108J | Read-only persistence check. First reset verified 22 files; second esptool no-reset bootloader connection failed. Restored 20MHz baseline. Three-reset test incomplete. |

## Lessons from failures

The 64GB capacity, partition type and shared GPIO were investigated but not established as the root cause. PH106E verified pre-switch CRC16 CC1F and recovered post-switch CRC16 1B46, with valid CRC7 and matching card structure/capacity. That does not establish the electrical cause.

PH108C demonstrates why write success must be separated from overall filesystem qualification. PH108E recovered eight errors; it was not an error-free trial. PH108F shows why merely increasing a fixed bit budget was insufficient. The successful PH108G test is repeated file reading, not a scan of 64MiB of distinct storage addresses.

PH108J proves persistence after one reset only. Cold power removal and three completed resets were not demonstrated. Repeated reset research was deprioritized in favor of application integration.

See the stage-specific JSON files in [evidence](../evidence/) for measured values. Dates reflect the research record; individual timestamps have not been reconstructed.
