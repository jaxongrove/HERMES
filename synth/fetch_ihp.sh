#!/bin/sh
# Download the few IHP-Open-PDK views that synthesis, STA and gate-level sim need.
# Standard cells: SG13CMOS5L (the Tiny Tapeout IHP shuttle PDK). The SRAM views come from
# sg13g2_sram, which ihp-sg13cmos5l/libs.ref/sg13cmos5l_sram links to.
set -e
D=${1:-build/pdk}
R=https://raw.githubusercontent.com/IHP-GmbH/IHP-Open-PDK/main
C=$R/ihp-sg13cmos5l/libs.ref
G=$R/ihp-sg13g2/libs.ref
mkdir -p "$D"
for f in $C/sg13cmos5l_stdcell/lib/sg13cmos5l_stdcell_typ_1p20V_25C.lib \
         $C/sg13cmos5l_stdcell/lib/sg13cmos5l_stdcell_slow_1p08V_125C.lib \
         $C/sg13cmos5l_stdcell/lib/sg13cmos5l_stdcell_fast_1p32V_m40C.lib \
         $C/sg13cmos5l_stdcell/verilog/sg13cmos5l_stdcell.v \
         $C/sg13cmos5l_stdcell/verilog/sg13cmos5l_udp.v \
         $G/sg13g2_sram/lib/RM_IHPSG13_1P_256x32_c2_bm_bist_typ_1p20V_25C.lib \
         $G/sg13g2_sram/lib/RM_IHPSG13_1P_256x32_c2_bm_bist_slow_1p08V_125C.lib \
         $G/sg13g2_sram/lib/RM_IHPSG13_1P_256x32_c2_bm_bist_fast_1p32V_m55C.lib \
         $G/sg13g2_sram/verilog/RM_IHPSG13_1P_256x32_c2_bm_bist.v \
         $G/sg13g2_sram/verilog/RM_IHPSG13_1P_core_behavioral_bm_bist.v \
         $G/sg13g2_sram/lef/RM_IHPSG13_1P_256x32_c2_bm_bist.lef; do
  [ -s "$D/$(basename $f)" ] || curl -sSfL -o "$D/$(basename $f)" "$f"
done
echo "IHP views in $D"
