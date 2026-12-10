# hailo8-qnx-pcie-driver

This repository contains source code for QNX PCIe driver interfacing with [Hailo8 AI Accelerator](https://hailo.ai/products/ai-accelerators/hailo-8-ai-accelerator/). HailoRT4.14 can be installed from qnx-ports/hailort and built for QNX.

Note: Packages `com.qnx.qnx800.bsp.hw.raspberrypi_bcm2712_rpi5` and `com.qnx.qnx800.target.pci.hw.bcm2712/3.2.0` must be installed to use this driver. Additionally install the `hailo8_fw.bin` compatible with HailoRT4.14 from Hailo's website.

## Building the driver

```bash
make clean && make
```

## Building the BSP

For driver to work on RPi5, we need to modify the BSP to make use of PCIe HW Module v3.2.0 which was installed via QSC. Update the rpi5.build file present in the installed RPi5 BSP to bake in the PCIe module and the Hailo firmware bin file

```bash
# At line 355
/lib/dll/pci/pci_hw-bcm2712-rpi5.so=/path/to/pci_hw-bcm2712-rpi5.so

# At line 389
/lib/firmware/hailo/hailo8_fw.bin=/path/to/hailo8_fw.bin

make clean && make
```

Transfer the created ifs-rpi5.bin to the [prepared bootable microSD card](https://www.qnx.com/developers/docs/BSP8.0/com.qnx.doc.bsp_raspberrypi.bcm2712.rpi5_8.0/topic/bsp_transfer.html) and boot the RPi5. More information on how to prepare the [bootable microSD card](https://www.qnx.com/developers/docs/BSP8.0/com.qnx.doc.bsp_raspberrypi.bcm2712.rpi5_8.0/topic/common/prepare_sdcard.html).

## Usage

Transfer the `hailo8-qnx-pcie-driver` and run it. You will also require to transfer HailoRT libraries and your application to the target and run inference

```bash
export TARGET_HOST=<target-ip-address-or-hostname>

scp build/nto-aarch64-le/hailo8-qnx-pcie-driver qnxuser@$TARGET_HOST:/tmp

# On QNX target
./hailo8-qnx-pcie-driver &
```

## Notice on Software Maturity and Quality

The software included in this repository is classified under the QNX Software Maturity Standard as Experimental Software.

As defined in the [QNX Development License Agreement](http://www.qnx.com/download/feature.html?programid=68651), Experimental Software represents early-stage deliverables intended for evaluation or proof-of-concept purposes.

Experimental software is provided without one or more of the following:

- Formal requirements
- Formal design or architecture
- Formal testing
- Formal support
- Formal documentation
- Certifications of any type
- End-of-Life or End-of-Support policy

Additionally, this software is not monitored or scanned under our Cybersecurity Management Standard.

No warranties, guarantees, or claims are offered. Please refer to the QDL for more details about our support and maintenance policy for Experimental Software.
