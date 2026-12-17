# Strachey overlay on the AMD AC701 (xc7a200tfbg676-2).
# Pin locations and I/O standards are taken from Vivado's AC701 board file
# (xilinx.com:ac701:part0:1.4): sys_diff_clock, reset, rs232_uart, led_4bits.

set_property -dict {PACKAGE_PIN R3 IOSTANDARD LVDS_25} [get_ports SYSCLK_P]
set_property -dict {PACKAGE_PIN P3 IOSTANDARD LVDS_25} [get_ports SYSCLK_N]
create_clock -period 5.000 -name sysclk [get_ports SYSCLK_P]

set_property -dict {PACKAGE_PIN U4  IOSTANDARD LVCMOS15} [get_ports CPU_RESET]
set_property -dict {PACKAGE_PIN T19 IOSTANDARD LVCMOS18} [get_ports uart_rxd]
set_property -dict {PACKAGE_PIN U19 IOSTANDARD LVCMOS18} [get_ports uart_txd]

set_property -dict {PACKAGE_PIN M26 IOSTANDARD LVCMOS33} [get_ports {LED[0]}]
set_property -dict {PACKAGE_PIN T24 IOSTANDARD LVCMOS33} [get_ports {LED[1]}]
set_property -dict {PACKAGE_PIN T25 IOSTANDARD LVCMOS33} [get_ports {LED[2]}]
set_property -dict {PACKAGE_PIN R26 IOSTANDARD LVCMOS33} [get_ports {LED[3]}]

# asynchronous, slow I/O
set_false_path -from [get_ports CPU_RESET]
set_false_path -from [get_ports uart_rxd]
set_false_path -to   [get_ports uart_txd]
set_false_path -to   [get_ports {LED[*]}]
