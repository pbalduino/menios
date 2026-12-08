#ifndef MENIOS_SRC_KERNEL_DRIVERS_NET_E1000_REGS_H
#define MENIOS_SRC_KERNEL_DRIVERS_NET_E1000_REGS_H

#include <stdint.h>

// Intel 8254x SDM, chapters 3 (legacy descriptors), 13 (registers), 14 (initialization).
#define E1000_PCI_ID 0x100e8086u  // 82540EM, QEMU -device e1000
#define E1000_MMIO_SIZE 0x20000u
#define E1000_RING_SIZE 32u
#define E1000_BUFFER_SIZE 2048u
#define E1000_CTRL 0x0000
#define E1000_STATUS 0x0008
#define E1000_ICR 0x00c0
#define E1000_ITR 0x00c4
#define E1000_IMS 0x00d0
#define E1000_IMC 0x00d8
#define E1000_RCTL 0x0100
#define E1000_TCTL 0x0400
#define E1000_TIPG 0x0410
#define E1000_RDBAL 0x2800
#define E1000_RDBAH 0x2804
#define E1000_RDLEN 0x2808
#define E1000_RDH 0x2810
#define E1000_RDT 0x2818
#define E1000_RDTR 0x2820
#define E1000_RADV 0x282c
#define E1000_TDBAL 0x3800
#define E1000_TDBAH 0x3804
#define E1000_TDLEN 0x3808
#define E1000_TDH 0x3810
#define E1000_TDT 0x3818
#define E1000_TIDV 0x3820
#define E1000_TADV 0x382c
#define E1000_MTA 0x5200
#define E1000_RAL 0x5400
#define E1000_RAH 0x5404
#define E1000_CTRL_RST (1u << 26)
#define E1000_CTRL_SLU (1u << 6)
#define E1000_CTRL_ASDE (1u << 5)
#define E1000_STATUS_LU (1u << 1)
#define E1000_RCTL_EN (1u << 1)
#define E1000_RCTL_BAM (1u << 15)
#define E1000_RCTL_SECRC (1u << 26)
#define E1000_TCTL_EN (1u << 1)
#define E1000_TCTL_PSP (1u << 3)
#define E1000_ICR_TXDW (1u << 0)
#define E1000_ICR_LSC (1u << 2)
#define E1000_ICR_RXDMT0 (1u << 4)
#define E1000_ICR_RXO (1u << 6)
#define E1000_ICR_RXT0 (1u << 7)
#define E1000_IRQ_MASK (E1000_ICR_TXDW | E1000_ICR_LSC | E1000_ICR_RXDMT0 | E1000_ICR_RXO | E1000_ICR_RXT0)
#define E1000_RX_DD 1u
#define E1000_RX_EOP 2u
#define E1000_TX_DD 1u
#define E1000_TX_EOP 1u
#define E1000_TX_IFCS 2u
#define E1000_TX_RS 8u

typedef struct {
  uint64_t address;
  uint16_t length;
  uint16_t checksum;
  uint8_t status;
  uint8_t errors;
  uint16_t special;
} e1000_rx_desc_t;

typedef struct {
  uint64_t address;
  uint16_t length;
  uint8_t cso;
  uint8_t command;
  uint8_t status;
  uint8_t css;
  uint16_t special;
} e1000_tx_desc_t;

_Static_assert(sizeof(e1000_rx_desc_t) == 16, "RX descriptor layout");
_Static_assert(sizeof(e1000_tx_desc_t) == 16, "TX descriptor layout");
_Static_assert((E1000_RING_SIZE * 16) % 128 == 0, "Ring length must be a multiple of 128");
#endif
