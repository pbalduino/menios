/*
 *
 * Copyright (C) 2008-2010 coresystems GmbH
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. The name of the author may not be used to endorse or promote products
 *    derived from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

//#define USB_DEBUG

#include <inttypes.h>
#include <usb/usb.h>
#include <usb/urb.h>

#define DR_DESC gen_bmRequestType(device_to_host, standard_type, dev_recp)

hci_t *usb_hcs = 0;

hci_t *
new_controller(void)
{
	hci_t *controller = xzalloc(sizeof(hci_t));
	if (!controller) return NULL;
	static unsigned bus_number;
	controller->bus_number = ++bus_number;
	controller->next = usb_hcs;
	usb_hcs = controller;
	return controller;
}

void
detach_controller(hci_t *controller)
{
	if (controller == NULL)
		return;

	usb_detach_device(controller, 0);	/* tear down root hub tree */

	if (usb_hcs == controller) {
		usb_hcs = controller->next;
	} else {
		hci_t *it = usb_hcs;
		while (it != NULL) {
			if (it->next == controller) {
				it->next = controller->next;
				return;
			}
			it = it->next;
		}
	}
}

/**
 * Shut down all controllers
 */
int
usb_exit(void)
{
	while (usb_hcs != NULL) {
		usb_hcs->shutdown(usb_hcs);
	}
	return 0;
}

/**
 * Polls all hubs on all USB controllers, to find out about device changes
 */
void
usb_poll(void)
{
	if (usb_hcs == 0)
		return;

	if (usb_poll_prepare)
		usb_poll_prepare();

	hci_t *controller = usb_hcs;
	while (controller != NULL) {
		int i;
		for (i = 0; i < 128; i++) {
			if (controller->devices[i] != 0) {
				for (usbdev_t *fn = controller->devices[i]; fn; fn = fn->next_interface) {
                    usb_urb_service(fn);
                    fn->poll(fn);
                }
			}
		}
		controller = controller->next;
	}
}

usbdev_t *
init_device_entry(hci_t *controller, int i)
{
	usbdev_t *dev = calloc(1, sizeof(usbdev_t));
	if (!dev) {
		usb_debug("no memory to allocate device structure\n");
		return NULL;
	}
	if (controller->devices[i] != 0)
		usb_debug("warning: device %d reassigned?\n", i);
	controller->devices[i] = dev;
	dev->controller = controller;
	dev->address = -1;
	dev->hub = -1;
	dev->port = -1;
	dev->init = usb_nop_init;
	dev->init(controller->devices[i]);
	return dev;
}

int
set_feature(usbdev_t *dev, int endp, int feature, int rtype)
{
	dev_req_t dr;

	dr.bmRequestType = rtype;
	dr.data_dir = host_to_device;
	dr.bRequest = SET_FEATURE;
	dr.wValue = feature;
	dr.wIndex = endp;
	dr.wLength = 0;

	return dev->controller->control(dev, OUT, sizeof(dr), &dr, 0, 0);
}

int
get_status(usbdev_t *dev, int intf, int rtype, int len, void *data)
{
	dev_req_t dr;

	dr.bmRequestType = rtype;
	dr.data_dir = device_to_host;
	dr.bRequest = GET_STATUS;
	dr.wValue = 0;
	dr.wIndex = intf;
	dr.wLength = len;

	return dev->controller->control(dev, IN, sizeof(dr), &dr, len, data);
}

/*
 * Certain Lexar / Micron USB 2.0 disks will fail the get_descriptor(DT_CFG)
 * call due to timing issues. Work around this by making extra attempts on
 * failure.
 */
#define GET_DESCRIPTOR_TRIES 3

int
get_descriptor(usbdev_t *dev, int rtype, int desc_type, int desc_idx,
		void *data, size_t len)
{
	dev_req_t dr;
	int fail_tries = 0;
	int ret = 0;

	while (fail_tries++ < GET_DESCRIPTOR_TRIES) {
		dr.bmRequestType = rtype;
		dr.bRequest = GET_DESCRIPTOR;
		dr.wValue = desc_type << 8 | desc_idx;
		dr.wIndex = 0;
		dr.wLength = len;

		ret = dev->controller->control(dev, IN,
				sizeof(dr), &dr, len, data);

		if (ret == len)
			break;
		udelay(10);
	}
	return ret;
}

