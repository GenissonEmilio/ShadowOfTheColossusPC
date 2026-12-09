#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."

variant=${1:?select cold, field, or legacy}
label=${2:?provide a new label for the QA profile}
[[ "$label" =~ ^[a-z0-9-]+$ ]] || exit 2
profile="qa-card-early-pool-doorway-bacia-$label"
[[ ! -e "combat-runs/$profile" ]] || exit 2
case "$variant" in
    cold) field=(SOTC_PRIVATE_BACIA_NATIVE_FIELD=1 SOTC_PRIVATE_BACIA_COLD_FIELD=1) ;;
    field) field=(SOTC_PRIVATE_BACIA_NATIVE_FIELD=1) ;;
    legacy)
        field=(SOTC_PRIVATE_BACIA_LEGACY_LOAD=1 SOTC_PRIVATE_LATE_TEMPLE=1 SOTC_PRIVATE_ENCOUNTER_PARTITION=1
               SOTC_PRIVATE_NATIVE_STAGE_ALLOC=1 SOTC_PRIVATE_ENCOUNTER_PARTITION_KIB=640
               SOTC_PRIVATE_BACIA_SYMBOLS=1 SOTC_PRIVATE_BACIA_AUDIO_GUARD=1
               SOTC_PRIVATE_BACIA_COROUTINE_GUARD=1 SOTC_PRIVATE_RESUME_NORMAL_PLAY=1
               SOTC_PRIVATE_SHRINE_ANCHOR=-291,0.75,-236)
        ;;
    *) exit 2 ;;
esac

sink="sotc_qa_bacia_${BASHPID}"
module=$(pactl load-module module-null-sink "sink_name=$sink" rate=48000 channels=2)
capture=
cleanup() {
    if [[ -n "$capture" ]]; then
        kill -INT "$capture" 2>/dev/null || true
        wait "$capture" || true
    fi
    pactl unload-module "$module"
}
trap cleanup EXIT
ffmpeg -nostdin -hide_banner -nostats -loglevel info -f pulse -i "$sink.monitor" \
    -af 'silencedetect=noise=-65dB:d=0.75,volumedetect' -f null - > "stage-evidence/$label-audio.log" 2>&1 &
capture=$!
env SOTC_QA_AUDIO_SINK="$sink" SOTC_QA_BACIA_MESH="$PWD/arena/bacia-do-basalto.textured.bmsh" \
    SOTC_QA_BACIA_COLLISION="$PWD/arena/bacia-do-basalto.complete-floor" SOTC_QA_BACIA_ARENA=1 \
    SOTC_QA_BACIA_DUEL=1 SOTC_QA_THREAD_DUMP=1 SOTC_PRIVATE_BACIA_TRACE_RESOURCES=1 \
    SOTC_QA_NATIVE_HEAP_ONLY=1 SOTC_QA_KNIGHT_NODES=1 SOTC_QA_LIVE=1 \
    SOTC_QA_STOP_VBLANK="${SOTC_QA_STOP_VBLANK:-11000}" SOTC_QA_ROUTE='' "${field[@]}" \
    "$HOME/.local/bin/codex-build" --memory-mib 1800 -- timeout -k 7s 240s \
    bash combat-run.sh "$profile" > "stage-evidence/$label-run.log" 2>&1
