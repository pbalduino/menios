#include <kernel/hw.h>
#include <kernel/ioport.h>
#include <kernel/kernel.h>
#include <string.h>
#include <errno.h>

// QEMU's x86 fw_cfg directory uses big-endian integers and 56-byte names.
#define FW_CFG_SELECT 0x510
#define FW_CFG_DATA   0x511
#define FW_CFG_DIRECTORY 0x19

static uint32_t read_be(unsigned bytes) {
  uint32_t value = 0;
  while(bytes--) { value = (value << 8) | inb(FW_CFG_DATA); }
  return value;
}

static uint64_t read_directory_utc(void) {
  static const char key[] = "opt/org.menios/tls-utc";
  outw(FW_CFG_SELECT, FW_CFG_DIRECTORY);
  uint32_t count = read_be(4);
  if(count > 4096) { return 0; }
  for(uint32_t i = 0; i < count; ++i) {
    uint32_t size = read_be(4);
    uint16_t selector = read_be(2);
    read_be(2);
    char name[56];
    for(size_t j = 0; j < sizeof(name); ++j) { name[j] = inb(FW_CFG_DATA); }
    if(memcmp(name, key, sizeof(key))) { continue; }
    if(!size || size > 12 || selector < 0x20 || selector >= 0x4000) { return 0; }
    outw(FW_CFG_SELECT, selector);
    uint64_t utc = 0;
    for(uint32_t j = 0; j < size; ++j) {
      uint8_t digit = inb(FW_CFG_DATA);
      if(digit < '0' || digit > '9') { return 0; }
      utc = utc * 10 + digit - '0';
    }
    return utc;
  }
  return 0;
}

int fw_cfg_read_boot_utc(uint64_t* utc) {
  ioport_region_t* ports;
  *utc = 0;
  int rc = ioport_reserve(FW_CFG_SELECT, 2, &ports);
  if(rc) { return rc; }
  outw(FW_CFG_SELECT, 0);
  if(read_be(4) == 0x51454d55) { // "QEMU"
    *utc = read_directory_utc();
  } else {
    rc = -ENODEV;
  }
  ioport_release(ports);
  return rc;
}