int
set_configuration(usbdev_t *dev)
{
	dev_req_t dr;

	dr.bmRequestType = 0;
	dr.bRequest = SET_CONFIGURATION;
	dr.wValue = dev->configuration->bConfigurationValue;
	dr.wIndex = 0;
	dr.wLength = 0;

	return dev->controller->control(dev, OUT, sizeof(dr), &dr, 0, 0);
}

int
clear_feature(usbdev_t *dev, int endp, int feature, int rtype)
{
	dev_req_t dr;

	dr.bmRequestType = rtype;
	dr.data_dir = host_to_device;
	dr.bRequest = CLEAR_FEATURE;
	dr.wValue = feature;
	dr.wIndex = endp;
	dr.wLength = 0;

	return dev->controller->control(dev, OUT, sizeof(dr), &dr, 0, 0) < 0;
}

int
clear_stall(endpoint_t *ep)
{
	int ret = clear_feature(ep->dev, ep->endpoint, ENDPOINT_HALT,
		gen_bmRequestType(host_to_device, standard_type, endp_recp));
	ep->toggle = 0;
	return ret;
}

/* returns free address or -1 */
static int
get_free_address(hci_t *controller)
{
  for (int step = 0; step < 127; ++step) {
    int i = 1 + (controller->latest_address + step) % 127;
    if (!controller->devices[i]) {
      controller->latest_address = i;
      return i;
    }
  }
	usb_debug("no free address found\n");
	return -1;		// no free address
}

int
usb_decode_mps0(usb_speed speed, u8 bMaxPacketSize0)
{
	switch (speed) {
	case LOW_SPEED:
		if (bMaxPacketSize0 != 8) {
			usb_debug("Invalid MPS0: 0x%02x\n", bMaxPacketSize0);
			bMaxPacketSize0 = 8;
		}
		return bMaxPacketSize0;
	case FULL_SPEED:
		switch (bMaxPacketSize0) {
		case 8: case 16: case 32: case 64:
			return bMaxPacketSize0;
		default:
			usb_debug("Invalid MPS0: 0x%02x\n", bMaxPacketSize0);
			return 8;
		}
	case HIGH_SPEED:
		if (bMaxPacketSize0 != 64) {
			usb_debug("Invalid MPS0: 0x%02x\n", bMaxPacketSize0);
			bMaxPacketSize0 = 64;
		}
		return bMaxPacketSize0;
	case SUPER_SPEED:
	/* Intentional fallthrough */
	case SUPER_SPEED_PLUS:
		if (bMaxPacketSize0 != 9) {
			usb_debug("Invalid MPS0: 0x%02x\n", bMaxPacketSize0);
			bMaxPacketSize0 = 9;
		}
		return 1 << bMaxPacketSize0;
	default:	/* GCC is stupid and cannot deal with enums correctly */
		return 8;
	}
}

int speed_to_default_mps(usb_speed speed)
{
	switch (speed) {
	case LOW_SPEED:
		return 8;
	case FULL_SPEED:
	case HIGH_SPEED:
		return 64;
	case SUPER_SPEED:
	/* Intentional fallthrough */
	case SUPER_SPEED_PLUS:
	default:
		return 512;
	}
}

/* Normalize bInterval to log2 of microframes */
static int
usb_decode_interval(usb_speed speed, const endpoint_type type, const unsigned char bInterval)
{
if (!bInterval) return 0;
	if (speed >= HIGH_SPEED && bInterval > 16) return 15;
#define LOG2(a) ((sizeof(unsigned) << 3) - __builtin_clz(a) - 1)
	switch (speed) {
	case LOW_SPEED:
		switch (type) {
		case ISOCHRONOUS: case INTERRUPT:
			return LOG2(bInterval) + 3;
		default:
			return 0;
		}
	case FULL_SPEED:
		switch (type) {
		case ISOCHRONOUS:
			return (bInterval - 1) + 3;
		case INTERRUPT:
			return LOG2(bInterval) + 3;
		default:
			return 0;
		}
	case HIGH_SPEED:
		switch (type) {
		case ISOCHRONOUS: case INTERRUPT:
			return bInterval - 1;
		default:
			return LOG2(bInterval);
		}
	case SUPER_SPEED:
	/* Intentional fallthrough */
	case SUPER_SPEED_PLUS:
		switch (type) {
		case ISOCHRONOUS: case INTERRUPT:
			return bInterval - 1;
		default:
			return 0;
		}
	default:
		return 0;
	}
#undef LOG2
}

