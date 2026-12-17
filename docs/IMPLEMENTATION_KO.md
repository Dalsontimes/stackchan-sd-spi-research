# 구현 지침

## 1. 하드웨어 / 버스
CoreS3 SD SPI: CS GPIO4, SCK GPIO36, MISO GPIO35, MOSI GPIO37. GPIO35는 LCD D/C와 공유한다. LCD 전송 완료·CS 해제 후 SD MISO 모드 전환, 종료 후 LCD 핀 복구가 필요하다. 이 공유가 관측된 1비트 오류의 확정 원인이라는 뜻은 아니다. 80MHz APB/40MHz XTAL 분주에서 요청 25MHz가 그대로 생성되지 않을 수 있으므로 실제 드라이버 보고값을 기록한다. 고속 전환 전 CSD/SCR/SSR/CRC/기준 섹터를 검증하고 CMD6의 카드 지원 여부를 확인한다.

## 2. 복원 엔진
alignment.c/h: R1/R2의 상태, FF gap, FE token, 정확한 길이, CRC16을 함께 검증하는 독립 파서. CSD/CID CRC7 및 geometry는 별도 상위 검증. 임의 비트 시프트를 모든 응답에 적용하거나 CRC를 끄지 않는다. 오류 응답을 정상 응답으로 위조하지 않는다. stream.c/h: 전송 경계를 가로질러 bit cursor 유지. window.c/h: 모든 블록을 scratch에 넣고 CRC/길이/종료 조건 충족 후 일괄 commit. 실패 시 부분 데이터 전달 금지.

## 3. CMD18와 CMD12
2~32블록 생산 읽기, 최대 16KiB; 진단 경로의 64/128 블록과 분리한다. 토큰 polling 16B, payload boundary-safe 최대 514B. CMD12 R1과 busy release 검증. 종료 상태가 불명확하면 재시도/대체 읽기를 하지 않는다. retry_policy.h: 최대 2회, decoder error + clean stop + idle + not committed 조건. 108G token_timer.h: 단조 시간 100ms/block token, 1초 CMD18 전체 제한, 4.1M bit 보조 가드. 시간 측정은 첫 polling 확인부터이며 정확한 토큰 종료 시각과 다를 수 있다. CMD17 fallback은 같은 40MHz, 완전 scratch staging 후 commit; 실기 발동은 아직 관측되지 않았다. 20MHz 자동 하향 전환은 미구현.

## 4. CMD25 및 FAT32
diskio_sdmmc.c: 2~16 데이터 섹터 배치, 메타데이터는 단일 쓰기; 모든 기록을 읽어 비교. CMD25 토큰 FC, payload512 + CRC16, data response accepted, busy 해제, FD 종료를 확인. CMD25 수신 버퍼는 명령 전에 할당. 불확실한 전송은 쓰기 잠금, 자동 쓰기 재시도 금지. CMD13 상태 확인. 드라이버의 task-owner gate 및 attempted-sector budget은 보호막이지만 범용 파일 경로 보호를 대체하지 않는다. 본 연구의 카드 전용 geometry/LBA 제한(125171712 sectors, FAT32 start63, FAT base95, data start30655)은 이식 시 실제 BPB로 다시 설계해야 한다.

## 5. 콘텐츠와 내구성
108H: 신규 PH108H00 폴더, exclusive create, fsync, close, rename, 재읽기와 EOF/stat/list. 108I: 기존 6개 먼저 검사, 새 PH108I00에 16×64KiB; 각 256섹터 budget, 총 4096 attempted sectors 상한; 실제 2216 기록 검증. 기존 폴더가 있으면 쓰지 않고 읽기만 한다. 108J: 물리 쓰기 테스트 비활성, 22개 파일 재검증. MIDI는 최소 시험 트랙, MOD는 무음 패턴, BMP는 16×16 시험 이미지; 재생/표시는 검증하지 않았다.

## 6. ESP-IDF 이식
integration/PH07_108G, I, J는 각각 실제 시험에 사용한 수정 소스 스냅샷이다. sdk_reference.json의 로컬 SDK 기준 SHA와 본인의 SDK를 대조한다. ESP-IDF 6.1 및 Moddable CoreS3 호스트 프로젝트가 필요하다. 다섯 파일을 동일 상대 경로에 놓고 headers의 의존 C/H를 esp_driver_sdspi의 component source/include에 추가한다. fs_workflow.h/content_fixtures.h는 fatfs VFS include에 추가한다. esp_timer 의존성 및 include를 명시한다. alignment.c/stream.c/window.c가 링크되도록 CMake component source 목록에 추가한다. 실제 연구에서는 격리된 object/archive 교체 후 기존 xs_esp32.elf를 다시 링크하고 esptool elf2image와 partition size 검사를 수행했다. 이 저장소에는 Moddable 앱, SDK 전체, 기존 flash partition, 기기별 빌드 설정이 없으므로 복사만으로 동작하는 완제품이 아니다. 원본 보존, diff 및 새 프로젝트에서 단계적으로 이식하는 것을 권장한다.

참고: ESP-IDF upstream https://github.com/espressif/esp-idf ; Linux mmc_spi 응답 구조 참고 https://github.com/torvalds/linux/blob/master/drivers/mmc/host/mmc_spi.c (독립 구현); M5Stack StackChan SD 예제 https://docs.m5stack.com/en/arduino/stackchan/sdcard ; S3 sampling discussion https://github.com/espressif/esp-idf/issues/8815 . 링크는 연구 당시 기록의 참고자료이며 현재 버전을 별도로 재확인하지 않았다.
