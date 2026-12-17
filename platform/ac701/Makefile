# AMD AC701 platform layer. Vivado runs on Windows and works in place on the WSL tree through
# a drive letter mapped to it (WSLDRIVE, default W: = \\wsl.localhost\<distro>).
#   make bit       out/strachey_ac701.bit (+ utilization and timing reports), with the prompt's
#                  firmware (firmware/build/firmware.hex) in the monitor's RAM
#   make analyse   utilisation and worst paths after placement only (out-analyse/)
#   make program   load it over JTAG (the board's USB-JTAG or a Platform Cable)
# Then, with the USB-UART attached to WSL (usbipd-win) as /dev/ttyUSB0:
#   cpp/build/strachey term /dev/ttyUSB0             the prompt
#   cpp/build/strachey run x.sti --device /dev/ttyUSB0
NCORES  ?= 4
CLK_MHZ ?= 80        # MMCM VCO 1000 MHz / CLK_MHZ must be a multiple of 0.125: 50, 80, 100, 125
BAUD    ?= 115200
VIVADO  ?= C:\AMDDesignTools\2025.2\Vivado\bin\vivado.bat
WSLDRIVE ?= W:
WIN      = $(WSLDRIVE)$(subst /,\,$(1))
VWIN    := $(call WIN,$(CURDIR)/vbuild)
VRUN     = mkdir -p vbuild/tmp out && cd /mnt/c && cmd.exe /c "cd /d $(VWIN) && set TEMP=$(VWIN)\tmp&& set TMP=$(VWIN)\tmp&& $(VIVADO) -mode batch -nojournal -log vivado.log -source $(call WIN,$(CURDIR)/$(1)) $(2)"

bit:
	$(MAKE) -C ../../firmware
	$(call VRUN,build.tcl,-tclargs $(NCORES) $(CLK_MHZ) $(BAUD)) | tr -d '\r' | grep -E "STRACHEY_|ERROR|CRITICAL" ; true
	cp vbuild/vivado.log out/
	@grep STRACHEY_RESULT out/vivado.log || (echo "build failed: see out/vivado.log" && false)

# placement only: utilisation and the worst paths in out-analyse/ (no bitstream)
analyse:
	$(call VRUN,analyse.tcl,-tclargs $(NCORES) $(CLK_MHZ)) | tr -d '\r' | grep -E "STRACHEY_|ERROR|CRITICAL" ; true

program:
	$(call VRUN,program.tcl,) | tr -d '\r' | grep -E "STRACHEY_|ERROR" ; true

.PHONY: bit program analyse
