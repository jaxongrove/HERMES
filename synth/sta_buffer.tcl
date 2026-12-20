# Pre-layout stand-in for the resizer: buffer every high-fanout net (Yosys/ABC leave flop
# outputs and the reset net unbuffered, which no real flow would). Builds trees of
# sg13cmos5l_buf_8 with at most MAXFO loads per driver, using OpenSTA's netlist-edit commands.
set MAXFO 12
set nbuf 0
proc loads_of {net} {
  set l {}
  foreach p [get_pins -of_objects $net] {
    if {[get_property $p direction] == "input"} { lappend l $p }
  }
  return $l
}
proc split_net {net} {
  global MAXFO nbuf
  set loads [loads_of $net]
  while {[llength $loads] > $MAXFO} {
    set groups {}
    for {set i 0} {$i < [llength $loads]} {incr i $MAXFO} {
      lappend groups [lrange $loads $i [expr {$i + $MAXFO - 1}]]
    }
    set newloads {}
    foreach g $groups {
      incr nbuf
      set bn "stabuf_$nbuf"
      make_instance $bn sg13cmos5l_stdcell_${::sta_lib}/sg13cmos5l_buf_8
      make_net ${bn}_n
      connect_pin ${bn}_n $bn/X
      foreach p $g {
        disconnect_pin $net $p
        connect_pin ${bn}_n $p
      }
      connect_pin $net $bn/A
      lappend newloads [get_pins $bn/A]
    }
    set loads $newloads
  }
}
foreach net [get_nets *] {
  if {[get_full_name $net] == "clk"} continue
  if {[llength [loads_of $net]] > $MAXFO} { split_net $net }
}
puts "inserted $nbuf fanout buffers"