usbdev_t *
generic_set_address(hci_t *controller, usb_speed speed,
		     int hubport, int hubaddr)
{
	int adr = get_free_address(controller);	// address to set
	if (adr < 0)
		return NULL;
	dev_req_t dr;

	memset(&dr, 0, sizeof(dr));
	dr.data_dir = host_to_device;
	dr.req_type = standard_type;
	dr.req_recp = dev_recp;
	dr.bRequest = SET_ADDRESS;
	dr.wValue = adr;
	dr.wIndex = 0;
	dr.wLength = 0;

	usbdev_t *dev = init_device_entry(controller, adr);
	if (!dev)
		return NULL;

	// dummy values for registering the address
	dev->address = 0;
	dev->hub = hubaddr;
	dev->port = hubport;
	dev->speed = speed;
	dev->endpoints[0].dev = dev;
	dev->endpoints[0].endpoint = 0;
	dev->endpoints[0].maxpacketsize = 8;
	dev->endpoints[0].toggle = 0;
	dev->endpoints[0].direction = SETUP;
	dev->endpoints[0].type = CONTROL;
	if (dev->controller->control(dev, OUT, sizeof(dr), &dr, 0, 0) < 0) {
		usb_debug("set_address failed\n");
		usb_detach_device(controller, adr);
		return NULL;
	}
	mdelay(SET_ADDRESS_MDELAY);

	u8 buf[8];
	dev->address = adr;
	if (get_descriptor(dev, DR_DESC, DT_DEV, 0, buf, sizeof(buf))
			!= sizeof(buf)) {
		usb_debug("first get_descriptor(DT_DEV) failed\n");
		usb_detach_device(controller, adr);
		return NULL;
	}
	dev->endpoints[0].maxpacketsize = usb_decode_mps0(speed, buf[7]);

	return dev;
}

static void free_interfaces(usbdev_t *dev) {
  while (dev->next_interface) {
    usbdev_t *fn=dev->next_interface;
    dev->next_interface=fn->next_interface;
    free(fn);
  }
}

/* Prefer alternate zero. Some interfaces leave it idle and provide all data
 * endpoints on the next alternate. Validate the descriptor stream before
 * using any of its offsets to program the controller. */
static bool select_interfaces(configuration_descriptor_t *config, uint16_t selected[256])
{
  u8 *base = (u8 *)config, *end = base + config->wTotalLength;
  unsigned remaining = 0;
  for (u8 *p = base + sizeof(*config); p != end; p += p[0]) {
    if (end - p < 2 || p[0] < 2 || p[0] > end - p) return false;
    if (p[1] == DT_INTF) {
      if (remaining || p[0] < sizeof(interface_descriptor_t)) return false;
      interface_descriptor_t *alt = (void *)p;
      unsigned n = alt->bInterfaceNumber;
      remaining = alt->bNumEndpoints;
      if (!alt->bAlternateSetting) {
        if (selected[n]) return false;
        selected[n] = p - base;
      } else {
        if (!selected[n]) return false;
        interface_descriptor_t *current = (void *)(base + selected[n]);
        bool supported = alt->bInterfaceClass == 3 || alt->bInterfaceClass == 8 || alt->bInterfaceClass == 9;
        if (!current->bNumEndpoints && remaining && supported)
          selected[n] = p - base;
      }
    } else if (p[1] == DT_ENDP) {
      if (!remaining || p[0] < sizeof(endpoint_descriptor_t)) return false;
      --remaining;
    }
  }
  return !remaining;
}

static bool activate_configuration(usbdev_t *dev)
{
  if (set_configuration(dev) < 0) return false;
  for (usbdev_t *fn = dev; fn; fn = fn->next_interface) {
    if (!fn->interface->bAlternateSetting) continue;
    dev_req_t request = {.bmRequestType = 1, .bRequest = SET_INTERFACE,
                         .wValue = fn->interface->bAlternateSetting,
                         .wIndex = fn->interface->bInterfaceNumber};
    if (dev->controller->control(dev, OUT, sizeof(request), &request, 0, NULL) < 0)
      return false;
  }
  return true;
}

