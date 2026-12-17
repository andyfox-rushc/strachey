# Non-project Vivado build of the Strachey overlay for the AC701.
#   vivado -mode batch -source build_ac701.tcl -tclargs [NPE] [CLK_MHZ] [BAUD]
# Run from a directory containing rtl/ and vivado/ (fpga/Makefile does this).
set npe     [expr {[llength $argv] > 0 ? [lindex $argv 0] : 16}]
set clk_mhz [expr {[llength $argv] > 1 ? [lindex $argv 1] : 80}]
set baud    [expr {[llength $argv] > 2 ? [lindex $argv 2] : 115200}]
set part    xc7a200tfbg676-2
set root    [file normalize [file dirname [info script]]/..]
set out     $root/out
file mkdir $out
# One worker process: parallel synthesis helpers each take 1.5-2 GB, which can
# exhaust Windows commit memory (Vivado then dies without an error message).
catch {set_param general.maxThreads 1}
catch {set_param synth.maxThreads 1}
catch {set_param synth.parallel.enable 0}

read_verilog [glob $root/rtl/strachey_*.v]
read_xdc $root/vivado/ac701.xdc
synth_design -top strachey_ac701_top -part $part -include_dirs $root/rtl \
    -generic NPE=$npe -generic CLK_MHZ=$clk_mhz -generic BAUD=$baud
report_utilization -file $out/utilization_synth.rpt
opt_design
place_design
phys_opt_design
route_design
report_utilization -file $out/utilization.rpt
report_utilization -hierarchical -hierarchical_depth 3 -file $out/utilization_hier.rpt
report_timing_summary -max_paths 10 -file $out/timing.rpt
report_drc -file $out/drc.rpt
set wns [get_property SLACK [get_timing_paths -max_paths 1 -nworst 1 -setup]]
puts "STRACHEY_RESULT npe=$npe clk_mhz=$clk_mhz baud=$baud wns_ns=$wns"
write_bitstream -force $out/strachey_ac701.bit
puts "STRACHEY_BITSTREAM $out/strachey_ac701.bit"
