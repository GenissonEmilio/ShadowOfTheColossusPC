set -euo pipefail
kind=$1
manifest="${SOTC_QA_COMPILER:-combat-kit/ShadowOfTheColossusPC/compiler}/manifest.json"
if [[ ! -f "$manifest" && -z ${SOTC_QA_COMPILER:-} ]]; then
    bundle=ShadowOfTheColossusPC-1.2.31-linux-x86_64.tar.gz
    (cd combat-kit && sha256sum -c "$bundle.sha256" && tar -xzf "$bundle")
fi
if [[ -n ${SOTC_QA_BACIA_MESH:-} ]]; then
    overrides=source/game/overrides
    runtime=source/PS2Recomp/ps2xRuntime/src
    if [[ ! -x bacia-usa || arena/native_preview.h -nt bacia-usa || arena/native_floor.h -nt bacia-usa ||
          arena/qa_placement.h -nt bacia-usa || arena/stage_resource_probe.h -nt bacia-usa ||
          arena/gaius_impact_trace.h -nt bacia-usa ||
          combat-work/gaius_blade_probe.h -nt bacia-usa || combat-work/temple_probe.h -nt bacia-usa ||
          combat-work/live_pad.cpp -nt bacia-usa ||
          combat-relink.py -nt bacia-usa ||
          "$overrides/sotc_overrides.cpp" -nt bacia-usa || "$overrides/sotc_native.cpp" -nt bacia-usa ||
          "$runtime/main.cpp" -nt bacia-usa || "$runtime/lib/host_menu.cpp" -nt bacia-usa ||
          "$runtime/lib/arena_title.h" -nt bacia-usa || "$manifest" -nt bacia-usa ]]; then
        python3 -B combat-relink.py --bacia
    fi
elif [[ ! -x combat-usa || combat-work/temple_probe.h -nt combat-usa || combat-work/temple_placement.h -nt combat-usa || combat-work/temple_spare_heap.h -nt combat-usa || combat-work/live_pad.cpp -nt combat-usa || combat-relink.py -nt combat-usa ]]; then
    python3 -B combat-relink.py
fi
export VK_DRIVER_FILES=/usr/share/vulkan/icd.d/intel_icd.x86_64.json
taskset -c 0 gamescope --backend headless --prefer-vk-device 8086:a7a8 -W 1024 -H 768 -w 1024 -h 768 -r 60 -- taskset -c 2,4,6,8 python3 -B combat-qa.py "$kind"
