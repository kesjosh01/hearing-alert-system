# 통신 점검과 연결 표시 — 2026-12-02

브랜치 `1202_통신점검`. 사용자 관찰: 제품 펌웨어를 두 보드에 올린 뒤(S3는 5V 전원, C6는 PC USB) 시험했을 때 "C6가 S3 신호를 잘 못 잡는 것 같다". 이 문서는 보드 없이 확인한 원인 후보, 이번 변경, 실기기 확인 절차를 기록한다. **이번 작업에서는 보드를 연결하지 않았으므로 실제 원인은 확정하지 않았다.**

## 원인 후보 (코드·SDK 근거)

| # | 후보 | 근거 | 판단 |
| --- | --- | --- | --- |
| 1 | **C6 USB 로그가 부팅 15초 뒤 멈춤** | C6는 15초 뒤 자동 Light-sleep을 켠다(`HA_RX_LIGHT_SLEEP_DELAY_MS`). ESP-IDF 5.5의 ESP32-C6 `soc_caps.h`에는 `SOC_USB_SERIAL_JTAG_SUPPORT_LIGHT_SLEEP`이 주석 처리돼 있다(IDF-6395). 즉 Light-sleep 중에는 USB Serial/JTAG 통신이 유지되지 않는다. 제품 설정은 `CONFIG_USJ_NO_AUTO_LS_ON_CONNECTION=n`이라 USB가 연결돼 있어도 절전한다 | PC 화면에서 C6 로그가 끊기거나 늦게 몰려 나와, 수신이 안 되는 것처럼 보일 수 있다. **가장 유력하지만 미확인** |
| 2 | 평상시 S3 → C6 트래픽이 없음 | 기존 프로토콜에서 S3가 C6로 보내는 것은 EVENT(소리 감지 시)와 TIME_SYNC(기본 꺼짐)뿐이다. HELLO에 대한 응답이 없다 | 소리가 감지되지 않으면 C6가 S3를 "잡았다"는 증거가 Wi-Fi 접속 로그 외에는 없다. 이번에 HELLO_ACK를 추가했다 |
| 3 | S3가 소리를 판정하지 않음 | 2/3 창과 임계값(화재 190, 초인종 162)을 넘어야 송신한다. 마이크 L/R 채널이 틀리면 입력이 0에 가깝다 | `HA_DET_SCORE_LOG`로 PCM peak와 점수를 확인해야 한다. 통신 문제와 구분이 필요하다 |
| 4 | 점수 변환 오버플로 | 제품 `detector.cc`는 `lround(p*256)`을 uint8로 바꾼다. 선택 모델 출력 양자화는 scale 1/256, zero point -128(`conversion_report.json`)이라 최댓값이 255/256 → 255다 | 현재 모델에서는 넘치지 않는다. LED 빌드는 이미 clamp 처리했다. 변경하지 않음 |

C6 연결 단계에서 확인된 코드 결함은 없었다. 호스트 시험과 두 보드의 빌드가 수정 전부터 통과했다.

## 이번 변경

