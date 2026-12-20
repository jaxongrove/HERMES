# Summary STA report (sourced after synth/sta.tcl). Prints one line per check.
proc ws {args} {
  set p [lindex [eval find_timing_paths $args -group_path_count 1] 0]
  if {$p == ""} { return "n/a" }
  return [format "%.2f" [get_property $p slack]]
}
set ins [delete_from_list [all_inputs] [get_ports clk]]
puts "RESULT setup_reg2reg   [ws -path_delay max -path_group clk -from [all_registers -clock_pins] -to [all_registers -data_pins]]"
puts "RESULT reset_recovery  [ws -path_delay max -path_group asynchronous]"
puts "RESULT setup_to_sram   [ws -path_delay max -to [get_pins -hierarchical *u_mem/A_*]]"
puts "RESULT setup_in2reg    [ws -path_delay max -from $ins]"
puts "RESULT setup_reg2out   [ws -path_delay max -to [all_outputs]]"
puts "RESULT hold_all_clk    [ws -path_delay min -path_group clk]"
puts "RESULT hold_to_flops   [ws -path_delay min -path_group clk -to [get_pins -hierarchical */D]]"
puts "RESULT hold_to_sram    [ws -path_delay min -to [get_pins -hierarchical *u_mem/A_*]]"
puts "RESULT hold_in2reg     [ws -path_delay min -from $ins]"
