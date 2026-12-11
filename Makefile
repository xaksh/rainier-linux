.DEFAULT_GOAL := help
.PHONY: help setup research probe-host firmware-inventory images kernel rootfs qemu test report clean rainier-kernel qemu-rainier test-rainier rainier-handoff-kernel qemu-rainier-handoff test-rainier-handoff
PYTHON ?= python3
override FIRMWARE := $(value FIRMWARE)
export FIRMWARE

help:
	@echo "Setup: make setup. Build the QEMU images: make kernel rootfs."
	@echo "Boot: make qemu. Check the serial shell: make test."
	@echo "Rainier kernel in emulation: make rainier-kernel, test-rainier or qemu-rainier."
	@echo "Hand-off bring-up kernel: make rainier-handoff-kernel, test-rainier-handoff or qemu-rainier-handoff."
	@echo "Research: make research, probe-host, firmware-inventory or report."

setup:
	bash scripts/setup-ubuntu.sh

images:
	bash scripts/build-arm.sh

kernel rootfs: images

qemu: images
	bash scripts/qemu-arm.sh

test: images
	$(PYTHON) -m unittest discover -s tests
	$(PYTHON) boot/tests/qemu_smoke.py

rainier-kernel:
	bash scripts/build-rainier-kernel.sh

qemu-rainier: rainier-kernel
	bash scripts/qemu-rainier.sh

test-rainier: rainier-kernel
	$(PYTHON) -m unittest discover -s tests
	$(PYTHON) boot/tests/qemu_rainier.py

rainier-handoff-kernel:
	bash scripts/build-rainier-kernel.sh handoff

qemu-rainier-handoff: rainier-handoff-kernel
	bash scripts/qemu-rainier.sh handoff

test-rainier-handoff: rainier-handoff-kernel
	$(PYTHON) boot/tests/qemu_rainier_handoff.py

probe-host:
	$(PYTHON) tools/hardware-probe/probe_host.py

firmware-inventory:
	@if [ -n "$$FIRMWARE" ]; then $(PYTHON) tools/firmware-inventory/inventory.py -- "$$FIRMWARE"; else $(PYTHON) tools/firmware-inventory/inventory.py --help; fi

research:
	@cat docs/references.md

report:
	@cat docs/research-log.md

clean:
	$(RM) artifacts/qemu/zImage artifacts/qemu/vexpress-v2p-ca9.dtb artifacts/qemu/rootfs.cpio.gz
	$(RM) artifacts/qemu/buildroot.config artifacts/qemu/linux.config artifacts/qemu/packages.json artifacts/qemu/sources.env artifacts/qemu/post-build.sh artifacts/qemu/SHA256SUMS artifacts/qemu/serial.log
	$(RM) artifacts/rainier/zImage artifacts/rainier/qcom-msm8960-rainier-r094.dtb artifacts/rainier/probe-initramfs.cpio.gz
	$(RM) artifacts/rainier/linux.config artifacts/rainier/sources.env artifacts/rainier/SHA256SUMS artifacts/rainier/serial.log
	$(RM) -r artifacts/rainier-handoff
