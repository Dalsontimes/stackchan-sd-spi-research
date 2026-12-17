# Alternative firmware survey and production SD policy — 2026-12-18

## Decision / 개발 방향
40 MHz is an experimental achievement, not a production requirement. Preserve PH108J and its verified 40 MHz results unchanged. The production target is reliable FAT32 mount, file reads and writes, LCD restoration, and a usable robot. Use a conservative clock (initial candidate 4 MHz, previously tested; raise only when justified). Do not force 40 MHz or assume that a requested Arduino clock is the measured bus clock.

PH108J remains the installed, verified rollback firmware at this checkpoint. PH109B/B2/B3 failed with `TypeError: call: not a function` before physical SD initialization; all were rolled back. Latest PH108J recovery: actual driver-reported 40 MHz, 16 × 64 KiB verified in 552129 us accumulated read time, app ready, management connected. The lower-clock production firmware is a plan, not a hardware-tested result.

## Local source collection
24 upstream shallow Git checkouts verified by origin and HEAD. Dependencies/submodules, LFS payloads and release assets were not separately fetched. This is a source survey, not certification of hardware compatibility. No upstream files are republished here. Review licenses and attribution at the pinned commit before copying code.

| Repository (pinned revision) | Research focus | Top-level license/notice filenames found |
|---|---|---|
| [BrettKinny/StackChan](https://github.com/BrettKinny/StackChan/tree/806b85a6b6b3dd2bb912c3c8920ff75a4fdcf0e2) | Dotty firmware fork; dotty branch | Not found at root; review required |
| [BrettKinny/dotty-stackchan](https://github.com/BrettKinny/dotty-stackchan/tree/93cbdb6c8bbc4afd0db2db2a046da621492b630a) | self-hosted bridge | LICENSE |
| [Corvelis/stackchan-pet-fw](https://github.com/Corvelis/stackchan-pet-fw/tree/7f3c0d1848fbb1948dfafcfa07f3131188f2e6a7) | autonomous behavior / affection | LICENSE |
| [Corvelis/stackchan-pet-talk-public](https://github.com/Corvelis/stackchan-pet-talk-public/tree/ba6fa36b9a65b40f567f155fd0b878b86d0b8c25) | public companion documentation | LICENSE, NOTICE |
| [NoRi-230401/SDU-AI_StackChan2](https://github.com/NoRi-230401/SDU-AI_StackChan2/tree/93d71459122c3b0fe666bae67ca1d6601c3a0e98) | SD updater / legacy Core2 | LICENSE |
| [ciniml/stackchan-idf](https://github.com/ciniml/stackchan-idf/tree/34ad86d375646e47e25594df9b9308fdca0512dc) | native C++ / ESP-IDF | LICENSE |
| [circlemouth/Hermes-StackChan](https://github.com/circlemouth/Hermes-StackChan/tree/393a4c40da7d26f0234f47e5d1b0bc50fe613358) | SD / LCD GPIO35 coexistence | NOTICE-SANOTTS.md |
| [hijimasa/AI_StackChan_On-premises](https://github.com/hijimasa/AI_StackChan_On-premises/tree/f5d60e2e0816210cdbe59878936ed629df6e4576) | local AI | LICENSE |
| [j15marti/StackChan-GPT](https://github.com/j15marti/StackChan-GPT/tree/682909cba5ed0b202c8a091f192049f944402a33) | GPIO35 / SD settings / LCD coexistence | LICENSE, NOTICE |
| [jmeadlock/stackchan-milo](https://github.com/jmeadlock/stackchan-milo/tree/14dbadd4d7092bc662e88a4c7d135f1d48328276) | Hermes avatar | LICENSE |
| [karaage0703/stackchan-atama](https://github.com/karaage0703/stackchan-atama/tree/a0d62accffb4d4bbc759d04a1035456b8beebb80) | CoreS3 camera / Xangi firmware | LICENSE |
| [karaage0703/xangi-stackchan](https://github.com/karaage0703/xangi-stackchan/tree/bd5744246cb55fc520b8a66454b2179aba0e7697) | PSRAM / sprite cache / agent bridge | LICENSE |
| [kisaragi-mochi/stackchan-mcp](https://github.com/kisaragi-mochi/stackchan-mcp/tree/8ffa4f42d1b69483987ec1f4b8f60663e78f713d) | native gateway / camera / servos | LICENSE |
| [m5stack/StackChan](https://github.com/m5stack/StackChan/tree/1f49cfe8a7e77130f996eaeeeef251fe644f9d7e) | official firmware | Not found at root; review required |
| [m5stack/StackChan-BSP](https://github.com/m5stack/StackChan-BSP/tree/e2f3b02dbe7f28e26a02adc72bef3aa2c545e4a0) | official board drivers | LICENSE |
| [migratorywhale/stackchan-mcp](https://github.com/migratorywhale/stackchan-mcp/tree/57ed5997aabd40aca19a4b22ae55f1130a7a3963) | PCM / camera / servo API | LICENSE |
| [mongonta0716/stack-chan-tester](https://github.com/mongonta0716/stack-chan-tester/tree/0f3a7fc1013a2003f3e75a82d22630cc852a2269) | servo / SD settings | LICENSE |
| [robo8080/AI_StackChan2](https://github.com/robo8080/AI_StackChan2/tree/3022de6ab2330611c4359d74d5d4b59f422618e7) | Arduino SD / legacy Core2 reference | LICENSE |
| [stack-chan/awesome-stack-chan](https://github.com/stack-chan/awesome-stack-chan/tree/94082aca4fac9d0c2c17031469d953cb69089ffa) | ecosystem index | LICENSE |
| [stack-chan/stack-chan](https://github.com/stack-chan/stack-chan/tree/f9ae0b926377f8a68a08015152adc80b7ed3cb25) | MOD architecture / Moddable | LICENSE |
| [styles01/StackChan-OpenClaw-Hermes](https://github.com/styles01/StackChan-OpenClaw-Hermes/tree/0512d23d9af8d50e00877bbbe3d819dc6fa862ac) | agent firmware | Not found at root; review required |
| [sunkencity999/stackchan-openclaw](https://github.com/sunkencity999/stackchan-openclaw/tree/9401fffaecc02e31b96153389a6ca0a6d372eed7) | agent status / LEDs | LICENSE |
| [taranton/stackchan-gemini-firmware](https://github.com/taranton/stackchan-gemini-firmware/tree/6c00ab82134afef9bf35494fb14a83821865fdad) | SD filesystem / local memory | LICENSE |
| [tobozo/M5Stack-SD-Updater](https://github.com/tobozo/M5Stack-SD-Updater/tree/02559369aa29c7727a06640b727805c45ec1fab5) | SD app switching / compatibility | LICENSE |

## Concrete observations
- [StackChan-GPT board configuration](https://github.com/j15marti/StackChan-GPT/blob/682909cba5ed0b202c8a091f192049f944402a33/firmware/main/hal/board/config.h#L42-L47): GPIO35 is shared by LCD D/C and SD MISO. This was confirmed in the downloaded source.
- [Gemini firmware](https://github.com/taranton/stackchan-gemini-firmware/blob/6c00ab82134afef9bf35494fb14a83821865fdad/src/main.cpp#L299): Arduino SD.begin requests 25 MHz with CS GPIO4. This is a reference implementation, not a measured result on our K151.
- [Zephyr issue #115960](https://github.com/zephyrproject-rtos/zephyr/issues/115960): another developer reports successful mount, writes and reads between display frames by reclaiming GPIO35 for SPI during filesystem access and restoring display output, with a drawing mutex. This is third-party evidence, not our own test.
- Prior work's exact “AI StackChan DevCam” repository name was not resolved; camera research can begin with the verified Xangi/Atama and MCP trees. Legacy Core2 variants are reference material, not directly interchangeable K151 images.

## PH109 next candidate
1. Preserve the working image; compare exact upstream and local boot/binding paths. Avoid changing driver protocol, UI and file APIs together.
2. Prefer one native SD service with a serialized bus lease: flush LCD DMA; deassert CS lines; switch GPIO35 to input/MISO; mount or perform bounded I/O; always restore D/C output in cleanup, even on errors. Never expose an unguarded SD handle to another task.
3. Start at 4 MHz (or another conservative verified setting); retain standard card negotiation, CRC/error checks, and automatic format disabled. No boot benchmarks, synthetic tone or bulk test during ordinary boot. Allow UI and network startup when SD fails.
4. Provide actual card/mount status, requested/actual clock if reported, error code, capacity, and explicit remount. Distinguish mounted filesystem from active SPI ownership.
5. Enable writes only after review; test a new isolated directory with a small non-overwriting file and readback, then flush/close and verify remount. No raw sector writes or automatic formatting. Do not delete existing files. Test interrupted write separately with expendable media.
6. Verify face/LCD and SD coexistence, then LED, motion, camera and server-streamed voice. Performance optimization is optional and follows correctness.

## Reproduce the source survey
Use the links above or clone each repository and check out its pinned SHA. A shallow clone obtains a snapshot rather than the complete history. This document is a research record only; no new binary has been built or flashed as part of this collection.
