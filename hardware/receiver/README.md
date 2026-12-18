# 수신부(리시버) 하드웨어

손목에 차는 원형 워치형 수신부입니다. 트랜스미터(ESP32-S3)가 보낸 화재·초인종 이벤트를 Wi-Fi로 받아 원형 LCD 화면과 진동으로 알립니다. Seeed Studio XIAO ESP32-C6를 직접 설계한 원형 캐리어 PCB(receiver2, Ø38 mm)에 올리고, 3D 프린트 케이스에 넣어 20 mm 워치 스트랩으로 착용합니다.

펌웨어는 [`firmware/receiver_c6`](../../firmware/receiver_c6/README.md)에 있습니다.

## 파일

| 파일 | 내용 |
| --- | --- |
| [BOM.md](BOM.md) · [BOM.csv](BOM.csv) | 부품 목록 (PCB 실장 부품, 기판 밖 전자부품, 기구·소모품) |
| [cad/receiver_case.step](cad/receiver_case.step) | 케이스 3D 모델 (STEP) |
| [ASSEMBLY.md](ASSEMBLY.md) | 납땜 → 점검 → 펌웨어 → 케이스 출력·조립 순서 |
| [pcb/Gerber_receiver2.zip](pcb/Gerber_receiver2.zip) | receiver2 PCB 제조용 거버·드릴 파일 (EasyEDA v6.5.61에서 내보냄) |
| [pcb/receiver2_schematic.pdf](pcb/receiver2_schematic.pdf) | 회로도 (Rev 1.1) |
| [pcb/receiver2_pcb_layout.pdf](pcb/receiver2_pcb_layout.pdf) | PCB 레이아웃 |

## 사양

| 항목 | 내용 |
| --- | --- |
| MCU | Seeed Studio XIAO ESP32-C6 (내장 세라믹 안테나, 내장 충전 IC) |
| 화면 | 1.28" 원형 TFT, GC9A01, 240×240, SPI (EastRising ER-TFTM1.28-1) |
| 진동 | Ø10 코인 진동모터 DVM1027, NPN 트랜지스터 구동 |
| 입력 | 측면 버튼 1개 (YST-1112E) |
| 전원 | LiPo 3.7 V 400 mAh, XIAO USB-C로 충전 (충전 중에도 동작) |
| 통신 | 트랜스미터 SoftAP에 Wi-Fi STA로 접속, UDP ([통신 프로토콜 v1](../../docs/communication/README.md)) |
| 케이스 | PLA 3D 프린트 2피스(상판 + 뒷판), 두께 약 15.8 mm (케이스 v2 설계 기준) |

## 핀맵 (XIAO ESP32-C6)

| XIAO 핀 | GPIO | 연결 |
| --- | --- | --- |
| D0 | 0 | 배터리 분압 중간점 (ADC) |
| D1 | 1 | 측면 버튼 SW1 (반대쪽 GND) |
| D2 | 2 | 진동모터 구동 (R3 1 kΩ → Q1 베이스) |
| D3 | 21 | LCD BLK (PWM) |
| D4 | 22 | LCD CS |
| D5 | 23 | LCD DC |
| D7 | 17 | LCD RES |
| D8 | 19 | LCD SCL (SPI SCK) |
| D10 | 18 | LCD SDA (SPI MOSI) |
| 3V3 | – | LCD VCC, 진동모터 + |
| D6 / D9 / 5V | 16 / 20 / – | 미사용 |

내장 안테나만 쓰므로 RF 스위치용 GPIO3·GPIO14는 펌웨어에서 건드리지 않습니다.

## 회로 요약

- **배터리 분압:** BAT+ → R1 100 kΩ → D0 → R2 100 kΩ → GND (1:2). 펌웨어에서 측정값에 분압비와 보정 계수를 곱합니다.
- **진동모터:** D2 → R3 1 kΩ → Q1(S8050) 베이스, 이미터 GND. 3V3 → 모터 → 컬렉터. 모터와 병렬로 D1(1N4148W) 플라이백 다이오드, 캐소드가 3V3 쪽.
- **버튼:** SW1이 D1과 GND 사이. 누르면 D1이 GND로 내려갑니다.
- **LCD:** 8핀 0.5 mm FFC 커넥터(J1, 아래 접점). 케이블을 U자로 한 번 접어 디스플레이와 PCB를 위아래로 겹칩니다. 핀 헤더 대신 FFC를 써서 두께를 줄였습니다.
- **배터리:** PH2.0 2핀 커넥터(J2)를 PCB 아랫면에 달아 배터리를 교체할 수 있습니다. XIAO 뒷면 BAT 패드와는 캐리어 PCB의 구멍으로 연결합니다.

## PCB 사양 (receiver2)

| 항목 | 값 |
| --- | --- |
| 외형 | 원형 Ø38 mm |
| 층 / 두께 | 2층 / 1.6 mm |
| 최소 선폭 / 간격 | 0.2 mm / 0.152 mm |
| 비아 | 0.6 mm / 드릴 0.3 mm |
| 동박 | 양면 GND 동박 |
| 안테나 금지 구역 | XIAO 안테나 아래 12 × 9.7 mm, 양면 동박 없음 |
| DRC | 오류 0건 (EasyEDA) |

거버 zip은 일반 PCB 제작 업체(JLCPCB 등)에 그대로 업로드할 수 있습니다. 2층, 1.6 mm 두께로 주문합니다.

## 알려진 문제와 다음 리비전

receiver2로 만들어 시험하면서 찾은 문제와, 지금 쓰고 있는 우회 방법입니다.

| 문제 | 지금의 대응 | 다음 리비전(receiver3) 개선안 |
| --- | --- | --- |
| 버튼(D1)을 누르지 않았을 때 3.3 V가 아니라 약 0.5 V에 떠 있어, 디지털로 읽으면 늘 눌림으로 판정됨 | 펌웨어(2026-12-09 변경)에서 D1을 ADC로 읽어 80 mV 미만이면 눌림으로 판정 | 버튼을 D9(GPIO20)로 옮기고 3V3 외부 풀업 저항 자리 추가 |
| 진동모터를 켜고 끌 때 LCD 화면이 깨짐 | Arduino 데모에서는 SPI 클럭을 20 MHz로 낮추고 모터 전환 직후 그리기를 잠시 보류. ESP-IDF 펌웨어는 알림 화면을 그린 뒤 LCD 상태를 확인하고, 실패하면 LCD를 다시 초기화해 그림 | 3V3–GND에 10 µF 이상, FFC 커넥터 옆에 100 nF 커패시터 추가 |
| 배터리 전압 측정값이 크게 흔들림 | 펌웨어(2026-12-09 변경)에서 여러 번 측정한 값의 절삭 평균 + 5분 평균, 잔량을 5칸으로 표시 | 분압 D0–GND에 100 nF 커패시터 자리 추가 |
| 충전 중인지 알 수 없음 | 충전 상태 화면 없음 | – |
| 케이스가 상용 스마트워치보다 두꺼움 (약 15.8 mm) | – | 디스플레이 뒷면 부품을 피해 PCB 배치를 올리거나, 0.8 mm PCB로 제작 |

## 참고

- 케이스 3D 모델은 [cad/receiver_case.step](cad/receiver_case.step)에 있습니다. 출력 방법은 [제작 매뉴얼](../../docs/BUILD_MANUAL.md#13-리시버-케이스-pla)을 참고하세요.
- 진동모터 DVM1027과 배터리는 데이터시트가 없어 치수는 실측값입니다.
