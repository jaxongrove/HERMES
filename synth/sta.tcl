# Static timing of the synthesised HERMES netlist with OpenSTA (pre-layout).
# usage: sta -no_init -exit synth/sta.tcl   (env: CORNER=slow|typ|fast, NETLIST, WIRELOAD, PERIOD)
set corner [expr {[info exists ::env(CORNER)] ? $::env(CORNER) : "slow"}]
set netlist [expr {[info exists ::env(NETLIST)] ? $::env(NETLIST) : "build/synth/tt_um_hermes_t.v"}]
set period [expr {[info exists ::env(PERIOD)] ? $::env(PERIOD) : 16.667}]
set libs [dict create \
  slow {sg13cmos5l_stdcell_slow_1p08V_125C.lib RM_IHPSG13_1P_256x32_c2_bm_bist_slow_1p08V_125C.lib} \
  typ  {sg13cmos5l_stdcell_typ_1p20V_25C.lib  RM_IHPSG13_1P_256x32_c2_bm_bist_typ_1p20V_25C.lib} \
  fast {sg13cmos5l_stdcell_fast_1p32V_m40C.lib RM_IHPSG13_1P_256x32_c2_bm_bist_fast_1p32V_m55C.lib}]
foreach l [dict get $libs $corner] { read_liberty build/pdk/$l }
read_verilog $netlist
link_design tt_um_hermes
set ::sta_lib [dict get {slow slow_1p08V_125C typ typ_1p20V_25C fast fast_1p32V_m40C} $corner]
if {![info exists ::env(NOBUF)]} { source synth/sta_buffer.tcl }
if {[info exists ::env(WIRELOAD)]} {
  set_wire_load_mode top
  set_wire_load_model -name $::env(WIRELOAD)
}

# Clock: 60 MHz from the RP2350, ideal (pre-CTS) with uncertainty for skew + jitter.
create_clock -name clk -period $period [get_ports clk]
set_clock_uncertainty -setup 0.5 [get_clocks clk]
set_clock_uncertainty -hold 0.25 [get_clocks clk]
set_clock_transition 0.15 [get_clocks clk]
# I/O: Tiny Tapeout mux + pad path is about 10 ns round trip in total. Inputs all go
# through 2-FF synchronisers (asynchronous by design); outputs are sampled by the host or
# a device with no common clock assumption. Budget a few ns either way.
set_input_delay 4.0 -clock clk [delete_from_list [all_inputs] [get_ports clk]]
set_output_delay 4.0 -clock clk [all_outputs]
set_driving_cell -lib_cell sg13cmos5l_buf_2 [delete_from_list [all_inputs] [get_ports clk]]
set_load 0.02 [all_outputs]

puts "=== corner $corner, period $period ns, netlist $netlist ==="
if {![info exists ::env(QUIET)]} { report_checks -path_delay max -format full_clock_expanded -digits 3 -fields {fanout cap slew} }
report_checks -path_delay min -digits 3
report_wns
report_tns
report_worst_slack -max
report_worst_slack -min
report_check_types -max_slew -max_capacitance -max_fanout -violators
