#!/usr/bin/env bash
# Build and flash both boards using the workspace's ESP-IDF projects.
# The connected chips are identified with esptool (S3 or C6), so the right
# image always goes to the right board. Since 2026-12-02 the S3 gets
# s3_hardware_control (WS2812B LED + sound detection + the same ha_sender
# radio protocol); HA_S3_PROJECT=product selects the LED-less transmitter_s3.
set -eo pipefail

usage() {
    cat <<'HELP'
제품 펌웨어 (저장소 루트에서 실행). USB의 칩을 읽어 S3·C6를 자동 구분합니다.
  ./tools/flash.sh                         S3와 C6 자동 식별 후 두 보드 플래시
  ./tools/flash.sh s3|c6 [포트]             한 보드만 플래시 (포트 생략 시 자동 검색)
    S3에는 s3_hardware_control(LED 제어 + 소리 감지 + 통신)을 올립니다.
  HA_S3_PROJECT=product ./tools/flash.sh s3   LED 없는 제품 송신부(transmitter_s3)
  하드웨어 제어 S3는 domestic_alarm_full_20261204 모델을 고정 사용합니다.
  HA_C6_USB_LOG=1 ./tools/flash.sh c6     USB 연결 중 C6 로그가 끊기지 않는 시험용 C6
  ./tools/flash.sh --build-only [both|s3|c6]   USB 없이 빌드
  ./tools/flash.sh --monitor s3|c6 포트      플래시 후 로그 열기 (종료 Ctrl+])
HELP
}

fail() { printf '%s\n' "$*" >&2; exit 1; }

action=flash
case ${1:-} in
    -h|--help) usage; exit 0 ;;
    --build-only) action=build; shift ;;
    --monitor) action=monitor; shift ;;
esac
target=${1:-both}
port_arg=${2:-}
case "$target" in
    both) boards=(s3 c6) ;;
    s3|c6) boards=("$target") ;;
    *) usage >&2; exit 2 ;;
esac
if (( $# > 2 )) || [[ -n $port_arg && ($target == both || $action == build) ]] ||
   [[ $action == monitor && -z $port_arg ]]; then
    usage >&2; exit 2
fi

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
sdk=${IDF_PATH:-"$HOME/esp/esp-idf"}
[[ -r "$sdk/export.sh" ]] || fail "ESP-IDF의 설치 디렉터리를 IDF_PATH로 지정해 주세요."
source "$sdk/export.sh" >/dev/null
set -u

declare -A projects=([s3]=transmitter_s3/s3_hardware_control [c6]=receiver_c6)
declare -A ports=()
s3_project=${HA_S3_PROJECT:-hardware}
case "$s3_project" in
    hardware) s3_prefix=ml_s3hw; s3_label="s3_hardware_control (LED 제어 + 소리 감지 + 통신)" ;;
    product) projects[s3]=transmitter_s3; s3_prefix=ml_s3; s3_label="transmitter_s3 (LED 없음, 소리 감지 + 통신)" ;;
    *) fail "알 수 없는 HA_S3_PROJECT: $s3_project (hardware 또는 product)" ;;
esac
default_model=$(<"$root/ml/models/default_model.txt")
if [[ $s3_project == hardware ]]; then
    s3_model=$default_model
    [[ -z ${HA_S3_MODEL:-} || ${HA_S3_MODEL} == "$s3_model" ]] || \
        fail "s3_hardware_control은 ${s3_model}만 사용합니다. HA_S3_MODEL 설정을 제거하세요."
else
    s3_model=${HA_S3_MODEL:-$default_model}
fi
case "$s3_model" in
    domestic_alarm_full_20261204) s3_suffix=_domestic_alarm_full_20261204 ;;
    domestic_alarm_full_20261203) s3_suffix=_domestic_alarm_full_20261203 ;;
    domestic_alarm_full_20261201) s3_suffix=_domestic_alarm_full_20261201 ;;
    domestic_siren_20261201) s3_suffix=_domestic_siren_20261201 ;;
    native40_r06_v1) s3_suffix= ;;
    domestic_overfit_20261119) s3_suffix=_domestic_overfit ;;
    *) fail "알 수 없는 HA_S3_MODEL: $s3_model" ;;
esac
# One build dir per project and model: a CMake cache never switches projects.
s3_build=$s3_prefix$s3_suffix

c6_usb_log=${HA_C6_USB_LOG:-0}
[[ $c6_usb_log == 0 || $c6_usb_log == 1 ]] || fail "HA_C6_USB_LOG는 0 또는 1입니다."

