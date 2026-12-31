# libpayload USB host drivers

The EHCI, xHCI, hub and enumeration sources originate in coreboot libpayload, revision `e28e52d7d54aef69f7c4400caed830d008406b39`. Each imported file retains its original notice. [Upstream source](https://github.com/coreboot/coreboot/tree/e28e52d7d54aef69f7c4400caed830d008406b39/payloads/libpayload/drivers/usb)

The meniOS port uses kernel PCI discovery, page-backed DMA and a kernel worker. Local changes cover composite interfaces, descriptor validation, transfer lengths, disconnect and allocation failures. The HID and Bulk-Only Transport drivers live in `src/kernel/drivers/usb`. The distributed disk carries the [license](LICENSE) in `/usr/share/doc/libpayload-usb`.
