# 문서

| 디렉터리 | 내용 |
| --- | --- |
| [`BUILD_MANUAL.md`](BUILD_MANUAL.md) | **제작 매뉴얼**: 3D 프린팅, 트랜스미터·리시버 회로와 조립 |
| [`figures/`](figures/) | 매뉴얼용 회로도·도면·사진 |
| [`architecture/`](architecture/README.md) | 시스템 구성과 절전 통신 구조 |
| [`communication/`](communication/README.md) | S3 ↔ 수신부 이벤트 프로토콜 v1, 전송·ACK 정책, 통신 시험 로그 |
| [`ml/`](ml/README.md) | 모델 개발 현황, [통신 담당자용 모델 연결 안내](ml/MODEL_HANDOFF.md) |
| [`test_results/`](test_results/README.md) | 실험 조건·측정 결과·한계, 원본 로그(`evidence/`) |

보드별 사용법은 각 펌웨어 README([송신부 S3](../firmware/transmitter_s3/README.md), [수신부 C6](../firmware/receiver_c6/README.md))에 있습니다. 조사·계획과 실제 구현·측정 결과를 구분해 기록합니다.
