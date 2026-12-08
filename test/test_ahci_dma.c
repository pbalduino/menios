#include <unity.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "../src/kernel/drivers/block/ahci/ahci.c"

static ahci_hba_mem_t hba;
static ahci_controller_t controller;
static ahci_port_t port;
static unsigned allocations;
static unsigned releases;
static unsigned fail_allocation;
static uint64_t clock_ns;
static bool complete_command;
static unsigned irq_registrations;
static int irq_result;
static irq_handler_fn irq_callback;
static void* irq_context;

int irq_register(uint32_t irq, irq_handler_fn handler, void* ctx,
                 const irq_config_t* config, struct irq_handle** handle) {
  TEST_ASSERT_EQUAL_UINT(11, irq);
  TEST_ASSERT_TRUE(config->level_triggered);
  TEST_ASSERT_TRUE(config->active_low);
  irq_registrations++;
  irq_callback = handler;
  irq_context = ctx;
  if(irq_result == 0) {
    *handle = (struct irq_handle*)1;
  }
  return irq_result;
}

useconds_t ns_from_boot(void) {
  clock_ns += 1000000000ull;
  if(complete_command && port.regs->ci != 0) {
    port.regs->ci = 0;
    port.regs->is = 0;
    uint16_t* identify = port.bounce.virt;
    identify[100] = 4096;
  }
  return clock_ns;
}

bool dma_buffer_alloc(dma_buffer_t* buffer, size_t size, size_t alignment,
                      phys_addr_t max_phys_addr, bool zero) {
  (void)alignment;
  (void)max_phys_addr;
  allocations++;
  if(fail_allocation == allocations) {
    return false;
  }
  buffer->virt = malloc(size);
  TEST_ASSERT_NOT_NULL(buffer->virt);
  buffer->phys = (phys_addr_t)buffer->virt;
  buffer->size = size;
  if(zero) {
    memset(buffer->virt, 0, size);
  }
  return true;
}

void dma_buffer_free(dma_buffer_t* buffer) {
  TEST_ASSERT_BITS_LOW(HBA_PxCMD_CR | HBA_PxCMD_FR, port.regs->cmd);
  releases++;
  free(buffer->virt);
  memset(buffer, 0, sizeof(*buffer));
}

void setUp(void) {
  memset(&hba, 0, sizeof(hba));
  memset(&controller, 0, sizeof(controller));
  memset(&port, 0, sizeof(port));
  controller.abar = &hba;
  port.controller = &controller;
  port.regs = &hba.ports[0];
  allocations = 0;
  releases = 0;
  fail_allocation = 0;
  clock_ns = 0;
  complete_command = false;
  irq_registrations = 0;
  irq_result = 0;
  irq_callback = NULL;
  irq_context = NULL;
}

void tearDown(void) {
  // Emulate hardware finally stopping to reclaim buffers retained by a test.
  port.regs->cmd = 0;
  ahci_port_shutdown_dma(&port);
}

static void assert_configuration_timeout(uint32_t running_bit) {
  port.regs->cmd = HBA_PxCMD_ST | HBA_PxCMD_FRE | running_bit;
  port.regs->clb = 0x12340000;
  port.regs->fb = 0x56780000;
  TEST_ASSERT_FALSE(ahci_port_configure_dma(&port));
  TEST_ASSERT_EQUAL_HEX32(0x12340000, port.regs->clb);
  TEST_ASSERT_EQUAL_HEX32(0x56780000, port.regs->fb);
  TEST_ASSERT_EQUAL_UINT(0, allocations);
  TEST_ASSERT_FALSE(ahci_port_start(&port));
}

void test_configuration_rejects_command_engine_timeout(void) {
  assert_configuration_timeout(HBA_PxCMD_CR);
}

void test_configuration_rejects_fis_engine_timeout(void) {
  assert_configuration_timeout(HBA_PxCMD_FR);
}

static void assert_shutdown_timeout(uint32_t running_bit) {
  TEST_ASSERT_TRUE(ahci_port_configure_dma(&port));
  port.regs->cmd = HBA_PxCMD_ST | HBA_PxCMD_FRE | running_bit;
  ahci_port_shutdown_dma(&port);
  TEST_ASSERT_EQUAL_UINT(0, releases);
  TEST_ASSERT_NOT_NULL(port.cmd_list.virt);
  TEST_ASSERT_NOT_NULL(port.fis.virt);
  TEST_ASSERT_NOT_NULL(port.cmd_tables.virt);
  TEST_ASSERT_NOT_NULL(port.bounce.virt);
  TEST_ASSERT_EQUAL_INT(AHCI_PORT_STATE_FAILED, port.state);
}

void test_shutdown_retains_buffers_on_command_timeout(void) {
  assert_shutdown_timeout(HBA_PxCMD_CR);
}

void test_shutdown_retains_buffers_on_fis_timeout(void) {
  assert_shutdown_timeout(HBA_PxCMD_FR);
}

