# StackChan SD SPI Research — PH07 (2026-12-16~17)

**[English](README.md) | 한국어**

ESP32-S3 / M5Stack CoreS3 StackChan, ESP-IDF 6.1, Moddable SDK, Samsung EVO Plus 64GB FAT32 카드에서 진행한 SD SPI 통신 및 파일 입출력 연구 기록이다.

**40MHz 드라이버 보고 클럭에서 64MiB 반복 읽기 1.871MiB/s, 1MiB 누적 파일 쓰기 404.2KiB/s를 실기 검증했다.** 6종의 시험 콘텐츠 저장과 재부팅 후 22개 파일 보존도 확인했다. 40MHz는 오실로스코프 실측이 아닌 드라이버의 실제 주파수 보고값이다. 이 저장소는 연구 소스이며 완성 펌웨어, 모든 SD 카드에 대한 보증 또는 범용 쓰기 드라이버가 아니다.

| 시험 | 결과 |
|---|---|
| PH108G 64MiB 반복 읽기 | 34.201724초 순수 파일 읽기, 1.871MiB/s, 오류 0 |
| PH108H 6종 콘텐츠 | 35,915B, 179/179 기록 섹터 비교 성공 |
| PH108I 1MiB 쓰기 | 16×64KiB, 2.533300초, 404.216KiB/s, 2,216/2,216 섹터 검증 |
| PH108I 1MiB 재읽기 | 0.541918초, 1.845MiB/s |
| PH108J 재부팅 | 1회 22/22 파일 일치; 2회차 부트로더 연결 실패, 안전판 복구 |

- [개발일지 및 실패 분석](docs/DEVELOPMENT_LOG_KO.md)
- [구현 원리와 이식 지침](docs/IMPLEMENTATION_KO.md)
- [재현 시험과 안전 원칙](docs/REPRODUCE_KO.md)
- [Evidence guide](docs/EVIDENCE.md)
- [Source and licensing](NOTICE.md)

## Repository layout
- src/core: independent C framing, stream/window decoder, transfer and retry policy.
- tests: synthetic host tests, runnable without SD hardware.
- history: selected exact historical source snapshots.
- integration: ESP-IDF driver snapshots for G/I/J and required headers. They are not a standalone ESP-IDF project.
- evidence: allowlisted summaries of local physical results and independent diagnostic audits. Raw sector captures, device IDs, personal paths, firmware binaries and private backups are deliberately omitted.

## Quick host tests

Run `python3 tests/run_tests.py` with Clang or GCC available.

## English summary

A bounded SD SPI bit-alignment and CRC-checked multi-block recovery study. The observed one-bit CSD shift was recoverable using strict framing and CRC, not a global shift workaround. Timer-based token waiting replaced a short fixed bit budget. Full-window staging and validated CMD12 termination prevent partial commit. CMD25 writes are bounded, verified by readback, and deliberately limited to dedicated test paths. The read-only 64MiB, scoped 1MiB write and one reboot persistence successes are separate experiments, not a universal release qualification. Cold power cycles, concurrent LCD/audio and a general safe runtime write API remain open.
