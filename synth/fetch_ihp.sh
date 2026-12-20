#!/bin/sh
# Download the few IHP-Open-PDK (SG13G2) views that synthesis and gate-level sim need.
set -e
D=${1:-build/pdk}
B=https://raw.githubusercontent.com/IHP-GmbH/IHP-Open-PDK/main/ihp-sg13g2/libs.ref
mkdir -p "$D"
for f in sg13g2_stdcell/lib/sg13g2_stdcell_typ_1p20V_25C.lib \
         sg13g2_stdcell/lib/sg13g2_stdcell_slow_1p08V_125C.lib \
         sg13g2_stdcell/lib/sg13g2_stdcell_fast_1p32V_m40C.lib \
         sg13g2_sram/lib/RM_IHPSG13_1P_256x32_c2_bm_bist_typ_1p20V_25C.lib \
         sg13g2_sram/lib/RM_IHPSG13_1P_256x32_c2_bm_bist_slow_1p08V_125C.lib \
         sg13g2_sram/lib/RM_IHPSG13_1P_256x32_c2_bm_bist_fast_1p32V_m55C.lib \
         sg13g2_stdcell/verilog/sg13g2_stdcell.v \
         sg13g2_stdcell/verilog/sg13g2_udp.v \
         sg13g2_sram/verilog/RM_IHPSG13_1P_256x32_c2_bm_bist.v \
         sg13g2_sram/verilog/RM_IHPSG13_1P_core_behavioral_bm_bist.v \
         sg13g2_sram/lef/RM_IHPSG13_1P_256x32_c2_bm_bist.lef; do
  [ -s "$D/$(basename $f)" ] || curl -sSfL -o "$D/$(basename $f)" "$B/$f"
done
echo "IHP views in $D"