static bool parse_interfaces(usbdev_t *dev) {
  configuration_descriptor_t *config=dev->configuration;
  u8 *ptr=(u8 *)(config+1), *end=(u8 *)config+config->wTotalLength;
  usbdev_t *tail=dev, *fn=NULL;
  uint32_t endpoints=0;
  unsigned interfaces=0;
  uint16_t selected[256] = {0};
  if (!select_interfaces(config, selected)) return false;
  while (ptr!=end) {
    if (end-ptr<2 || ptr[0]<2 || ptr[0]>end-ptr) return false;
    if (ptr[1]==DT_INTF) {
      if (ptr[0]<sizeof(interface_descriptor_t)) return false;
      if (fn && fn->num_endp!=1+fn->interface->bNumEndpoints) return false;
      interface_descriptor_t *intf=(void *)ptr;
      fn=NULL;
      if (ptr == (u8 *)config + selected[intf->bInterfaceNumber]) {
        for (usbdev_t *it=dev; it && it->interface; it=it->next_interface)
          if (it->interface->bInterfaceNumber==intf->bInterfaceNumber) return false;
        if (++interfaces>32) return false;
        if (interfaces==1) fn=dev;
        else {
          fn=calloc(1,sizeof(*fn));
          if (!fn) return false;
          tail->next_interface=fn;
          tail=fn;
          usb_nop_init(fn);
          fn->controller=dev->controller;
          fn->descriptor=dev->descriptor;
          fn->configuration=config;
          fn->address=dev->address;
          fn->hub=dev->hub;
          fn->port=dev->port;
          fn->speed=dev->speed;
          fn->endpoints[0]=dev->endpoints[0];
          fn->endpoints[0].dev=fn;
        }
        fn->interface=intf;
        fn->num_endp=1;
        switch (intf->bInterfaceClass) {
          case 3: fn->init=usb_hid_init; break;
          case 8: fn->init=usb_msc_init; break;
          case 9: fn->init=usb_hub_init; break;
          default: fn->init=usb_generic_init; break;
        }
      }
    } else if (ptr[1]==DT_ENDP && fn) {
      if (ptr[0]<sizeof(endpoint_descriptor_t) || fn->num_endp>=32) return false;
      endpoint_descriptor_t *d=(void *)ptr;
      unsigned number=d->bEndpointAddress&15, mps=d->wMaxPacketSize&0x7ff;
      unsigned bit=number+(d->bEndpointAddress&128 ? 16 : 0);
      if (!number || (d->bEndpointAddress&0x70) || !mps || mps>1024 ||
          (endpoints & (1u<<bit))) return false;
      endpoints |= 1u<<bit;
      endpoint_t *ep=&fn->endpoints[fn->num_endp++];
      *ep=(endpoint_t){.dev=fn,.endpoint=d->bEndpointAddress,.maxpacketsize=mps,
          .direction=d->bEndpointAddress&128 ? IN : OUT,.type=d->bmAttributes&3};
      ep->interval=usb_decode_interval(dev->speed,ep->type,d->bInterval);
    }
    ptr+=ptr[0];
  }
  return interfaces && interfaces==config->bNumInterfaces &&
         (!fn || fn->num_endp==1+fn->interface->bNumEndpoints);
}

static int
set_address(hci_t *controller, usb_speed speed, int hubport, int hubaddr)
{
	usbdev_t *dev = controller->set_address(controller, speed,
						hubport, hubaddr);
	if (!dev) {
		usb_debug("set_address failed\n");
		return -1;
	}

	dev->descriptor = malloc(sizeof(*dev->descriptor));
	if (!dev->descriptor || get_descriptor(dev, DR_DESC, DT_DEV, 0,
			dev->descriptor, sizeof(*dev->descriptor))
			!= sizeof(*dev->descriptor) || dev->descriptor->bDescriptorType!=DT_DEV ||
            dev->descriptor->bLength!=sizeof(*dev->descriptor)) {
		usb_debug("get_descriptor(DT_DEV) failed\n");
		usb_detach_device(controller, dev->address);
		return -1;
	}

	usb_debug("* found device (0x%04x:0x%04x, USB %x.%x, MPS0: %d)\n",
		 dev->descriptor->idVendor, dev->descriptor->idProduct,
		 dev->descriptor->bcdUSB >> 8, dev->descriptor->bcdUSB & 0xff,
		 dev->endpoints[0].maxpacketsize);
	dev->quirks = usb_quirk_check(dev->descriptor->idVendor,
				      dev->descriptor->idProduct);

	usb_debug("device has %d configurations\n",
		   dev->descriptor->bNumConfigurations);
	if (dev->descriptor->bNumConfigurations == 0) {
		/* device isn't usable */
		usb_debug("... no usable configuration!\n");
		usb_detach_device(controller, dev->address);
		return -1;
	}

  for (unsigned index=0; index<dev->descriptor->bNumConfigurations; ++index) {
    configuration_descriptor_t header;
    if (get_descriptor(dev,DR_DESC,DT_CFG,index,&header,sizeof(header))!=sizeof(header) ||
        header.bDescriptorType!=DT_CFG || header.bLength!=sizeof(header) ||
        header.wTotalLength<sizeof(header) || !header.bConfigurationValue) continue;
    mdelay(1);
    dev->configuration=malloc(header.wTotalLength);
    if (!dev->configuration) break;
    if (get_descriptor(dev,DR_DESC,DT_CFG,index,dev->configuration,header.wTotalLength)==header.wTotalLength &&
        !memcmp(&header,dev->configuration,sizeof(header)) && parse_interfaces(dev)) {
      if ((!controller->finish_device_config || !controller->finish_device_config(dev)) &&
          activate_configuration(dev)) return dev->address;
      break;
    }
    free_interfaces(dev);
    free(dev->configuration);
    dev->configuration=NULL;
    dev->interface=NULL;
  }
  usb_detach_device(controller,dev->address);
  return -1;
}

