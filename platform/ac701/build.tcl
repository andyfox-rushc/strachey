# Non-project Vivado build of the Strachey engine for the AC701.
#   vivado -mode batch -source build.tcl -tclargs [NCORES] [CLK_MHZ] [BAUD]
# (platform/ac701/Makefile runs this on Windows Vivado, in place on the WSL tree.)
set ncores  [expr {[llength $argv] > 0 ? [lindex $argv 0] : 4}]
set clk_mhz [expr {[llength $argv] > 1 ? [lindex $argv 1] : 80}]
set baud    [expr {[llength $argv] > 2 ? [lindex $argv 2] : 115200}]
set part    xc7a200tfbg676-2
set here    [file normalize [file dirname [info script]]]
set rtl     [file normalize $here/../../rtl]
set out     $here/out
file mkdir $out
# One worker process: parallel synthesis helpers can exhaust Windows commit memory.
catch {set_param general.maxThreads 1}
catch {set_param synth.maxThreads 1}
catch {set_param synth.parallel.enable 0}

read_verilog [concat [glob $rtl/engine/*.v] [glob $rtl/link/*.v] $rtl/strachey_engine_system.v $here/strachey_ac701_top.v]
read_xdc $here/ac701.xdc
synth_design -top strachey_ac701_top -part $part -include_dirs $rtl/engine \
    -generic NCORES=$ncores -generic CLK_MHZ=$clk_mhz -generic BAUD=$baud
report_utilization -file $out/utilization_synth.rpt
opt_design
place_design
phys_opt_design
route_design
report_utilization -file $out/utilization.rpt
report_utilization -hierarchical -hierarchical_depth 3 -file $out/utilization_hier.rpt
report_timing_summary -max_paths 10 -file $out/timing.rpt
set wns [get_property SLACK [get_timing_paths -max_paths 1 -nworst 1 -setup]]
puts "STRACHEY_RESULT ncores=$ncores clk_mhz=$clk_mhz baud=$baud wns_ns=$wns"
write_bitstream -force $out/strachey_ac701.bit
puts "STRACHEY_BITSTREAM $out/strachey_ac701.bit"
