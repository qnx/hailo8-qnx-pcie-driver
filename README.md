# hailo8-qnx-pcie-driver

This repository contains source code for QNX PCIe driver interfacing with [Hailo8 AI Accelerator](https://hailo.ai/products/ai-accelerators/hailo-8-ai-accelerator/).

[more details to be added post code merge]
[ideal flow is modified PCIe module (pci_hw-bcm2712-rpi*.so) and parallely build hailo8-qnx-pcie-driver]
[transfer PCIe module and driver to usual QNX-E RPi* target and create required symlinks, path variable setups and executions; this is preferable compared to changing the .build file and asking end user to build and load entire customized BSP image]
[download the hailo firmware .bin file directly on target (or can just be scped from host to target) and place at required path]
[build custom app compiled with hailort .so support on your host machine, transfer and run on target (note: this repo will only contain the driver source, no application or hailort related code/patches)]