/*
 * Should be called by the hub drivers whenever a physical detach occurs
 * and can be called by USB class drivers if they are unsatisfied with a
 * malfunctioning device.
 */
void
usb_detach_device(hci_t *controller, int devno)
{
	/* check if device exists, as we may have
	   been called yet by the USB class driver */
	if (controller->devices[devno]) {
        usbdev_t *dev=controller->devices[devno];
        serial_printf("usb: detached address=%d\n", devno);
        for (usbdev_t *fn=dev; fn; fn=fn->next_interface) {
          if (devno && fn->interface) usb_device_unpublish(fn);
          usb_urb_disconnect(fn);
          fn->destroy(fn);
        }
        free_interfaces(dev);

		if (controller->destroy_device)
			controller->destroy_device(controller, devno);

		free(controller->devices[devno]->descriptor);
		controller->devices[devno]->descriptor = NULL;
		free(controller->devices[devno]->configuration);
		controller->devices[devno]->configuration = NULL;

		/* Tear down the device itself *after* destroy_device()
		 * has had a chance to interrogate it. */
		free(controller->devices[devno]);
		controller->devices[devno] = NULL;
	}
}

int
usb_attach_device(hci_t *controller, int hubaddress, int port, usb_speed speed)
{
	static const char *speeds[] = { "full", "low", "high", "super", "ultra" };
	usb_debug("%sspeed device\n", (speed < sizeof(speeds) / sizeof(char*))
		? speeds[speed] : "invalid value - no");
	int newdev = set_address(controller, speed, port, hubaddress);
	if (newdev == -1)
		return -1;
	usbdev_t *newdev_t = controller->devices[newdev];
	serial_printf("usb: address=%d hub=%d port=%d id=%04x:%04x class=%02x\n",
                   newdev, hubaddress, port, newdev_t->descriptor->idVendor,
                   newdev_t->descriptor->idProduct, newdev_t->interface->bInterfaceClass);
  for (usbdev_t *fn=newdev_t; fn; fn=fn->next_interface) {
    fn->init(fn);
    if (!controller->devices[newdev]) return -1;
    usb_device_publish(fn);
  }
  return newdev;
}

static void
usb_generic_destroy(usbdev_t *dev)
{
	if (usb_generic_remove)
		usb_generic_remove(dev);
}

void
usb_generic_init(usbdev_t *dev)
{
	dev->data = NULL;
	dev->destroy = usb_generic_destroy;

	if (usb_generic_create)
		usb_generic_create(dev);

	/* Keep unclaimed devices addressed until the port disconnects. */
}

/*
 * returns the speed is above SUPER_SPEED or not
 */
_Bool is_usb_speed_ss(usb_speed speed)
{
	return (speed == SUPER_SPEED || speed == SUPER_SPEED_PLUS);
}

/*
 * returns the address of the closest USB2.0 hub, which is responsible for
 * split transactions, along with the number of the used downstream port
 */
int closest_usb2_hub(const usbdev_t *dev, int *const addr, int *const port)
{
	const usbdev_t *usb1dev;

	do {
		usb1dev = dev;
		if ((dev->hub >= 0) && (dev->hub < 128))
			dev = dev->controller->devices[dev->hub];
		else
			dev = NULL;
	} while (dev && (dev->speed < 2));

	if (dev) {
		*addr = usb1dev->hub;
		*port = usb1dev->port;
		return 0;
	}

	usb_debug("Couldn't find closest USB2.0 hub.\n");
	return 1;
}
