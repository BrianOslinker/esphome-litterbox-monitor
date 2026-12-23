#!/bin/bash
# run.sh <ulp_main.elf>: everything, in one to two minutes. Nothing is left behind.
# No device, network or installation needed; the program must be the one of this source.
set -e
ELF=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
cd "$(dirname "$0")/../../.."
OUT=$(mktemp -d); trap 'rm -rf "$OUT"' EXIT
IDF=${ESP_IDF_HOME:-$HOME/Library/Caches/esphome/idf}/frameworks/6.1.1/components
HDR=(-I. -I"$IDF/soc/esp32s3/register" -I"$IDF/soc/esp32s3/include" -I"$IDF/esp_common/include")
SIM=tools/box2/ulp_sim
CXX=(c++ -std=c++17 -O2 -Wall -Wno-unused-function -Wno-unused-variable)
"${CXX[@]}" "${HDR[@]}" $SIM/sim_test.cpp -o "$OUT/sim_test" &
"${CXX[@]}" "${HDR[@]}" -c $SIM/suite_emu.cpp -o "$OUT/suite_emu.o" &
"${CXX[@]}" "${HDR[@]}" $SIM/calibrate/calibrate.cpp -o "$OUT/calibrate" &
wait
"${CXX[@]}" -DCONFIG_ULP_COPROC_TYPE_RISCV=1 -Itools/box2/host_test/stub -I. -I$SIM $SIM/suite_on_emu.cpp "$OUT/suite_emu.o" -o "$OUT/suite"

FAILED=0
JOBS=()
job() { local name=$1; shift; "$@" > "$OUT/$name.txt" 2>&1 & JOBS+=("$!:$name"); }
finish() {
  for j in "${JOBS[@]}"; do
    wait "${j%%:*}" || { FAILED=1; echo "*** ${j#*:} FAILED"; }
    echo "--- ${j#*:}"; cat "$OUT/${j#*:}.txt"
  done
  JOBS=()
}
for s in idle cat threshold drift broken late same cut awkward not_now wrong_status wraps long_run speed no_skip; do
  job $s "$OUT/sim_test" "$ELF" $s
done
job host_suite "$OUT/suite" "$ELF"
job findings "$OUT/suite" "$ELF" findings
finish
bash $SIM/build_ulp.sh $SIM/calibrate "$OUT/calibrate.elf"
job calibrate "$OUT/calibrate" "$OUT/calibrate.elf"
job mutants python3 $SIM/mutants.py "$OUT/sim_test" "$ELF"
finish
[ $FAILED = 0 ] && echo "EVERYTHING OK (findings are printed, not failures)"
exit $FAILED
