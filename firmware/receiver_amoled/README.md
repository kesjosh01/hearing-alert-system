# 서브 리시버: Waveshare ESP32-C6-Touch-AMOLED-2.06

이 폴더는 **시제품·서브용 리시버**(Waveshare ESP32-C6-Touch-AMOLED-2.06 워치)의 ESP-IDF 펌웨어입니다. `receiver/esp32` 브랜치에만 있고 `main`에는 합치지 않습니다.

메인 리시버(`firmware/receiver_c6`, XIAO ESP32-C6)와 **통신 방식은 같습니다.** S3 SoftAP에 접속해 EVENT를 받고, 알림 화면을 다 그린 뒤에 ACK를 보냅니다. **보드가 다르기 때문에** 화면, 배터리, 입력 부분은 새로 만들었습니다. `receiver_c6` 폴더는 이 브랜치에서도 건드리지 않습니다. 그래서 나중에 `main`의 통신 수정을 받아와도 충돌이 나지 않습니다.

![화면 미리보기](ui_screens_2026-12-02.png)

## 메인 리시버와 다른 점

| 항목 | 메인 리시버 (XIAO C6) | 서브 리시버 (이 폴더) |
| --- | --- | --- |
| 화면 | GC9A01 240×240 원형 LCD, SPI | **CO5300 AMOLED 410×502**, QSPI 4선. 화면을 새로 디자인함 |
| 진동 | 코인 모터 | **없음** (화면만 사용) |
| 버튼 | D1 버튼 | **BOOT 버튼(GPIO9)**: 시계 표시, 알림 끄기 |
| 터치 | 없음 | **FT3168 터치**: 시계 표시만. 알림은 끄지 않음 |
| 배터리 | GPIO0 분압 회로를 ADC로 측정 | **AXP2101 PMU**(I²C)에서 전압과 충전 여부를 읽음. %는 전압으로 계산(3.50 V = 0 %, 4.20 V = 100 %). PMU의 %는 19%에 고정돼 있어서(watch_test) 로그에만 남김 |
| 안테나 | RF 스위치(GPIO3·14) 설정 | 설정 없음. **GPIO3은 화면 데이터선**이라 `ha_receiver`에서 RF 스위치 코드를 뺐음 |
| 플래시 | 4MB | 16MB (앱 영역 1.5MB 설정) |

## 동작

| 상황 | 화면 | 터치 | BOOT 버튼 | 끝나는 조건 |
| --- | --- | --- | --- | --- |
| 대기 | 꺼짐 (DISPOFF + 슬립) | 시계 10초 | 시계 10초 | — |
| 시계 | 연결 상태, 날짜, 시각, 배터리, 충전 중 | 끄기 | 끄기 | 10초 |
| 초인종 | 남색, 노란 벨, "초인종", 흰 테두리 깜빡임 | **무시** | 끄기 | 15초 |
| 화재 | 빨강/검정 깜빡임, 경고 표지, "긴급" | **무시** | 끄기 | 60초 |
| 화재 중 초인종 | 화재 화면 + 오른쪽 위 벨 배지 | **무시** | 끄기 | 화재와 같음 |
| 배터리 부족 | 배터리 그림, "배터리 부족 / 충전하세요" | 끄기 | 끄기 | 1분, 부족한 동안 5분마다 다시 |
| 본체 연결됨 | 초록 체크 | 끄기 | 끄기 | 3초 |
| 본체 연결 끊김 / 찾을 수 없음 | 주황 "!" | 끄기 | 끄기 | 1분 |

- 부팅하면 시계 화면을 10초 띄웁니다. 화면이 켜지는지 보는 자체 점검용입니다.
- 알림은 시계 화면이나 안내 화면을 바로 덮어씁니다. 알림 중에는 연결 안내와 배터리 부족 화면이 뜨지 않습니다. 대신 시계 화면에 현재 연결 상태가 항상 표시됩니다.
- 알림 우선순위(화재 > 초인종)와 ACK 규칙은 메인 리시버와 같습니다.
- 시각은 S3가 보내는 TIME_SYNC로 맞춥니다. 받기 전에는 "--:-- / 시간 없음"이 나옵니다.

## 핀 (회로도 V1.0, Waveshare `docs/hardware.md`)

