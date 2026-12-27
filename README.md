# TerraMaster F2-210 DKMS Modules

## Introduction
This is an attempt to create a DKMS kernel module bundle to support the Realtek RTD129x SoC family, specifically for the TerraMaster F2-210 NAS device.
Generally SoC support would be built into a kernel at compile time, however the RTD129x is not currently supported by mainline kernels, and my previous attempts at maintaining an up to date kernel failed due to lack of time / will keeping the kernel patched with the mainline.
I am trying an unconventional approach of using an existing Linux distribution kernel (binary), and providing additional modules to produce a usable system.
This is a work in progress, however I have managed to install an OS on the device, so is showing promise.

Supported Linux distributions:
| Distro. Name		 | Release      | Kernel Version  | Notes
| ---------------- | ------------ | --------------- | ---------------------------------------------
| Debian  	       | 13 (Trixie)  | 6.12            | 

<b>Boilerplate:</br>
This port has been created from the previously released BananaPi W2 U-boot / Linux source and experimentation only.</br>
I have no access to the RTD129x reference manual, or any additional information on the F2-210.</br>
While this functions on my device, I can not attest to it's suitability on any other system!!!</br>
So, this is supplied entirely in good faith, with absolutely no warranty given or implied, so you use it at your own risk!!!</br></b>


## Supported features
| Feature              | Implemented           | Notes
| -------------------- | --------------------- | ------------------------------------------------------------- 
| Clock controller     | Partial		           | Only implemented CGC
| GPIO controller      | Done			             |
| HW RNG               | Done			             |
| IRQ Mux              | Done                  |
| Network		           | Done		               | Rewrote existing r8169 driver to use MMIO instead of PCI
| Network PHY		       | Done		               |
| PinCtrl controller   | Done			             |
| Reset controller     | Done			             |
| RTC                  | Done			             |
| SATA controller      | N/A		               | Using standard driver
| SATA PHY             | Done			             |
| Serial               | Done                  | Created specific driver to handle IRQ muxing
| USB			             | Partial		           | Requires original U-boot to initialise ports first (1)	 |
| Watchdog             | Done			             |

This has been developed in conjunction with a new U-Boot release, which provides several features including reboot (PSCI) support & secondary processors.
Please see: https://github.com/Celliwig/TerraMaster.F2-210.u-boot


## DTS
Currently 2 DTS files are provided:
* rtd-1296-tm-f2-210-basic.dts - Disables / remaps significant dependencies including the serial console (use for installation)
* rtd-1296-tm-f2-210.dts - The main device DTS.


## Usage: DKMS
To use (<pkg_version> cam be found in the file 'dkms.conf', as PACKAGE_VERSION):
* cd /usr/src
* sudo git clone https://github.com/Celliwig/TerraMaster.F2-210.dkms.git
* sudo ln -s TerraMaster.F2-210.dkms/ rtd1296-<pkg_version>
* sudo dkms add rtd1296/<pkg_version> -k $(uname -r)
* sudo dkms build rtd1296/<pkg_version> -k $(uname -r)
* sudo dkms install rtd1296/<pkg_version> -k $(uname -r)
* cd dts
* sudo make dtbs
* sudo mkdir /boot/dtbs
* sudo cp rtd-1296-tm-f2-210.dtb /boot/dtbs

Edit the file '/etc/initramfs-tools/modules', and add:
```
rtk-reset
rtk-clk-rtd129x-ctlr
rtk-clk-cgc
rtd119x_wdt
rtc-rtd119x
rtd-rng
irq-rtd129x
8250_rtk
pinctrl-rtd129x
gpio-rtd129x
rtk-sata-phy
ahci_dwc
sd_mod
dm_mod
```
Then update the initrd with:
* sudo update-initramfs -u -k $(uname -r)

The system's bootloader will also need to be updated to load the DTB, but that is bootloader specific.
For GRUB, add this to each kernel entry:
```
devicetree /dtbs/rtd-1296-tm-f2-210.dtb
```


## Usage: Manual
To manually build the modules against a specific kernel version:
* KDIR=/usr/src/linux-headers-6.12.63+deb13-arm64/ make
