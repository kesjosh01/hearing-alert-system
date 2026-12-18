# 송신부(트랜스미터) 하드웨어

거실에 두는 스탠드형 조명입니다. INMP441 마이크로 소리를 듣고 LILYGO T7-S3(ESP32-S3)에서 화재경보·초인종을 판별해, WS2811 3 W LED 3개로 조명을 켜고 같은 결과를 리시버로 보냅니다. 5 V 3 A DC 어댑터로 상시 전원을 받습니다.

만드는 순서는 [제작 매뉴얼](../../docs/BUILD_MANUAL.md)에, 펌웨어는 [`firmware/transmitter_s3/s3_hardware_control`](../../firmware/transmitter_s3/s3_hardware_control/README.md)에 있습니다.

## 파일

| 파일 | 내용 |
| --- | --- |
| [BOM.md](BOM.md) | 부품 목록과 참고 가격 |
| [cad/transmitter_shade.step](cad/transmitter_shade.step) | 투명 PETG 조명갓 |
| [cad/transmitter_base.stl](cad/transmitter_base.stl) | PLA 베이스 (높이 242.5 mm, 중앙 기둥 포함) |
| [회로도](../../docs/figures/transmitter_circuit.png) · [조립도](../../docs/figures/transmitter_assembly_drawing.png) | 배선과 외형 치수 |

내부 산란 갓과 LED 거치 판의 별도 설계 파일은 아직 저장소에 없습니다.

## 사양

| 항목 | 내용 |
| --- | --- |
| MCU | LILYGO T7-S3 v1.1 (ESP32-S3, PSRAM 8 MB) |
| 마이크 | INMP441 I2S MEMS, L/R = GND (왼쪽 채널) |
| 조명 | WS2811 3 W 체인형 RGB LED 3개, 120° 방사형 배치 (최대 약 1.8 A) |
| 레벨 변환 | SN74AHCT125N (3.3 V → 5 V 데이터) |
| 전원 | 5 V 3 A DC 어댑터 (5.5 × 2.1 mm). T7은 USB-C로, LED·레벨 시프터는 어댑터에서 직접 공급 |
| 통신 | Wi-Fi SoftAP + UDP ([통신 프로토콜 v1](../../docs/communication/README.md)) |
| 하우징 | 투명 PETG 조명갓(Ø180 × 180 mm) + 반투명 PETG 산란 갓(약 3 mm) + PLA 상부 베이스(Ø150) + PLA 하부 커버(Ø150.75 × 24 mm, 트위스트락) |

## 핀맵 (T7-S3)

| T7-S3 | 연결 |
| --- | --- |
| GPIO4 | INMP441 SCK |
| GPIO5 | INMP441 WS |
| GPIO6 | INMP441 SD |
| 3V3 | INMP441 VDD |
| GPIO10 | SN74AHCT125N 2번 핀(1A) → 3번 핀(1Y) → 330 Ω → LED DIN |
| GND | 모든 부품 공통 접지 |

SN74AHCT125N: 1번(1OE) GND, 4·10·13번 +5V(미사용 채널 끔), 7번 GND, 14번 +5V. 14번–GND에 100 nF, LED 전원 입력단에 500~1,000 µF 전해 커패시터를 둡니다.

**T7의 5V 핀에 외부 5 V를 직접 넣지 마세요.** 보드는 USB-C로만 전원을 받습니다.

## 알려진 문제

| 문제 | 상태 |
| --- | --- |
| 투명 PETG 갓만으로는 LED 소자가 점처럼 비침 | 반투명 산란 갓을 한 겹 추가 |
| 3 W LED 교체 후에도 거실 전체에서 보기에는 밝기가 부족 | 미해결 |
| 상·하부 베이스 결합 유격 | 하부 커버 걸쇠를 ㄱ자로 수정·재출력 |
| 내부 발열 | 미측정 |