| 기능 | GPIO | Kconfig |
| --- | --- | --- |
| AMOLED QSPI CLK / D0–D3 / CS / RESET | 0 / 1–4 / 5 / 11 | `HA_DISP_GPIO_*` |
| I²C SDA / SCL (터치, AXP2101 공용) | 8 / 7 | `HA_UI_GPIO_I2C_*` |
| 터치 INT / RESET | 15 / 10 | `HA_UI_GPIO_TOUCH_*` |
| BOOT 버튼 (누르면 LOW) | 9 | `HA_UI_GPIO_BUTTON` |
| 스피커 앰프 enable (항상 LOW) | 6 | `HA_UI_GPIO_PA_CTRL` |

PWR 키(GPIO18, AXP2101 PWRON)는 쓰지 않습니다. 길게 누르면 PMU가 전원을 끕니다.

## 구성

| 경로 | 내용 |
| --- | --- |
| `main/main.c` | 앰프 끄기 → `ha_receiver_start()` → `ha_ui_start()` |
| `components/ha_receiver/` | `receiver_c6`의 것(main `03e0336`)을 복사함. **XIAO RF 스위치 코드만 제거** |
| `components/ha_display/` | CO5300 QSPI 드라이버. 프레임 버퍼 없이 16줄(13KB) 버퍼 2개로 그려 보냄. 다 보낸 뒤에 반환하고, 그 뒤에 ACK |
| `components/ha_board/` | I²C 버스, AXP2101(배터리), FT3168(터치), 앰프 끄기 |
| `components/ha_ui_core/` | ESP-IDF 없이 도는 순수 C. 상태 머신(터치/버튼 규칙, 안내 화면), 화면 9종, 글꼴, 시계 문자열. PC 시험 `test/host/run_tests.sh` |
| `components/ha_ui/` | UI 작업, 알림 전달, 화면 감시(`ui_guard`), 버튼·터치 입력(라이트 슬립에서 깨우기 포함), 배터리 측정, Kconfig |
| `../common/ha_comm/` | 프로토콜과 연결 감시 공통 코어 (메인과 같이 씀) |

## 빌드와 올리기

```bash
# 레포 최상위에서
idf.py -C firmware/receiver_amoled -B firmware/receiver_amoled/build build
idf.py -C firmware/receiver_amoled -B firmware/receiver_amoled/build -p COM? flash monitor
```

- ESP-IDF v5.5.5 기준입니다. 빌드 결과물은 `receiver_amoled/build/`에만 생겨서 `receiver_c6` 빌드와 섞이지 않습니다.
- 처음 올릴 때 업로드가 안 되면 BOOT를 누른 채 RESET을 눌러 다운로드 모드로 들어갑니다.
- 공장 펌웨어 백업은 `C:\capstone\리시버(시제품)\watch_backup\factory_backup.bin`에 있습니다.
- S3 없이 화면만 보려면 menuconfig에서 `HA_UI_DEMO_BUTTON_CYCLE`(BOOT로 대기 → 초인종 → 화재 → 대기)과 `HA_UI_DEMO_BUILD_TIME`(빌드 시각으로 시계 표시)을 켭니다.

## 화면 글꼴

`ha_ui_core/tools/gen_font.py`가 NanumSquareRound Bold(OFL-1.1)에서 화면에 쓰는 글자만 뽑아 `src/ha_font_data.c`를 만듭니다. 크기는 150px(긴급), 108px(초인종), 136px(시각), 54px(제목), 36px(본문)입니다. 화면에 새 글자를 넣으면 `GLYPH_SETS`에 추가하고 다시 실행합니다.

## 확인 상태 (2026-12-02)

**확인함**
- PC 시험: 화면·상태 머신 303개, 통신 코어 799개 모두 통과
- ESP-IDF v5.5.5 빌드: 기본 설정, 시연 설정 모두 경고 없이 성공. 앱 크기 약 0.97MB

**실물에서 확인할 것**
- [ ] 화면이 나오는지, 색(RGB 순서)과 위치(열 오프셋 22)가 맞는지. 틀리면 `HA_DISP_X_OFFSET`, `MADCTL`을 조정
- [ ] 끄기(슬립) → 켜기 때 이전 화면이 번쩍이지 않는지
- [ ] BOOT 버튼, 터치 INT(GPIO15)로 라이트 슬립에서 깨어나는지
- [ ] 터치가 한 번에 한 번만 잡히는지 (손을 대고 있어도 반복되지 않는지)
- [ ] AXP2101 배터리 전압·충전 표시가 `watch_test` 시리얼 값과 같은지, 전압으로 계산한 %가 자연스러운지
- [ ] S3와 연결, 알림, ACK (S3 로그에서 ACK 확인)
- [ ] 대기 전류 (화면 슬립 + 터치 모니터 모드 + Wi-Fi 절전)