1. **프로토콜:** v1 `HELLO_ACK=6`(S3 → 수신부)을 추가했다. 구형 수신부는 미등록 종류로 폐기하므로 EVENT·ACK 경로는 바뀌지 않는다. [프로토콜 문서](../communication/README.md#3-전송-형식과-수신-검사)
2. **수신부 연결 감시 `ha_link`(공통 코어):** Wi-Fi IP와 최근 35초 안의 S3 응답이 모두 있어야 "연결"로 판정한다. Wi-Fi가 5초 이내로 끊겼다 붙는 것은 허용한다. 끊기면 재접속(60초마다), 5분 뒤 재시작(연속 2회까지, 알림 중에는 미룸)을 요청한다.
3. **C6:** 연결되면 "본체와 연결되었습니다"를 3초 띄운다. 끊기면 "본체와 연결이 끊겼습니다"를, 부팅 뒤 못 찾으면 "본체를 찾을 수 없습니다"를 띄우고, 연결이 돌아오거나 버튼을 누를 때까지 유지한다. 끊길 때는 짧은 진동 2회를 준다. 미연결 중에는 HELLO를 2초마다 보낸다. Wi-Fi 재접속에 backoff(최대 10초)를 넣었다. 시각·날짜는 이 화면에 넣지 않는다.
4. **S3:** HELLO마다 HELLO_ACK로 답하고, `ha_sender_set_link_callback()`과 `LINK UP/DOWN` 로그를 추가했다. LED 빌드(`s3_hardware_control`)는 연결 시 흰색 3번 깜빡임, 미연결 평상시는 호박색, 연결 평상시는 초록으로 표시한다. 파랑은 초인종 표시와 겹쳐서 쓰지 않았다. 제품 `transmitter_s3`에는 LED 드라이버가 없어 로그만 남긴다.
5. **평상시 화면:** 시계·날짜를 빼고 배터리 링과 큰 숫자 %만 표시한다(사용자 요청, 제품에 시각 출처 없음). 배터리를 측정하지 않는 기본 설정에서는 회색 "--%"가 보인다. 시계 관련 함수·옵션·날짜 글꼴을 삭제했다.
6. **플래시 도구:** `./tools/flash.sh`가 S3에 `s3_hardware_control`(LED + 소리 감지 + 통신)을 올린다. LED 없는 제품 프로젝트는 `HA_S3_PROJECT=product`로 고른다. `flash.sh --build-only s3`로 하드웨어 제어 빌드가 끝까지 되는 것을 확인했다.
7. **시험 도구:** `HA_C6_USB_LOG=1 ./tools/flash.sh c6`는 USB가 연결된 동안만 C6 Light-sleep을 막는 시험용 빌드다(`firmware/receiver_c6/sdkconfig.usb_log`).

## 보드 없이 확인한 것

| 검증 | 결과 |
| --- | --- |
| 통신 코어 PC 시험 `bash firmware/common/ha_comm/test/host/run_tests.sh` | `HA_COMM_HOST_TESTS_PASS: 799 checks, 0 failed` (기존 735). HELLO_ACK 벡터·필드 규칙, 연결 판정(응답 필요, 35초 무응답, Wi-Fi 5초 허용, 부팅 20초), 재접속 주기, 재시작 한도·알림 중 연기·연결 시 초기화 |
| UI 코어 PC 시험 `bash firmware/receiver_c6/components/ha_ui_core/test/host/run_tests.sh` | `HA_UI_HOST_TESTS_PASS: 192 checks, 0 failed` (기존 141, 시계 시험 삭제 후). 배터리만 있는 평상시 화면(위쪽에 글자 없음)과 연결 화면 3종의 띠 단위 그리기 일치, 원형 화면 안에 글자가 들어가는지, 글리프 존재 여부, 끊김 진동 패턴. 기존 글리프는 재생성 후 바이트 단위로 동일 |
| S3 판정 정책 PC 시험 | `HA_DETECTION_HOST_TESTS_PASS` (변경 없음) |
| 빌드 (ESP-IDF v5.5.5) | 모두 성공, 프로젝트 코드 경고 없음. 제품 S3 915,568 B, LED S3 933,296 B, C6 889,472 B(수정 전 887,696 B, 1MB 앱 파티션의 85%; 시계 글꼴 삭제로 연결 기능 추가분이 거의 상쇄됨). `./tools/flash.sh --build-only c6`와 `HA_C6_USB_LOG=1` 변형 모두 성공, 시험용만 `CONFIG_USJ_NO_AUTO_LS_ON_CONNECTION=y`임을 sdkconfig로 확인 |
| 화면 미리보기 | [evidence/c6_link_screens_2026-12-02.png](evidence/c6_link_screens_2026-12-02.png) |

S3 빌드는 이 작업 환경에서 Espressif 컴포넌트 레지스트리 접속이 막혀 있었다. 그래서 `esp-tflite-micro` v1.3.5와 `esp-nn` v1.5.0을 GitHub 태그에서 받아 `override_path`로 지정한 **임시 사본**에서 빌드했다. 저장소의 `dependencies.lock`·매니페스트는 바꾸지 않았다.

## 실기기 확인 절차 (미수행)

1. S3에는 LED 빌드(`s3_hardware_control`, `flash.sh` 기본), C6에는 시험용 빌드를 올린다. 도구가 칩을 읽어 보드를 구분한다.

   ```bash
   ./tools/flash.sh s3
   HA_C6_USB_LOG=1 ./tools/flash.sh c6
   ```

2. **연결:** C6 로그 `STA got IP; sending HELLO` → `LINK UP: S3 base unit answered` → `ha_ui: screen LINK_OK`. C6 화면에 "본체와 연결되었습니다"가 3초 뜬다. S3 로그 `receiver registered (new_peer)` → `LINK UP (receiver answered)`, LED 빌드는 흰색 3번 깜빡임 후 초록.
3. **15초 이후 로그 유지:** 시험용 빌드에서는 C6 로그가 계속 나와야 한다. 제품 빌드로 바꾸면 15초 뒤 끊기는지 비교한다. 후보 1의 확인이다.
4. **S3 전원 차단:** 5초 뒤 C6 "본체와 연결이 끊겼습니다" + 진동 2회. 화면이 유지되는지 본다. S3 전원을 다시 넣으면 최대 약 10초(재접속 간격) + 2초(HELLO) 안에 "연결되었습니다"가 뜨는지, 걸린 시간을 기록한다.
5. **C6 전원 차단:** S3 로그 `station left` → `LINK DOWN`, LED 호박색.
6. **알림 경로:** 화재음·초인종을 재생해 S3 `TX`, C6 `EVENT displayed`, S3 `ACK`에서 같은 순번·ID를 대조한다. 소리 판정이 없으면 `HA_DET_SCORE_LOG=y`로 PCM peak와 점수를 확인한다(후보 3).
7. **장시간:** S3를 끈 채 6분 이상 두어 C6가 5분에 한 번 재시작하는지(`LINK: no S3 for 300 s -> restarting`), 두 번 뒤 멈추는지 확인한다.

결과는 양쪽 원본 로그와 함께 이 문서에 추가한다.
