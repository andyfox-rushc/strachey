# Timing and utilisation after placement, without routing or a bitstream: a quicker answer to
# "does it fit, and what limits the clock".
#   vivado -mode batch -source analyse.tcl -tclargs [NCORES] [CLK_MHZ]    (make analyse NCORES=N)
set ncores  [expr {[llength $argv] > 0 ? [lindex $argv 0] : 4}]
set clk_mhz [expr {[llength $argv] > 1 ? [lindex $argv 1] : 80}]
set part    xc7a200tfbg676-2
set here    [file normalize [file dirname [info script]]]
set rtl     [file normalize $here/../../rtl]
set out     $here/out-analyse
file mkdir $out
catch {set_param general.maxThreads 1}
catch {set_param synth.maxThreads 1}
catch {set_param synth.parallel.enable 0}
set fw [file normalize $here/../../firmware/build/firmware.hex]
read_verilog [concat [glob $rtl/engine/*.v] [glob $rtl/link/*.v] [glob $rtl/soc/*.v] \
    $rtl/third_party/picorv32/picorv32.v $rtl/strachey_engine_system.v $here/strachey_ac701_top.v]
read_xdc $here/ac701.xdc
synth_design -top strachey_ac701_top -part $part -include_dirs $rtl/engine \
    -generic NCORES=$ncores -generic CLK_MHZ=$clk_mhz -generic BAUD=115200 -generic "FIRMWARE=\"$fw\""
opt_design
place_design
report_utilization -file $out/utilization.rpt
report_utilization -hierarchical -hierarchical_depth 4 -file $out/utilization_hier.rpt
report_timing -max_paths 30 -nworst 1 -unique_pins -file $out/timing_paths.rpt
set wns [get_property SLACK [get_timing_paths -max_paths 1 -nworst 1 -setup]]
puts "STRACHEY_ANALYSE ncores=$ncores clk_mhz=$clk_mhz placed_wns_ns=$wns"
