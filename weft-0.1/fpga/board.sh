#!/usr/bin/env bash
# Run the Weft host driver on the AC701 from WSL.
#
# The AC701's USB-UART is a Windows COM port, which WSL cannot open directly,
# so this runs the (pure-Python) driver with *Windows* Python against the
# project files in WSL.  Needs: Windows Python with pyserial (pip install pyserial).
#
#   fpga/board.sh COM4 examples/counter.weft --ticks 1000 --check
#   fpga/board.sh COM4 my_design.wgo --ticks 100000 --trace 10
#
# (Alternatively attach the UART to WSL with usbipd-win and run
#  python3 -m weft fpga ... --port /dev/ttyUSB0 directly.)
set -euo pipefail
port=$1; file=$2; shift 2
root=$(cd "$(dirname "$0")/.." && pwd)
cd /mnt/c   # cmd.exe cannot start in a WSL (UNC) directory
cmd.exe /c "set PYTHONPATH=$(wslpath -w "$root")&& python -m weft fpga $(wslpath -w "$(realpath "$OLDPWD/$file" 2>/dev/null || realpath "$file")") --port $port $*" | tr -d '\r'
