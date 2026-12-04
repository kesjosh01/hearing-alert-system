# 국내 화재 경보 모델 · 2026-12-04 판정 정책

ESP32-S3 제품·LED 송신기와 PC 추론의 기본 모델은 `domestic_alarm_full_20261204`이다. [2026-12-03 모델](../domestic_alarm_full_20261203/README.md)의 Keras 체크포인트와 int8 TFLite 파일을 사용한다.

| 설정 | 값 |
| --- | --- |
| 입력 | 16 kHz PCM16 모노, 1초 창, 0.5초 이동, 98 × 40 log-Mel |
| 화재 | 최근 3개 창 중 2개에서 화재 점수 80점 이상, 순위 무관 |
| 초인종 | 연속 3개 창 모두에서 초인종이 1위이고 240점 이상 |

최종 정책의 PC 재생에서 학습에 사용한 화재 녹음 17개와 초인종 녹음 27개 모두 해당 알림만 냈다. 기타 학습 구간 7개와 기존 도어락 대조군 2개에서는 알림이 없었다. 12월 3일 정책과 비교하면 화재 5개의 첫 판정이 빨라졌고 초인종 27개의 첫 판정이 늦어졌다. 현장 오탐 음원은 이 비교에 포함되지 않았다.

`release_manifest.json`에 모델과 정책의 SHA-256을 기록했다. 이전 펌웨어 설정은 `HA_S3_MODEL=domestic_alarm_full_20261203`으로 선택한다. PC에서는 저장소 루트에서 `python ml/training/dscnn/tools/predict_audio.py --bundle ml/models/domestic_alarm_full_20261203 --audio /path/to/recording.wav`를 실행하면 이전 판정 정책을 쓴다.
