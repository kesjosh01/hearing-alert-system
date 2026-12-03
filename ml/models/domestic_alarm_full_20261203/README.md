# 국내 화재 경보 모델 · 2026-12-03 판정 정책

ESP32-S3 제품·LED 송신기와 PC 추론의 기본 모델은 `domestic_alarm_full_20261203`이다. [2026-12-01 모델](../domestic_alarm_full_20261201/README.md)의 Keras 체크포인트와 int8 TFLite 파일을 그대로 사용한다. 학습 자료와 모델 선택 기록은 이전 모델 문서에 있다.

| 설정 | 값 |
| --- | --- |
| 입력 | 16 kHz PCM16 모노, 1초 창, 0.5초 이동, 98 × 40 log-Mel |
| 화재 임계값 | 160점 |
| 초인종 임계값 | 162점 |
| 알림 판정 | 최근 세 창 중 두 창에서 해당 클래스가 1위이고 임계값 이상 |

PC 재생에서 화재 임계값을 190점에서 160점으로 낮췄을 때, 학습에 사용한 화재 원본 17개 중 3개에서 첫 화재 판정 창이 앞당겨졌다. 화재 전용 판정은 17/17, 학습 초인종 전용 판정은 27/27이었다. 기타 학습 구간 7개와 기존 도어락 대조군 2개에서 오알림은 없었다. 현장 녹음에서의 감지율과 오알림률은 실기기 시험에서 확인해야 한다.

`release_manifest.json`에 모델과 정책의 SHA-256을 기록했다. 이전 임계값(화재 190점, 초인종 162점)은 `HA_S3_MODEL=domestic_alarm_full_20261201`로 선택한다. PC에서 이전 정책을 쓰려면 저장소 루트에서 `python ml/training/dscnn/tools/predict_audio.py --bundle ml/models/domestic_alarm_full_20261201 --audio /path/to/recording.wav`를 실행한다.
