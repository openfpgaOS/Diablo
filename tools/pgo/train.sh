#!/bin/bash
# tools/pgo/train.sh QSIM DATA_DIR [SCENES_DIR] : make the counter files in src/diablo/pgo again (README.txt there).
#   QSIM         app simulator (openfpgaSDK/tools/qsim with additions, see README.txt)
#   DATA_DIR     folder with DIABDAT.mpq, devilutionx.mpq and fonts.mpq
#   SCENES_DIR   one folder per scene (default: tools/pgo/scenes) with demo_0.dmo (input) and single_0.sv (save game)
set -euo pipefail
QSIM=$(realpath "$1") DATA=$(realpath "$2") APP=$(realpath "$(dirname "$0")")/diablo.app
SCENES=$(realpath "${3:-$(dirname "$0")/scenes}")
cd "$(dirname "$0")/../.."
ROOT=$PWD OUT=$PWD/.obj/diablo-train NEW=$PWD/.obj/diablo-profile.$$ JOBS=${JOBS:-6}

make -C src/diablo -j"$JOBS" PGO_TRAIN=1 "$OUT/app.elf"
play() {    # scene:mode, each scene once with the os20 sprite blitter and once with the CPU alone
    local s=${1%:*} m=${1#*:} t=${1/:/-} d
    d=$OUT/data-$t; mkdir -p "$d"
    for f in DIABDAT.mpq devilutionx.mpq fonts.mpq; do ln -sfn "$DATA/$f" "$d/$f"; done
    for f in demo_0.dmo single_0.sv; do ln -sfn "$SCENES/$s/$f" "$d/$f"; done
    QSIM_BLIT=$m "$QSIM" "$OUT/app.elf" --app "$APP" --data-dir "$d" --out "$OUT/run-$t" --quiet --max-insns 400e9 \
        --args "--diablo --timedemo --demo 0" > "$OUT/run-$t.txt" 2>&1
    python3 tools/pgo/gcda.py stream "$OUT/run-$t/console.log" "$OUT/$t.stream" "$NEW" > "$OUT/$t.units"
}
export -f play; export QSIM APP DATA SCENES OUT NEW
RUNS=()
for d in "$SCENES"/*/; do for m in lazy off; do RUNS+=("$(basename "$d"):$m"); done; done
printf '%s\n' "${RUNS[@]}" | xargs -P "$JOBS" -I{} bash -c 'play {}'
for r in "${RUNS[@]}"; do
    SDK_IMG=${SDK_IMG:-openfpgaos-diablo} SDK_DOCKERFILE=${SDK_DOCKERFILE:-$ROOT/tools/docker/Dockerfile.diablo} \
        bash tools/sdk-container.sh riscv-none-elf-gcov-tool merge-stream "$OUT/${r/:/-}.stream"
done
read -r units < "$OUT/${RUNS[0]/:/-}.units"
python3 tools/pgo/gcda.py finish "$NEW" "${#RUNS[@]}" "$units"
echo "New counter files: $NEW"
echo "Replace src/diablo/pgo/diablo-profile by this folder, then: make -C src/diablo"
