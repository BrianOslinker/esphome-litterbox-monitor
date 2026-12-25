#!/bin/bash
# build_ulp.sh <source folder> <out.elf>: the ULP program as ESP-IDF builds it.
set -e
SRC=$1; OUT=$2; TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
ESP=${ESP_IDF_HOME:-$HOME/Library/Caches/esphome/idf}
IDF=$ESP/frameworks/6.1.1/components
GCC=$(ls -d "$ESP"/tools/riscv32-esp-elf/*/riscv32-esp-elf/bin/riscv32-esp-elf-gcc | tail -1)
cat > "$TMP/sdkconfig.h" <<'C'
#define CONFIG_IDF_TARGET_ESP32S3 1
#define CONFIG_IDF_TARGET_ARCH_XTENSA 1
#define CONFIG_ULP_COPROC_ENABLED 1
#define CONFIG_ULP_COPROC_TYPE_RISCV 1
#define CONFIG_ULP_COPROC_RESERVE_MEM 4096
C
INC=(-I"$TMP" -I"$SRC" -I"$IDF/ulp/ulp_riscv/ulp_core/include" -I"$IDF/ulp/ulp_riscv/shared/include"
     -I"$IDF/ulp/ulp_common/include" -I"$IDF/soc/esp32s3/include" -I"$IDF/soc/esp32s3/register" -I"$IDF/soc/include"
     -I"$IDF/esp_common/include" -I"$IDF/riscv/include")
FLAGS=(-w -Os -march=rv32imc_zicsr_zifencei -mdiv -fdata-sections -ffunction-sections)
CORE=$IDF/ulp/ulp_riscv/ulp_core
i=0
for f in "$CORE/ulp_riscv_vectors.S" "$CORE/start.S" "$SRC/ulp/battery_ulp.c" "$CORE/ulp_riscv_utils.c"; do
  o=$TMP/$(basename "$f").obj
  "$GCC" "${FLAGS[@]}" "${INC[@]}" $([[ $f == *.S ]] && echo -x assembler-with-cpp || echo -include soc/soc.h) -c "$f" -o "$o"
  OBJ+=("$o")
done
"$GCC" -E -P -x c "${INC[@]}" "$IDF/ulp/ld/ulp_riscv.ld" -o "$TMP/ulp.ld"
"$GCC" "${FLAGS[@]}" -nostartfiles -Wl,--no-warn-rwx-segments -Wl,--gc-sections "${OBJ[@]}" \
  -T "$TMP/ulp.ld" -T "$IDF/ulp/ld/esp32s3.peripherals.ld" -o "$OUT"