run_idf() {
    local board=$1 build_dir=ml_c6
    local -a options=()
    shift
    if [[ $board == c6 && $c6_usb_log == 1 ]]; then
        # Separate build dir: sdkconfig defaults only apply to a fresh sdkconfig.
        build_dir=ml_c6_usb_log
        options=(-D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.usb_log")
    fi
    if [[ $board == s3 ]]; then
        build_dir=$s3_build
        options=(-D "HA_S3_MODEL=$s3_model")
    fi
    idf.py -C "$root/firmware/${projects[$board]}" -B "$root/build/$build_dir" \
        -D "IDF_TARGET=esp32$board" "${options[@]}" "$@"
}

if [[ $action == monitor ]]; then
    run_idf "$target" -p "$port_arg" monitor --no-reset
    exit
fi

if [[ $action == flash ]]; then
    if [[ -n $port_arg ]]; then
        candidates=("$port_arg")
    else
        # Both product boards use the Espressif native USB Serial/JTAG interface.
        found=$(python - <<'PY'
from pathlib import Path
from serial.tools.list_ports import comports

by_id = {p.resolve(): p for p in sorted(Path("/dev/serial/by-id").glob("*"))}
for port in sorted(comports()):
    if (port.vid, port.pid) == (0x303A, 0x1001):
        print(by_id.get(Path(port.device).resolve(), port.device))
PY
)
        [[ -n $found ]] || fail "ESP USB 보드가 없습니다. 데이터 USB 케이블로 연결하거나 ./tools/flash.sh s3 포트 또는 c6 포트로 지정하세요."
        mapfile -t candidates <<< "$found"
    fi
    for port in "${candidates[@]}"; do
        printf '칩 확인 중  %s\n' "$port"
        if ! probe=$(python -m esptool --chip auto --port "$port" --connect-attempts 2 --no-stub read_mac 2>&1); then
            printf '%s\n' "$probe" >&2
            fail "$port 칩 확인 실패. 열린 시리얼 모니터, 포트 접근 권한 및 USB 연결을 확인하세요."
        fi
        case "$probe" in
            *'Chip is ESP32-S3 '*|*'Chip is ESP32-S3-PICO-'*) board=s3 ;;
            *'Chip is ESP32-C6 '*|*'Chip is ESP32-C6FH'*) board=c6 ;;
            *) printf '대상 외 칩  %s\n' "$port"; continue ;;
        esac
        if [[ $target != both && $board != "$target" ]]; then
            [[ -z $port_arg ]] || fail "$port 칩은 $board 입니다. 요청한 $target 보드의 포트를 지정하세요."
            continue
        fi
        [[ -z ${ports[$board]:-} ]] || fail "$board 보드가 여러 대입니다. ./tools/flash.sh $board 포트로 한 대씩 지정하세요."
        ports[$board]=$port
        printf '  %s → %s\n' "$board" "$port"
    done
    for board in "${boards[@]}"; do
        [[ -n ${ports[$board]:-} ]] || fail "요청한 $board 칩을 찾지 못했습니다. 단독 플래시는 ./tools/flash.sh s3 또는 c6로 실행하세요."
    done
fi

# Build every requested project before writing to the first board.
for board in "${boards[@]}"; do
    if [[ $board == s3 ]]; then
        printf '\n[s3] %s 빌드, 모델 %s\n' "$s3_label" "$s3_model"
    else
        printf '\n[c6] 수신부 펌웨어 빌드\n'
    fi
    run_idf "$board" build
done
if [[ $action == flash ]]; then
    for board in "${boards[@]}"; do
        printf '\n[%s] %s 플래시\n' "$board" "${ports[$board]}"
        run_idf "$board" -p "${ports[$board]}" flash
        printf '[%s] 플래시 완료\n' "$board"
    done
    printf '\n로그 확인 (저장소 루트에서 보드별 터미널로 실행)\n'
    for board in "${boards[@]}"; do
        if [[ $board == s3 && $s3_project != hardware ]]; then printf 'HA_S3_PROJECT=%q ' "$s3_project"; fi
        if [[ $board == s3 ]]; then printf 'HA_S3_MODEL=%q ' "$s3_model"; fi
        if [[ $board == c6 && $c6_usb_log == 1 ]]; then printf 'HA_C6_USB_LOG=1 '; fi
        printf './tools/flash.sh --monitor %s %q\n' "$board" "${ports[$board]}"
    done
fi
