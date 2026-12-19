#include <kernel/console.h>
#include <kernel/driver.h>
#include <kernel/heap.h>
#include <kernel/hw.h>
#include <kernel/serial.h>
#include <kernel/random.h>
#include <kernel/pmm.h>

#include <uacpi/acpi.h>
#include <uacpi/uacpi.h>
#include <uacpi/types.h>
#include <uacpi/resources.h>
#include <uacpi/utilities.h>

#include <errno.h>
#include <string.h>

static uint64_t boot_utc, boot_generation;
static bool has_generation_id;

bool hardware_tls_clock_snapshot(char** out, size_t* size) {
  uint64_t generation = random_generation();
  char* text = kmalloc(48);
  if(!text) { return false; }
  *size = vprintk(text, "%llu %llu\n", (unsigned long long)generation,
                  (unsigned long long)(generation == boot_generation ? boot_utc : 0));
  *out = text;
  return true;
}

static bool bind_vm_generation(uacpi_namespace_node* node) {
  uacpi_u64 status;
  uacpi_object* addr = NULL;
  const volatile uint64_t* id = NULL;
  if(uacpi_eval_integer(node, "_STA", NULL, &status) == UACPI_STATUS_OK &&
     (status & 1) && uacpi_eval_typed(node, "ADDR", NULL, UACPI_OBJECT_PACKAGE_BIT, &addr) == UACPI_STATUS_OK &&
     addr->package->count == 2) {
    uacpi_object** words = addr->package->objects;
    if(words[0] && words[1] && words[0]->type == UACPI_OBJECT_INTEGER && words[1]->type == UACPI_OBJECT_INTEGER &&
       words[0]->integer <= UINT32_MAX && words[1]->integer <= UINT32_MAX) {
      phys_addr_t phys = (words[1]->integer << 32) | words[0]->integer;
      virt_addr_t va = physical_to_virtual(phys);
      if(phys && !(phys & 7) && va >= phys && va <= UINT64_MAX - 15 &&
         virtual_to_physical(va) == phys && virtual_to_physical(va + 15) == phys + 15) {
        id = (const volatile uint64_t*)va;
      }
    }
  }
  uacpi_object_unref(addr);
  has_generation_id = id != NULL;
  random_bind_generation(id);
  serial_printf("random: VM generation ID %s\n", id ? "online" : "unavailable, entropy disabled");
  return id != NULL;
}

// Direct children of a PCI root bridge can identify a PCI function with _ADR.
struct root_bus {
  uacpi_namespace_node* node;
  uint64_t segment;
  uint64_t bus;
};

static uacpi_resource_iteration_decision bus_range(void* ctx, uacpi_resource* resource) {
  uint64_t minimum;
  switch(resource->type) {
    case UACPI_RESOURCE_TYPE_ADDRESS16: minimum = resource->address16.minimum; break;
    case UACPI_RESOURCE_TYPE_ADDRESS32: minimum = resource->address32.minimum; break;
    case UACPI_RESOURCE_TYPE_ADDRESS64: minimum = resource->address64.minimum; break;
    case UACPI_RESOURCE_TYPE_ADDRESS64_EXTENDED: minimum = resource->address64_extended.minimum; break;
    default: return UACPI_RESOURCE_ITERATION_CONTINUE;
  }
  // All four address descriptors start with the same common header.
  if(resource->address16.common.type == UACPI_RANGE_BUS) {
    uint64_t* base = ctx;
    if(minimum < *base) { *base = minimum; }
  }
  return UACPI_RESOURCE_ITERATION_CONTINUE;
}

static void remember_root(struct root_bus* root, uacpi_namespace_node* node) {
  root->node = NULL;
  uacpi_status status = uacpi_eval_integer(node, "_SEG", NULL, &root->segment);
  if(status == UACPI_STATUS_NOT_FOUND) { root->segment = 0; }
  else if(status != UACPI_STATUS_OK) { return; }
  status = uacpi_eval_integer(node, "_BBN", NULL, &root->bus);
  if(status == UACPI_STATUS_NOT_FOUND) {
    root->bus = UINT64_MAX;
    status = uacpi_for_each_device_resource(node, "_CRS", bus_range, &root->bus);
  }
  if(status == UACPI_STATUS_OK && root->segment <= UINT16_MAX && root->bus <= UINT8_MAX) {
    root->node = node;
  }
}

static char* compatible_ids(const uacpi_pnp_id_list* list) {
  size_t bytes = 1;
  for(unsigned i = 0; i < list->num_ids; ++i) { bytes += strlen(list->ids[i].value) + 1; }
  char* ids = kmalloc(bytes);
  if(!ids) { return NULL; }
  char* p = ids;
  for(unsigned i = 0; i < list->num_ids; ++i) {
    if(i) { *p++ = ','; }
    size_t n = strlen(list->ids[i].value);
    memcpy(p, list->ids[i].value, n);
    p += n;
  }
  *p = 0;
  return ids;
}