void test_shutdown_releases_buffers_after_successful_stop(void) {
  TEST_ASSERT_TRUE(ahci_port_configure_dma(&port));
  TEST_ASSERT_TRUE(ahci_port_start(&port));
  ahci_port_shutdown_dma(&port);
  TEST_ASSERT_EQUAL_UINT(4, releases);
  TEST_ASSERT_NULL(port.bounce.virt);
  TEST_ASSERT_EQUAL_HEX32(0, port.regs->clb);
  TEST_ASSERT_EQUAL_HEX32(0, port.regs->fb);
  TEST_ASSERT_BITS_LOW(HBA_PxCMD_ST | HBA_PxCMD_FRE, port.regs->cmd);
  ahci_port_shutdown_dma(&port);
  TEST_ASSERT_EQUAL_UINT(4, releases);
}

void test_allocation_failures_release_only_unpublished_buffers(void) {
  for(unsigned failure = 1; failure <= 4; failure++) {
    allocations = 0;
    releases = 0;
    fail_allocation = failure;
    TEST_ASSERT_FALSE(ahci_port_configure_dma(&port));
    ahci_port_shutdown_dma(&port);
    TEST_ASSERT_EQUAL_UINT(failure - 1, releases);
    TEST_ASSERT_EQUAL_HEX32(0, port.regs->clb);
    TEST_ASSERT_EQUAL_HEX32(0, port.regs->fb);
  }
}

void test_identify_timeout_keeps_memory_and_rejects_further_transfers(void) {
  TEST_ASSERT_TRUE(ahci_port_configure_dma(&port));
  TEST_ASSERT_TRUE(ahci_port_start(&port));
  TEST_ASSERT_FALSE(ahci_port_identify(&port));
  TEST_ASSERT_EQUAL_UINT(0, releases);
  TEST_ASSERT_EQUAL_INT(AHCI_PORT_STATE_FAILED, port.state);
  TEST_ASSERT_NOT_NULL(port.bounce.virt);
  unsigned char data[AHCI_SECTOR_SIZE];
  memset(data, 0x55, sizeof(data));
  TEST_ASSERT_FALSE(ahci_port_transfer(&port, 0, data, 1, true));
  TEST_ASSERT_EACH_EQUAL_UINT8(0, port.bounce.virt, AHCI_SECTOR_SIZE);
  // A failed stop must retain the buffer used by the pending IDENTIFY as well.
  port.regs->cmd |= HBA_PxCMD_CR;
  ahci_port_shutdown_dma(&port);
  TEST_ASSERT_EQUAL_UINT(0, releases);
}

void test_identify_success_reads_capacity_from_port_buffer(void) {
  TEST_ASSERT_TRUE(ahci_port_configure_dma(&port));
  TEST_ASSERT_TRUE(ahci_port_start(&port));
  complete_command = true;
  TEST_ASSERT_TRUE(ahci_port_identify(&port));
  TEST_ASSERT_EQUAL_UINT64(4096, port.block_count);
  TEST_ASSERT_EQUAL_UINT(4, allocations);
  TEST_ASSERT_EQUAL_UINT(0, releases);
}

static void test_controller_uses_shared_irq_subscription_once(void) {
  controller.gsi = 11;
  controller.abar = &hba;
  TEST_ASSERT_TRUE(ahci_controller_enable_interrupts(&controller));
  TEST_ASSERT_TRUE(ahci_controller_enable_interrupts(&controller));
  TEST_ASSERT_EQUAL_UINT(1, irq_registrations);
  TEST_ASSERT_EQUAL_PTR(&controller, irq_context);
  TEST_ASSERT_NOT_NULL(irq_callback);
  TEST_ASSERT_BITS_HIGH(AHCI_GHC_IE | AHCI_GHC_AE, hba.ghc);
  TEST_ASSERT_FALSE(irq_callback(irq_context));  // Another device owns this IRQ.
  hba.pi = 1;
  hba.is = 1;
  hba.ports[0].is = HBA_PxIS_DHRS;
  TEST_ASSERT_TRUE(irq_callback(irq_context));
}

static void test_irq_registration_failure_does_not_enable_controller_irq(void) {
  controller.gsi = 11;
  controller.abar = &hba;
  irq_result = -EIO;
  TEST_ASSERT_FALSE(ahci_controller_enable_interrupts(&controller));
  TEST_ASSERT_FALSE(controller.irq_configured);
  TEST_ASSERT_BITS_LOW(AHCI_GHC_IE, hba.ghc);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_controller_uses_shared_irq_subscription_once);
  RUN_TEST(test_irq_registration_failure_does_not_enable_controller_irq);
  RUN_TEST(test_configuration_rejects_command_engine_timeout);
  RUN_TEST(test_configuration_rejects_fis_engine_timeout);
  RUN_TEST(test_shutdown_retains_buffers_on_command_timeout);
  RUN_TEST(test_shutdown_retains_buffers_on_fis_timeout);
  RUN_TEST(test_shutdown_releases_buffers_after_successful_stop);
  RUN_TEST(test_allocation_failures_release_only_unpublished_buffers);
  RUN_TEST(test_identify_timeout_keeps_memory_and_rejects_further_transfers);
  RUN_TEST(test_identify_success_reads_capacity_from_port_buffer);
  return UNITY_END();
}
