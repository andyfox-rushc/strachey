# Program the AC701 over its on-board USB-JTAG with out/strachey_ac701.bit.
#   vivado -mode batch -source program_ac701.tcl [-tclargs path/to.bit]
set root [file normalize [file dirname [info script]]/..]
set bit  [expr {[llength $argv] > 0 ? [lindex $argv 0] : "$root/out/strachey_ac701.bit"}]
open_hw_manager
connect_hw_server
open_hw_target
set dev [lindex [get_hw_devices xc7a200t*] 0]
if {$dev eq ""} { error "no xc7a200t found on the JTAG chain: is the AC701 powered and its JTAG USB connected?" }
current_hw_device $dev
set_property PROGRAM.FILE $bit $dev
program_hw_devices $dev
puts "STRACHEY_PROGRAMMED $bit"
close_hw_manager