static uacpi_ns_iteration_decision register_device(void* ctx, uacpi_namespace_node* node) {
  uacpi_object* obj = uacpi_namespace_node_get_object(node);
  if(!obj || obj->type != UACPI_OBJECT_DEVICE) { return UACPI_NS_ITERATION_DECISION_CONTINUE; }
  uacpi_u32 status;
  if(uacpi_eval_sta(node, &status) == UACPI_STATUS_OK &&
     !(status & (ACPI_STA_RESULT_DEVICE_PRESENT | ACPI_STA_RESULT_DEVICE_FUNCTIONING))) {
    return UACPI_NS_ITERATION_DECISION_NEXT_PEER;
  }

  const char* path = uacpi_namespace_node_generate_absolute_path(node);
  uacpi_namespace_node_info* info = NULL;
  if(uacpi_get_namespace_node_info(node, &info) != UACPI_STATUS_OK) {
    hardware_publish("ACPI", path ? path : "?", (hardware_binding_t){0}, "details unavailable");
    uacpi_free_absolute_path(path);
    return UACPI_NS_ITERATION_DECISION_CONTINUE;
  }
  const char* hid = info->flags & UACPI_NS_NODE_INFO_HAS_HID ? info->hid.value : NULL;
  const char* uid = info->flags & UACPI_NS_NODE_INFO_HAS_UID ? info->uid.value : NULL;
  const char* cls = info->flags & UACPI_NS_NODE_INFO_HAS_CLS ? info->cls.value : NULL;
  char* cids = NULL;
  driver_p driver = hid ? driver_load(hid) : NULL;
  if(info->flags & UACPI_NS_NODE_INFO_HAS_CID) {
    cids = compatible_ids(&info->cid);
    for(unsigned i = 0; !driver && i < info->cid.num_ids; ++i) {
      driver = driver_load(info->cid.ids[i].value);
    }
  }

  struct root_bus* root = ctx;
  hardware_binding_t binding = {0};
  if(driver) {
    binding = (hardware_binding_t){driver->name, driver->module, 0};
    if(!strcmp(driver->module, "pciroot")) { remember_root(root, node); }
  } else if(hid && !strcmp(hid, "QEMU0002")) {
    binding = (hardware_binding_t){"QEMU firmware configuration", "fw_cfg", fw_cfg_read_boot_utc(&boot_utc)};
  } else if(hid && !strcmp(hid, "QEMUVGID")) {
    binding = (hardware_binding_t){"VM generation ID", "vmgenid", bind_vm_generation(node) ? 0 : -ENODEV};
  }

  char adr[24] = "", pci[16] = "";
  if(info->flags & UACPI_NS_NODE_INFO_HAS_ADR) {
    vprintk(adr, " adr=0x%llx", (unsigned long long)info->adr);
    unsigned dev = info->adr >> 16, fn = info->adr & 0xffff;
    if(root->node && uacpi_namespace_node_find(node, "^") == root->node &&
       info->adr <= UINT32_MAX && dev < 32 && fn < 8) {
      vprintk(pci, "%04x:%02x:%02x.%x", (unsigned)root->segment, (unsigned)root->bus, dev, fn);
      hardware_binding_t peer;
      if(!hardware_lookup("PCI", pci, &peer)) { pci[0] = 0; }
      else if(!binding.driver) { binding = peer; }
    }
  }
  hardware_publish("ACPI", path ? path : "?", binding, "%s%s%s%s%s%s%s%s%s%s%s",
                   hid ? "hid=" : "", hid ? hid : "", uid ? " uid=" : "", uid ? uid : "",
                   cids ? " cid=" : "", cids ? cids : "", cls ? " class=" : "", cls ? cls : "",
                   adr, pci[0] ? " pci=" : "", pci);
  if(hid) {
    logk("  Device %s HID=%s Driver=%s\n", path ? path : "?", hid,
         binding.driver ? binding.driver : "(no driver)");
  }
  kfree(cids);
  uacpi_free_namespace_node_info(info);
  uacpi_free_absolute_path(path);
  return UACPI_NS_ITERATION_DECISION_CONTINUE;
}

void hardware_initialize(void) {
  struct root_bus root = {0};
  driver_registry_init();
  logk("Probing hardware\n");
  uacpi_namespace_for_each_node_depth_first(uacpi_namespace_root(), register_device, &root);
  boot_generation = random_generation();
  if(!has_generation_id) { boot_utc = 0; }
}
