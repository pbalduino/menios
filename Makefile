# Tagged checkouts and source archives also need a valid Docker image tag.
GIT_BRANCH := $(or $(shell git symbolic-ref -q --short HEAD 2>/dev/null),$(shell git describe --tags --exact-match HEAD 2>/dev/null),source)
IMAGE_NAME = menios

DOCKER = $(shell which docker)
DOCKER_IMAGE = $(IMAGE_NAME):$(GIT_BRANCH)
DOCKER_RUN_FLAGS := $(shell if [ -t 1 ]; then printf -- "-it"; fi)
DOCKER_RUN_FLAGS += --rm
DOCKER_RUN_FLAGS += --platform=linux/amd64
DOCKER_ENV = $(if $(EXTRA_CFLAGS),--env EXTRA_CFLAGS="$(EXTRA_CFLAGS)",)
DOCKER_ENV += $(if $(GCOV_ENABLED),--env GCOV=$(GCOV) --env GCOV_DIR=$(GCOV_DIR),)

OS_NAME = $(shell uname -s | tr A-Z a-z)

TCP_SELFTEST ?= 0
DOCKER_ENV += --env TCP_SELFTEST=$(TCP_SELFTEST)
UDP_SELFTEST ?= 0
DOCKER_ENV += --env UDP_SELFTEST=$(UDP_SELFTEST)
TLS_CA_BUNDLE ?= config/tls/AmazonRootCA1.pem
NETWORK_CONFIG ?= config/network.conf
DOCKER_ENV += --env NETWORK_CONFIG="$(NETWORK_CONFIG)"
TIMER_SELFTEST ?= 0
DOCKER_ENV += --env TIMER_SELFTEST=$(TIMER_SELFTEST)
NET_SELFTEST ?= 0
DOCKER_ENV += --env NET_SELFTEST=$(NET_SELFTEST)

EXTRA_CFLAGS ?=
ARCH ?= x86-64
GCC_DIR = /usr/bin
LIB_DIR = src/libc

DEFAULT_CROSS_PREFIX ?= x86_64-elf
CROSS_PREFIX ?= $(DEFAULT_CROSS_PREFIX)

GCOV ?= 0
GCOV_DIR ?= $(BUILD_DIR)/gcov
GCOV_ENABLED := $(filter 1 true TRUE yes YES,$(GCOV))
GCOV_FLAGS := $(if $(GCOV_ENABLED),--coverage,)

ifneq ($(MENIOS_HOST_CC),)
USER_CC := $(MENIOS_HOST_CC)
else ifneq ($(shell command -v $(CROSS_PREFIX)-gcc 2>/dev/null),)
USER_CC := $(CROSS_PREFIX)-gcc
else
USER_CC := gcc
endif

ifneq ($(MENIOS_HOST_AR),)
USER_AR := $(MENIOS_HOST_AR)
else ifneq ($(shell command -v $(CROSS_PREFIX)-ar 2>/dev/null),)
USER_AR := $(CROSS_PREFIX)-ar
else
USER_AR := ar
endif

ifneq ($(MENIOS_HOST_OBJCOPY),)
USER_OBJCOPY := $(MENIOS_HOST_OBJCOPY)
else ifneq ($(shell command -v $(CROSS_PREFIX)-objcopy 2>/dev/null),)
USER_OBJCOPY := $(CROSS_PREFIX)-objcopy
else
USER_OBJCOPY := objcopy
endif

export MENIOS_HOST_CC := $(USER_CC)
CINCLUDE = \
	-I./include

BUILD_DIR ?= build
DISK_LAYOUT ?= ext2

OUTPUT_DIR = $(BUILD_DIR)/bin
KERNEL_DIR = src/kernel

KERNEL = $(OUTPUT_DIR)/kernel.elf

OBJDIR         = $(BUILD_DIR)/obj
LIBDIR         = lib
UACPI_OBJ      = $(OBJDIR)/uacpi
KERNEL_OBJ     = $(OBJDIR)/kernel

LWIP_SOURCES = $(wildcard lib/lwip/src/core/*.c) lib/lwip/src/core/ipv4/ip4_addr.c
LWIP_INCLUDES = -Ilib/lwip/src/include -Isrc/kernel/net/lwip

TINYCRYPT_SOURCES := $(wildcard vendor/tinycrypt/source/*.c)

EXT2_SOURCES := $(wildcard vendor/lwext4/src/*.c)
EXT2_FLAGS = -Ivendor/lwext4/include \
    -DCONFIG_HAVE_OWN_OFLAGS=0 -DCONFIG_USE_DEFAULT_CFG=1 -DCONFIG_EXT_FEATURE_SET_LVL=2 -DCONFIG_JOURNALING_ENABLE=0 \
    -DCONFIG_XATTR_ENABLE=0 -DCONFIG_EXTENTS_ENABLE=0 -DCONFIG_DEBUG_PRINTF=0 -DCONFIG_DEBUG_ASSERT=0 \
    -DCONFIG_USE_USER_MALLOC=1 -Dext4_user_malloc=kmalloc -Dext4_user_calloc=kcalloc \
    -Dext4_user_realloc=krealloc -Dext4_user_free=kfree -include kernel/heap.h
$(EXT2_SOURCES:.c=.o) src/kernel/fs/ext2/ext2.o: override CFLAGS += $(EXT2_FLAGS)

USB_SOURCES = $(wildcard vendor/libpayload-usb/*.c src/kernel/drivers/usb/*.c)
$(USB_SOURCES:.c=.o): override CFLAGS += -Ivendor/libpayload-usb/include -Ivendor/libpayload-usb

KERNEL_SRC = $(USB_SOURCES) src/libc/qsort.c src/kernel/fs/ext2/ext2.c $(EXT2_SOURCES) $(TINYCRYPT_SOURCES) src/kernel/fs/core/random.c src/kernel/drivers/random/virtio_rng.c $(LWIP_SOURCES) \
	src/kernel/fs/core/poll.c \
	src/kernel/fs/core/epoll.c \
	src/kernel/acpi/acpi.c \
	src/kernel/acpi/acpica.c \
	src/kernel/acpi/uacpi_menios.c \
	src/kernel/arch/x86_64/apic.c \
	src/kernel/arch/x86_64/percpu.c \
	src/kernel/arch/x86_64/smp.c \
	src/kernel/arch/x86_64/cpu.c \
	src/kernel/arch/x86_64/gdt.c \
	src/kernel/arch/x86_64/idt.c \
	src/kernel/arch/x86_64/irq.c \
	src/kernel/block/block_cache.c \
	src/kernel/block/block_device.c src/kernel/block/partition.c \
	src/kernel/console/ansi.c \
	src/kernel/console/console.c \
	src/kernel/console/vprintk.c \
	src/kernel/core/halt.c \
	src/kernel/core/logo.c \
	src/kernel/core/main.c \
	src/kernel/core/panic.c \
	src/kernel/core/services.c \
	src/kernel/core/workqueue.c \
	src/kernel/drivers/audio/sb/sb.c \
	src/kernel/drivers/block/ahci/ahci.c \
	src/kernel/drivers/bus/pciroot/pci.c \
	src/kernel/drivers/bus/pciroot/pciroot.c \
	src/kernel/drivers/core/driver.c \
	src/kernel/drivers/input/pointer.c src/kernel/drivers/input/ps2mouse.c src/kernel/drivers/input/ps2kb/ps2kb.c src/kernel/drivers/input/ps2kb/keytext.c \
	src/kernel/drivers/net/e1000.c \
	src/kernel/drivers/net/netdev.c \
	src/kernel/drivers/net/selftest.c \
	src/kernel/net/ethernet.c \
	src/kernel/net/ipv4.c \
	src/kernel/net/udp.c \
	src/kernel/net/tcp.c \
	src/kernel/net/tcp_socket.c \
	src/kernel/net/tcp_selftest.c \
	src/kernel/net/udp_selftest.c \
	src/kernel/net/control.c \
	src/kernel/fs/core/file.c \
	src/kernel/fs/core/pipe.c \
	src/kernel/fs/devfs/devfs.c \
	src/kernel/fs/fat32/fat32.c \
	src/kernel/fs/procfs/procfs.c \
	src/kernel/fs/tmpfs/tmpfs.c \
	src/kernel/fs/vfs/vfs.c \
	src/kernel/hw/hw.c src/kernel/hw/fw_cfg.c \
	src/kernel/hw/inventory.c \
	src/kernel/hw/ioport.c \
	src/kernel/input/keyboard.c \
	src/kernel/ipc/shm.c \
	src/kernel/ipc/posix_shm.c \
	src/kernel/framebuffer/framebuffer.c \
	src/kernel/framebuffer/fonts.c \
	src/kernel/mem/compactor.c \
	src/kernel/mem/dma.c \
	src/kernel/mem/kmalloc.c \
	src/kernel/mem/kmmap.c \
	src/kernel/mem/mem.c \
	src/kernel/mem/mem_utils.c \
	src/kernel/mem/pmm.c \
	src/kernel/mem/sbrk.c \
	src/kernel/proc/kcondvar.c \
	src/kernel/proc/kmutex.c \
	src/kernel/proc/krwlock.c \
	src/kernel/proc/ksemaphore.c \
	src/kernel/proc/kthread.c \
	src/kernel/proc/current.c \
	src/kernel/proc/smp_scheduler.c \
	src/kernel/proc/smp_selftest.c \
	src/kernel/proc/tls.c \
	src/kernel/proc/proc.c \
	src/kernel/proc/signal.c \
	src/kernel/console/serial.c \
	src/kernel/syscall/entry.c \
	src/kernel/ipc/futex.c \
	src/kernel/syscall/syscall.c \
	src/kernel/net/socket.c \
	src/kernel/net/unix_socket.c \
	src/kernel/net/socket_wait.c \
	src/kernel/timer/hpet.c \
	src/kernel/timer/lapic.c \
	src/kernel/timer/rtc.c \
	src/kernel/timer/selftest.c \
	src/kernel/timer/timer.c \
	src/kernel/timer/tsc.c \
	src/kernel/user/elf_loader.c \
	src/kernel/user/init.c \
	src/kernel/user/user_demo.c \
	src/kernel/user/vm.c \
	src/kernel/user/vm_region.c \
	src/kernel/core/rbtree.c \
	src/libc/assert.c \
	src/libc/ctype.c \
	src/libc/errno.c \
	src/libc/itoa.c \
	src/libc/string.c src/libc/unicode.c src/libc/utf8proc.c \
	src/libc/time.c

KERNEL_ASM = \
	src/kernel/arch/x86_64/uaccess.S \
	src/kernel/arch/x86_64/context_switch.S \
	src/kernel/arch/x86_64/ap_entry.S \
	src/kernel/arch/x86_64/proc_entry.S \
	src/kernel/arch/x86_64/lgdt.s \
	src/kernel/arch/x86_64/lidt.s \
	src/kernel/arch/x86_64/pit.s \
	src/kernel/arch/x86_64/user_mode.S
KERNEL_OBJS = $(patsubst %.c, %.o, $(KERNEL_SRC))
KERNEL_ASM_GAS_OBJS = $(patsubst %.S, %.o, $(filter %.S,$(KERNEL_ASM)))
KERNEL_ASM_NASM_OBJS = $(patsubst %.s, %.o, $(filter %.s,$(KERNEL_ASM)))

UACPI_SRC = \
	vendor/uacpi/osi.c \
	vendor/uacpi/tables.c \
	vendor/uacpi/opregion.c \
	vendor/uacpi/io.c \
	vendor/uacpi/mutex.c \
	vendor/uacpi/default_handlers.c \
	vendor/uacpi/stdlib.c \
	vendor/uacpi/sleep.c \
	vendor/uacpi/event.c \
	vendor/uacpi/types.c \
	vendor/uacpi/shareable.c \
	vendor/uacpi/resources.c \
	vendor/uacpi/utilities.c \
	vendor/uacpi/interpreter.c \
	vendor/uacpi/registers.c \
	vendor/uacpi/notify.c \
	vendor/uacpi/opcodes.c \
	vendor/uacpi/namespace.c \
	vendor/uacpi/uacpi.c
UACPI_OBJS := $(patsubst %.c, %.o, $(UACPI_SRC))

OBJS = $(KERNEL_OBJS) $(KERNEL_ASM_GAS_OBJS) $(KERNEL_ASM_NASM_OBJS) $(UACPI_OBJS)
USER_ELF = $(OBJDIR)/usermode/user_demo.elf
USER_ELF_OBJ = $(OBJDIR)/usermode/user_demo_elf.o
USER_ELF_SYMBOL := $(subst .,_,$(subst /,_,$(USER_ELF)))
OBJS += $(USER_ELF_OBJ)

INIT_ELF = $(OBJDIR)/usermode/init.elf
INIT_ELF_OBJ = $(OBJDIR)/usermode/init_elf.o
INIT_ELF_SYMBOL := $(subst .,_,$(subst /,_,$(INIT_ELF)))
OBJS += $(INIT_ELF_OBJ)

KERNEL_OBJ_FILES = $(addprefix $(KERNEL_OBJ)/,$(sort $(OBJS)))

SHELL_CHECK_ELF = $(OBJDIR)/usermode/shell_check.elf
MOSH_ELF = $(OBJDIR)/usermode/mosh.elf
ECHO_ELF = $(OBJDIR)/usermode/echo.elf
CAT_ELF = $(OBJDIR)/usermode/cat.elf
ENV_ELF = $(OBJDIR)/usermode/env.elf
TRUE_ELF = $(OBJDIR)/usermode/true.elf
FALSE_ELF = $(OBJDIR)/usermode/false.elf
MOE_ELF = $(OBJDIR)/usermode/moe.elf
LS_ELF = $(OBJDIR)/usermode/ls.elf
KILL_ELF = $(OBJDIR)/usermode/kill.elf
PS_ELF = $(OBJDIR)/usermode/ps.elf
STAT_ELF = $(OBJDIR)/usermode/stat.elf
REALPATH_ELF = $(OBJDIR)/usermode/realpath.elf
MALLOC_STRESS_ELF = $(OBJDIR)/usermode/malloc_stress.elf
MEM_ELF = $(OBJDIR)/usermode/mem.elf
ALARM_DEMO_ELF = $(OBJDIR)/usermode/alarm_demo.elf
TOUCH_ELF = $(OBJDIR)/usermode/touch.elf
SHUTDOWN_ELF = $(OBJDIR)/usermode/shutdown.elf
MKNOD_ELF = $(OBJDIR)/usermode/mknod.elf

NET_CHECK_ELF = $(OBJDIR)/usermode/net_check.elf

NETCTL_ELF = $(OBJDIR)/usermode/netctl.elf
NET_STACK_CHECK_ELF = $(OBJDIR)/usermode/net_stack_check.elf

SIMPLE_UTILS = mouse unicode-demo mount umount ln readlink lsh less grep xargs motd gzip tar uptime crond crontab date tzselect tcc tlsclock
SIMPLE_UTIL_ELFS = $(addprefix $(OBJDIR)/usermode/,$(addsuffix .elf,$(SIMPLE_UTILS)))
USER_PROGRAM_ELFS = $(SIMPLE_UTIL_ELFS) $(MOE_ELF) $(NETCTL_ELF) $(NET_STACK_CHECK_ELF) $(NET_CHECK_ELF) $(SHELL_CHECK_ELF) $(MOSH_ELF) $(ECHO_ELF) $(CAT_ELF) $(ENV_ELF) $(TRUE_ELF) $(FALSE_ELF) $(LS_ELF) $(KILL_ELF) $(PS_ELF) $(STAT_ELF) $(REALPATH_ELF) $(MALLOC_STRESS_ELF) $(MEM_ELF) $(ALARM_DEMO_ELF) $(TOUCH_ELF) $(MKNOD_ELF) $(SHUTDOWN_ELF)
USERLAND_BINS = jq curl $(SIMPLE_UTILS) moe netctl net_stack_check net_check shell_check mosh echo cat env true false ls kill ps stat realpath malloc_stress mem alarm_demo touch mknod shutdown


BINUTILS_TOOLS = as ld objdump nm ar ranlib readelf objcopy strip strings size addr2line

ARCH_FLAGS := -march=x86-64

CC_VERSION := $(shell $(GCC_DIR)/gcc --version 2>/dev/null | head -1)
ifneq ($(findstring clang,$(CC_VERSION)),)
ARCH_FLAGS := -target x86_64-unknown-elf
endif

USER_CCFLAGS = \
	-std=gnu11 \
	-nostdlib \
	-nostartfiles \
	-ffreestanding \
	-fno-stack-check \
	-fno-stack-protector \
	-I./include \
	-m64 \
	-mno-80387 \
	-mno-mmx \
	-mno-red-zone \
	-mno-sse \
	-mno-sse2 \
	$(ARCH_FLAGS)

SDK_DIR        = $(BUILD_DIR)/sdk

BINUTILS_SRC_DIR := vendor/binutils-2.45
BINUTILS_BUILD_DIR := $(BUILD_DIR)/ports/binutils-host
BINUTILS_HOST_PREFIX := $(abspath $(BUILD_DIR)/toolchains/host)
BINUTILS_NATIVE_PREFIX := $(abspath $(BUILD_DIR)/toolchains/native)
BINUTILS_CONFIGURE_FLAGS := --disable-nls --disable-gdb --disable-gprof --disable-libdecnumber --disable-gold
BINUTILS_NATIVE_BUILD_DIR := $(BUILD_DIR)/ports/binutils-guest
SDK_INCLUDE_DIR = $(SDK_DIR)/include
SDK_LIB_DIR     = $(SDK_DIR)/lib
SDK_BIN_DIR     = $(SDK_DIR)/bin
SDK_OBJ_DIR     = $(SDK_DIR)/obj

PTHREAD_SOURCES = user/libc/pthread.c user/libc/pthread_keys.c user/libc/pthread_attr.c \
	user/libc/pthread_syncattr.c user/libc/pthread_sync.c

USERLIBC_SOURCES = user/libc/dlfcn.c user/libc/multibyte.c user/libc/wideio.c user/libc/dirname.c src/libc/zoneinfo.c user/libc/symlink.c src/libc/qsort.c user/libc/mount.c user/libc/getrandom.c \
	user/libc/threads.c \
	$(PTHREAD_SOURCES) \
	user/libc/init.c \
	user/libc/stdlib.c \
	user/libc/stdio.c \
	user/libc/input.c \
	user/libc/environ.c \
	user/libc/dirent.c \
	user/libc/realpath.c \
	src/libc/ctype.c \
	src/libc/assert.c \
	src/libc/errno.c \
	src/libc/fcntl.c \
	src/libc/itoa.c \
	src/libc/locale.c src/libc/catalog.c src/libc/collation.c src/libc/monetary.c \
	src/libc/mman.c \
	src/libc/brk.c \
	src/libc/sysv_ipc.c \
	src/libc/string.c src/libc/unicode.c src/libc/utf8proc.c \
	src/libc/time.c \
	src/libc/signal.c \
	src/libc/unistd.c \
	src/libc/stat.c \
	src/libc/dns_wire.c \
	src/libc/netdb.c \
	src/libc/inet.c \
	src/libc/socket.c \
	src/libc/poll.c

$(SDK_OBJ_DIR)/src/libc/dns_wire.o $(SDK_OBJ_DIR)/src/libc/netdb.o: src/libc/dns_wire.h include/netdb.h include/menios/resolver.h

CRT_SOURCES = user/crt/crt0.S

USERLIBC_CFLAGS = $(USER_CCFLAGS) -Iuser/libc

USERLIBC_OBJS = $(patsubst %.c,$(SDK_OBJ_DIR)/%.o,$(USERLIBC_SOURCES))
$(addprefix $(SDK_OBJ_DIR)/,user/libc/pthread.o user/libc/init.o user/libc/dlfcn.o src/libc/unistd.o): include/menios/rtld.h
$(SDK_OBJ_DIR)/user/libc/dlfcn.o: include/dlfcn.h include/menios/pthread_internal.h
$(patsubst %.c,$(SDK_OBJ_DIR)/%.o,$(PTHREAD_SOURCES)): include/pthread.h include/menios/pthread_internal.h
$(addprefix $(SDK_OBJ_DIR)/,src/libc/errno.o src/libc/string.o src/libc/time.o src/libc/locale.o user/libc/environ.o user/libc/stdio.o): include/menios/pthread_internal.h
src/kernel/proc/proc.o src/kernel/proc/current.o: override CFLAGS += -g
# Keep the deadline dispatch and mutex return paths optimized and unwindable.
src/kernel/proc/proc.o src/kernel/proc/kmutex.o: override CFLAGS += -O2 -fno-omit-frame-pointer -fno-optimize-sibling-calls
$(SDK_OBJ_DIR)/user/libc/stdio.o $(SDK_OBJ_DIR)/src/libc/monetary.o $(SDK_OBJ_DIR)/user/libc/wideio.o: private USERLIBC_CFLAGS += -msse2 -m80387
$(SDK_OBJ_DIR)/user/libc/multibyte.o: include/wchar.h include/menios/pthread_internal.h
$(SDK_OBJ_DIR)/user/libc/stdio.o $(SDK_OBJ_DIR)/user/libc/wideio.o: include/menios/stdio_internal.h user/libc/stdio_private.h include/wchar.h
CRT_OBJS = $(patsubst %.S,$(SDK_OBJ_DIR)/%.o,$(CRT_SOURCES))

SDK_LIB = $(SDK_LIB_DIR)/libmeniosc.a
SDK_STARTUP = $(SDK_LIB_DIR)/crt0.o
SDK_LINKER_SCRIPT = $(SDK_LIB_DIR)/user_elf.ld

ifeq ($(OS_NAME),linux)
USERLAND_DEPS := sdk doom $(USER_ELF) $(USER_PROGRAM_ELFS)
BUILD_DEPS := userland $(OBJS)
else
USERLAND_DEPS := docker
BUILD_DEPS := docker
endif

-include $(OBJS:.o=.d)

override CFLAGS += \
    -Wall \
    -Wextra \
		-Winline \
		-Wfatal-errors \
		-Wno-unused-parameter \
		-static \
    -std=gnu11 \
		-nostdinc \
		-nostdlib \
    -ffreestanding \
    -fno-lto \
    -fno-stack-check \
    -fno-stack-protector \
    -fno-pie \
    -m64 \
    -mno-80387 \
    -mno-mmx \
    -mno-red-zone \
    -mno-sse \
    -mno-sse2 \
    -mcmodel=kernel \
        -DMENIOS_KERNEL \
        -DACPI_DEBUG_OUTPUT \
        -DUACPI_KERNEL_INITIALIZATION
override CFLAGS += $(EXTRA_CFLAGS)
override CFLAGS += $(ARCH_FLAGS)

override CPPFLAGS := \
    $(CINCLUDE) \
    $(CPPFLAGS) \
    -MMD \
    -MP

override LDFLAGS += \
    -static \
		--no-dynamic-linker \
		-L$(LIBDIR) \
		-z noexecstack \
    -T linker.ld \
    -m elf_x86_64 \
    -nostdlib \
    -z max-page-size=0x1000 \
    -z text

override NASMFLAGS += \
    -Wall \
    -f elf64

GCC_KERNEL_OPTS = \
		$(CPPFLAGS) \
		$(CFLAGS)

GCC = $(GCC_DIR)/gcc
LD = $(GCC_DIR)/ld
NASM = $(GCC_DIR)/nasm
OBJCOPY = $(GCC_DIR)/objcopy
AR = $(GCC_DIR)/ar

QEMU_MEMORY = size=2G,maxmem=2G
QEMU_X86_64 = qemu-system-x86_64
QEMU_LOG_FILE=com1.log
QEMU_RNG ?= -device vmgenid,guid=auto -object rng-builtin,id=entropy -device virtio-rng-pci,disable-modern=on,disable-legacy=off,rng=entropy
QEMU_TLS_CLOCK ?= -fw_cfg name=opt/org.menios/tls-utc,string=$$(date -u +%s)
QEMU_NET ?= -nic user,model=e1000
QEMU_OPTS = -smp cpus=2,maxcpus=4,sockets=1,dies=1,clusters=1,cores=2 \
	-vga std \
	$(QEMU_NET) $(QEMU_RNG) $(QEMU_TLS_CLOCK) \
	-no-reboot \
	-M q35 \
	-m $(QEMU_MEMORY) \
	-device ahci,id=ahci \
	-device ide-hd,drive=hd0,bus=ahci.0 \
	-drive file=$(IMAGE_NAME).hdd,format=raw,if=none,id=hd0 \
	-usb \
	-device usb-ehci,id=ehci \
	-device usb-mouse \
	-serial file:$(QEMU_LOG_FILE),append=on \
	-monitor stdio \
	-d int \
	-M hpet=on \
	-rtc base=utc,clock=host \
	-device isa-debug-exit,iobase=0xf4,iosize=0x04
# -hda $(IMAGE_NAME).hdd \
# -usb \
#	-device usb-kbd \
# -device usb-ehci,id=ehci \
# -device usb-mouse \
# -device usb-kbd \


define assert_tools
	@for tool in $(1); do \
		if ! command -v $$tool >/dev/null 2>&1; then \
			echo "Missing required tool: $$tool"; \
			exit 1; \
		fi; \
	done
endef

BUILD_REQUIRED_TOOLS := zic sgdisk mformat mmd mcopy xorriso $(if $(filter ext2,$(DISK_LAYOUT)),mke2fs debugfs)


LIMINE_PATH ?= $(shell command -v limine 2>/dev/null)
ifeq ($(LIMINE_PATH),)
LIMINE_PATH := $(OUTPUT_DIR)/limine
endif
LIMINE_DIR := $(dir $(LIMINE_PATH))
LIMINE_ASSETS := \
	limine-bios.sys \
	limine-bios-cd.bin \
	limine-uefi-cd.bin \
	limine-bios-pxe.bin \
	limine-bios-hdd.h \
	limine.h
LIMINE_EFI := \
	BOOTX64.EFI \
	BOOTIA32.EFI \
	BOOTAA64.EFI \
	BOOTRISCV64.EFI \
	BOOTLOONGARCH64.EFI

.PHONY: clean
all: build

.PHONY: check
check:
	cppcheck  --force -q --enable=performance,information,missingInclude -I./include -I/Library/Developer/CommandLineTools/usr/lib/clang/14.0.3/include --error-exitcode=3 ./src/kernel

.PHONY: clean
clean:
	rm -rf $(BUILD_DIR)
	rm -f $(OBJS) $(OBJS:.o=.d)
	mkdir -p $(OUTPUT_DIR)

.PHONY: docker
docker:
ifeq ($(OS_NAME),linux)
	@echo Skipping Docker
else
	@if $(DOCKER) image inspect "$(DOCKER_IMAGE)" >/dev/null 2>&1 && \
	    $(DOCKER) run --rm --platform linux/amd64 "$(DOCKER_IMAGE)" sh -ec \
	      'for tool in mke2fs debugfs e2fsck dumpe2fs; do command -v "$$tool" >/dev/null || exit 1; done'; then \
		echo "Using $(DOCKER_IMAGE) with e2fsprogs"; \
	else \
		echo "Building $(DOCKER_IMAGE) with the required filesystem tools"; \
		$(DOCKER) build --platform linux/amd64 -t "$(DOCKER_IMAGE)" .; \
	fi
endif

.PHONY: console
console: docker
ifeq ($(OS_NAME),linux)
	@echo "Skipping Docker console on Linux host"
else
	$(DOCKER) run -it --rm $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/bash
endif

$(LWIP_SOURCES:.c=.o) src/kernel/net/tcp.o: override CFLAGS += $(LWIP_INCLUDES)

$(TINYCRYPT_SOURCES:.c=.o) src/kernel/fs/core/random.o: override CPPFLAGS += -Ivendor/tinycrypt/include

$(SDK_OBJ_DIR)/%.o: %.c
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(USER_CC) $(USERLIBC_CFLAGS) $(EXTRA_CFLAGS) -c $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --platform=linux/amd64 --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(SDK_OBJ_DIR)/%.o: %.S
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(USER_CC) $(USERLIBC_CFLAGS) $(EXTRA_CFLAGS) -c $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --platform=linux/amd64 --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

ZLIB_DIR = $(BINUTILS_SRC_DIR)/zlib
ZLIB_OBJECTS = $(addprefix $(SDK_OBJ_DIR)/zlib/,$(addsuffix .o,inflate inftrees inffast zutil adler32 crc32))
ifeq ($(OS_NAME),linux)
$(SDK_OBJ_DIR)/zlib/%.o: $(ZLIB_DIR)/%.c
	@mkdir -p $(dir $@)
	$(USER_CC) $(USERLIBC_CFLAGS) -DZ_SOLO -DZLIB_CONST -c $< -o $@

$(SDK_LIB_DIR)/libzinflate.a: $(ZLIB_OBJECTS)
	@mkdir -p $(dir $@)
	$(USER_AR) rcs $@ $^

else
$(SDK_LIB_DIR)/libzinflate.a:
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --platform=linux/amd64 --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make $@"
endif

$(SDK_LIB_DIR)/libmeniostls.a: vendor/mbedtls-dist/mbedtls-3.6.8.tar.bz2 $(wildcard ports/mbedtls/*) $(SDK_DIR)/.headers-stamp $(SDK_DIR)/.tools-stamp
ifeq ($(OS_NAME),linux)
	ports/mbedtls/build.sh
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --platform=linux/amd64 --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make $@"
endif

$(OBJDIR)/usermode/tlsclock.elf: $(SDK_LIB_DIR)/libmeniostls.a
$(OBJDIR)/usermode/tlsclock.elf: private TLS_CLOCK_LIB = $(SDK_LIB_DIR)/libmbedcrypto.a

$(OBJDIR)/usermode/gzip.elf: $(SDK_LIB_DIR)/libzinflate.a
$(OBJDIR)/usermode/gzip.elf: private EXTRA_CFLAGS += -DZ_SOLO -DZLIB_CONST -I$(ZLIB_DIR)
$(SDK_LIB_DIR)/libpthread.a: $(patsubst %.c,$(SDK_OBJ_DIR)/%.o,$(PTHREAD_SOURCES))
ifeq ($(OS_NAME),linux)
	@mkdir -p $(SDK_LIB_DIR)
	$(USER_AR) rcs $@ $^
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --platform=linux/amd64 --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

# Existing callers use the original math helpers from libc without -lm.
LIBC_MATH_MEMBERS = fmodl.o copysignl.o $(foreach name,fabs frexp ldexp modf scalbn,$(addsuffix .o,$(name) $(name)f $(name)l)) __fpclassifyl.o __signbitl.o
SDK_LIBM = $(SDK_LIB_DIR)/libm.a

$(SDK_LIBM): vendor/musl-dist/musl-1.2.5.tar.gz vendor/musl-dist/COPYRIGHT vendor/musl-dist/MATH-NOTICES ports/libm/build.sh ports/libm/libm.mk
ifeq ($(OS_NAME),linux)
	CC="$(USER_CC)" AR="$(USER_AR)" ports/libm/build.sh $< $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make $@"
endif

WCHAR_OBJ = $(SDK_OBJ_DIR)/musl-wide.o
$(WCHAR_OBJ): vendor/musl-dist/musl-1.2.5.tar.gz ports/wchar/build.sh ports/wchar/wchar.mk ports/wchar/format.c ports/wchar/stdio.patch
ifeq ($(OS_NAME),linux)
	CC="$(USER_CC)" LD="$(LD)" OBJCOPY="$(USER_OBJCOPY)" ports/wchar/build.sh $< $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make $@"
endif

SDK_PIC_DIR = $(SDK_OBJ_DIR)/pic
SDK_SHARED_LINK = $(SDK_LIB_DIR)/shared
SDK_SHARED_C = $(SDK_LIB_DIR)/libmeniosc.so.1
SDK_SHARED_M = $(SDK_LIB_DIR)/libm.so.1
SDK_PIC_OBJS = $(patsubst %.c,$(SDK_PIC_DIR)/%.o,$(USERLIBC_SOURCES))
SDK_SO_FLAGS = -shared --hash-style=sysv -z now -z relro -z noexecstack -z defs

.PHONY: sdk-shared
ifeq ($(OS_NAME),linux)
sdk-shared: $(SDK_LIB_DIR)/libdl.a $(SDK_SHARED_LINK)/libmeniosc.so $(SDK_SHARED_LINK)/libc.so $(SDK_SHARED_LINK)/libdl.so $(SDK_SHARED_LINK)/libpthread.so $(SDK_SHARED_LINK)/libm.so $(SDK_LIB_DIR)/crt0-dynamic.o
$(SDK_PIC_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(USER_CC) $(USERLIBC_CFLAGS) $(EXTRA_CFLAGS) -fPIC -DMENIOS_SHARED_LIBC -MMD -MP -c $< -o $@
-include $(SDK_PIC_OBJS:.o=.d)
$(SDK_PIC_DIR)/src/libc/locale.o: $(BUILD_DIR)/generated/locales.inc
$(SDK_PIC_DIR)/src/libc/locale.o: private USERLIBC_CFLAGS += -I$(BUILD_DIR)/generated
$(SDK_PIC_DIR)/user/libc/stdio.o $(SDK_PIC_DIR)/src/libc/monetary.o $(SDK_PIC_DIR)/user/libc/wideio.o: private USERLIBC_CFLAGS += -msse2 -m80387
$(SDK_PIC_DIR)/musl-wide.o: vendor/musl-dist/musl-1.2.5.tar.gz $(wildcard ports/wchar/*)
	MENIOS_PIC=-fPIC CC="$(USER_CC)" LD="$(LD)" OBJCOPY="$(USER_OBJCOPY)" ports/wchar/build.sh $< $@
$(SDK_PIC_DIR)/libm.a: vendor/musl-dist/musl-1.2.5.tar.gz $(wildcard ports/libm/*)
	MENIOS_PIC=-fPIC CC="$(USER_CC)" AR="$(USER_AR)" ports/libm/build.sh $< $@
$(SDK_LIB_DIR)/libdl.a: $(SDK_OBJ_DIR)/user/libc/dlfcn.o
	@mkdir -p $(dir $@)
	$(USER_AR) rcs $@ $<
$(SDK_SHARED_LINK)/libmeniosc.so $(SDK_SHARED_LINK)/libc.so $(SDK_SHARED_LINK)/libpthread.so $(SDK_SHARED_LINK)/libdl.so: $(SDK_SHARED_C)
	@mkdir -p $(dir $@)
	printf 'INPUT ( libmeniosc.so.1 )\n' > $@
$(SDK_SHARED_LINK)/libm.so: $(SDK_SHARED_M)
	@mkdir -p $(dir $@)
	printf 'INPUT ( libm.so.1 )\n' > $@
$(SDK_SHARED_M): $(SDK_PIC_DIR)/libm.a
	@mkdir -p $(dir $@)
	$(LD) $(SDK_SO_FLAGS) -soname $(@F) --whole-archive $< -o $@.tmp
	mv $@.tmp $@
$(SDK_SHARED_C): $(SDK_PIC_OBJS) $(SDK_PIC_DIR)/musl-wide.o $(SDK_SHARED_M)
	$(LD) $(SDK_SO_FLAGS) -soname $(@F) -o $@.tmp $^ $(shell $(USER_CC) -print-libgcc-file-name)
	mv $@.tmp $@
else
sdk-shared:
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --platform=linux/amd64 --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make sdk-shared"
endif
sdk userland: sdk-shared

$(SDK_LIB): $(USERLIBC_OBJS) $(SDK_LIBM) $(WCHAR_OBJ)
ifeq ($(OS_NAME),linux)
	@rm -f $@.tmp
	$(USER_AR) rcs $@.tmp $(USERLIBC_OBJS) $(WCHAR_OBJ)
	printf 'OPEN %s\nADDLIB %s (%s)\nSAVE\nEND\n' $@.tmp $(SDK_LIBM) "$(LIBC_MATH_MEMBERS)" | $(USER_AR) -M
	mv $@.tmp $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make $@"
endif

$(SDK_LIB_DIR)/crt0.o $(SDK_LIB_DIR)/crt0-dynamic.o: $(SDK_LIB_DIR)/%.o: $(SDK_OBJ_DIR)/user/crt/%.o
ifeq ($(OS_NAME),linux)
	@mkdir -p $(SDK_LIB_DIR)
	cp $< $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --platform=linux/amd64 --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(SDK_LINKER_SCRIPT): linker/user_elf.ld.S include/kernel/vm_layout.h
ifeq ($(OS_NAME),linux)
	@mkdir -p $(SDK_LIB_DIR)
	$(GCC) -E -P -x assembler-with-cpp -Iinclude $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --platform=linux/amd64 --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(SDK_DIR)/.headers-stamp: $(shell find include -type f)
ifeq ($(OS_NAME),linux)
	@rm -rf $(SDK_INCLUDE_DIR)
	@mkdir -p $(SDK_INCLUDE_DIR)
	cp -R include/. $(SDK_INCLUDE_DIR)/
	cp $(ZLIB_DIR)/zlib.h $(ZLIB_DIR)/zconf.h $(SDK_INCLUDE_DIR)/
	@touch $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --platform=linux/amd64 --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(SDK_DIR)/.tools-stamp: $(SDK_LIB) $(SDK_STARTUP) tools/menios-gcc.sh tools/menios-ar.sh tools/menios-ranlib.sh
ifeq ($(OS_NAME),linux)
	@mkdir -p $(SDK_BIN_DIR)
	cp tools/menios-gcc.sh $(SDK_BIN_DIR)/menios-gcc
	chmod +x $(SDK_BIN_DIR)/menios-gcc
	cp tools/menios-ar.sh $(SDK_BIN_DIR)/menios-ar
	cp tools/menios-ar.sh $(SDK_BIN_DIR)/x86_64-menios-ar
	chmod +x $(SDK_BIN_DIR)/menios-ar $(SDK_BIN_DIR)/x86_64-menios-ar
	cp tools/menios-ranlib.sh $(SDK_BIN_DIR)/menios-ranlib
	cp tools/menios-ranlib.sh $(SDK_BIN_DIR)/x86_64-menios-ranlib
	chmod +x $(SDK_BIN_DIR)/menios-ranlib $(SDK_BIN_DIR)/x86_64-menios-ranlib
	@touch $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --platform=linux/amd64 --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

.PHONY: sdk
sdk: docker $(SDK_LIB_DIR)/crt0-dynamic.o $(SDK_LIB_DIR)/libmeniostls.a $(SDK_LIB) $(SDK_LIB_DIR)/libzinflate.a $(SDK_LIB_DIR)/libpthread.a $(SDK_STARTUP) $(SDK_LINKER_SCRIPT) $(SDK_DIR)/.headers-stamp $(SDK_DIR)/.tools-stamp

.PHONY: timer-selftest-config
$(BUILD_DIR)/.timer-selftest-config: timer-selftest-config
	@mkdir -p $(BUILD_DIR)
	@printf '%s\n' '$(TIMER_SELFTEST)' | cmp -s - $@ || printf '%s\n' '$(TIMER_SELFTEST)' > $@
src/kernel/proc/proc.o src/kernel/timer/timer.o src/kernel/proc/smp_selftest.o src/kernel/timer/selftest.o: $(BUILD_DIR)/.timer-selftest-config
src/kernel/proc/proc.o src/kernel/timer/timer.o src/kernel/proc/smp_selftest.o src/kernel/timer/selftest.o: override CFLAGS += $(if $(filter 1,$(TIMER_SELFTEST)),-DMENIOS_TIMER_SELFTEST,)

.PHONY: net-selftest-config
$(BUILD_DIR)/.net-selftest-config: net-selftest-config
	@mkdir -p $(BUILD_DIR)
	@printf '%s\n' '$(NET_SELFTEST)' | cmp -s - $@ || printf '%s\n' '$(NET_SELFTEST)' > $@

.PHONY: tcp-selftest-config
$(BUILD_DIR)/.tcp-selftest-config: tcp-selftest-config
	@mkdir -p $(BUILD_DIR)
	@printf '%s\n' '$(TCP_SELFTEST)' | cmp -s - $@ || printf '%s\n' '$(TCP_SELFTEST)' > $@
src/kernel/net/tcp_selftest.o: $(BUILD_DIR)/.tcp-selftest-config
src/kernel/net/tcp_selftest.o: override CFLAGS += $(if $(filter 1,$(TCP_SELFTEST)),-DMENIOS_TCP_SELFTEST,)

.PHONY: udp-selftest-config
$(BUILD_DIR)/.udp-selftest-config: udp-selftest-config
	@mkdir -p $(BUILD_DIR)
	@printf '%s\n' '$(UDP_SELFTEST)' | cmp -s - $@ || printf '%s\n' '$(UDP_SELFTEST)' > $@

src/kernel/net/udp_selftest.o: $(BUILD_DIR)/.udp-selftest-config
src/kernel/net/udp_selftest.o: override CFLAGS += $(if $(filter 1,$(UDP_SELFTEST)),-DMENIOS_UDP_SELFTEST,)

src/kernel/drivers/net/selftest.o: $(BUILD_DIR)/.net-selftest-config
src/kernel/drivers/net/selftest.o: override CFLAGS += $(if $(filter 1,$(NET_SELFTEST)),-DMENIOS_NET_SELFTEST,)

%.o: %.c
ifeq ($(OS_NAME),linux)
	$(GCC) $(GCC_KERNEL_OPTS) -c $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --platform=linux/amd64 --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make build"
endif

%.o: %.S
ifeq ($(OS_NAME),linux)
	$(GCC) $(GCC_KERNEL_OPTS) -c $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make build"
endif

$(KERNEL_ASM_NASM_OBJS): %.o: %.s
ifeq ($(OS_NAME),linux)
	$(NASM) -f elf64 $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make build"
endif

$(USER_ELF): src/usermode/user_demo.S $(SDK_LINKER_SCRIPT)
ifeq ($(OS_NAME),linux)
	@mkdir -p $(OBJDIR)/usermode
	$(GCC) -nostdlib -nostartfiles -ffreestanding -c src/usermode/user_demo.S -o $(OBJDIR)/usermode/user_demo.o
	$(LD) -nostdlib -static -T $(SDK_LINKER_SCRIPT) -o $@ $(OBJDIR)/usermode/user_demo.o
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(USER_ELF_OBJ): $(USER_ELF)
ifeq ($(OS_NAME),linux)
	@mkdir -p $(OBJDIR)/usermode
	$(USER_OBJCOPY) --input binary --output elf64-x86-64 --binary-architecture i386:x86-64 \
		--redefine-sym _binary_$(USER_ELF_SYMBOL)_start=user_demo_elf_start \
		--redefine-sym _binary_$(USER_ELF_SYMBOL)_end=user_demo_elf_end \
		--redefine-sym _binary_$(USER_ELF_SYMBOL)_size=user_demo_elf_size \
		$< $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(INIT_ELF): src/usermode/init.c $(SDK_LINKER_SCRIPT)
ifeq ($(OS_NAME),linux)
	@mkdir -p $(OBJDIR)/usermode
	$(GCC) $(USER_CCFLAGS) $(EXTRA_CFLAGS) -c src/usermode/init.c -o $(OBJDIR)/usermode/init.o
	$(LD) -nostdlib -static -T $(SDK_LINKER_SCRIPT) -o $@ $(OBJDIR)/usermode/init.o
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(INIT_ELF_OBJ): $(INIT_ELF)
ifeq ($(OS_NAME),linux)
	@mkdir -p $(OBJDIR)/usermode
	$(USER_OBJCOPY) --input binary --output elf64-x86-64 --binary-architecture i386:x86-64 \
		--redefine-sym _binary_$(INIT_ELF_SYMBOL)_start=init_elf_start \
		--redefine-sym _binary_$(INIT_ELF_SYMBOL)_end=init_elf_end \
		--redefine-sym _binary_$(INIT_ELF_SYMBOL)_size=init_elf_size \
		$< $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(USER_PROGRAM_ELFS): $(SDK_LINKER_SCRIPT) $(SDK_LIB) $(SDK_STARTUP)

$(MOSH_ELF): app/mosh/mosh.c | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(foreach p,$(SIMPLE_UTILS),$(eval $(OBJDIR)/usermode/$(p).elf: app/$(p)/$(p).c))
$(BUILD_DIR)/ports/tcc-0.9.27/tcc: vendor/tcc-dist/tcc-0.9.27.tar.bz2 ports/tcc/build.sh ports/tcc/menios.patch $(SDK_LIB) $(SDK_STARTUP) $(SDK_LINKER_SCRIPT) | sdk
ifeq ($(OS_NAME),linux)
	ports/tcc/build.sh
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --platform=linux/amd64 --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make $@"
endif
$(OBJDIR)/usermode/jq.elf: vendor/jq-dist/jq-1.8.2.tar.gz ports/jq/build.sh ports/jq/menios.patch $(SDK_LIB) $(SDK_LIBM) $(SDK_LIB_DIR)/libpthread.a $(SDK_DIR)/.headers-stamp $(SDK_DIR)/.tools-stamp $(SDK_LINKER_SCRIPT)
ifeq ($(OS_NAME),linux)
	ports/jq/build.sh $< $@ $(SDK_DIR)
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make $@"
endif

$(OBJDIR)/usermode/curl.elf: vendor/curl-dist/curl-8.24.0.tar.xz ports/curl/build.sh ports/curl/menios.patch $(SDK_LIB_DIR)/libmeniostls.a $(SDK_LIB) $(SDK_STARTUP) $(SDK_LINKER_SCRIPT) $(SDK_DIR)/.headers-stamp | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	ports/curl/build.sh
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make $@"
endif

$(OBJDIR)/usermode/tcc.elf: $(BUILD_DIR)/ports/tcc-0.9.27/tcc
$(OBJDIR)/usermode/crond.elf $(OBJDIR)/usermode/crontab.elf: app/cron/schedule.c app/cron/schedule.h
$(OBJDIR)/usermode/mouse.elf: app/mouse/events.c app/mouse/events.h
$(SIMPLE_UTIL_ELFS): | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $(filter %.c,$^) $(filter %/libzinflate.a,$^) $(TLS_CLOCK_LIB) -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make $@"
endif

$(ECHO_ELF): app/echo/echo.c | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(NETCTL_ELF): app/netctl/netctl.c app/netctl/tcp_tools.c app/netctl/udp_echo.c app/netctl/dhcp.c app/netctl/dhcp_client.c app/netctl/dhcp_client.h app/netctl/network.c app/netctl/network_config.c app/netctl/network_config.h
$(NET_STACK_CHECK_ELF): app/net_stack_check/net_stack_check.c app/net_stack_check/dhcp_check.h app/net_stack_check/network_check.h app/net_stack_check/tcp_check.h app/net_stack_check/poll_check.h app/net_stack_check/dns_check.h
$(NETCTL_ELF) $(NET_STACK_CHECK_ELF): $(SDK_LIB) | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $(filter %.c,$^) -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(NET_CHECK_ELF): app/net_check/net_check.c | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(SHELL_CHECK_ELF): app/shell_check/shell_check.c | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(CAT_ELF): app/cat/cat.c | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(ENV_ELF): app/env/env.c | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(TRUE_ELF): app/true/true.c | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(FALSE_ELF): app/false/false.c | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(MOE_ELF): app/moe/moe.c app/moe/buffer.c app/moe/storage.c app/moe/input.c app/moe/buffer.h app/moe/storage.h app/moe/input.h | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $(filter %.c,$^) -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(LS_ELF): app/ls/ls.c | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(STAT_ELF): app/stat/stat.c | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(REALPATH_ELF): app/realpath/realpath.c | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(PS_ELF): app/ps/ps.c | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(MEM_ELF): app/mem/mem.c | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(ALARM_DEMO_ELF): app/alarm_demo/alarm_demo.c | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(TOUCH_ELF): app/touch/touch.c | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(MKNOD_ELF): app/mknod/mknod.c | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(SHUTDOWN_ELF): app/shutdown/shutdown.c | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(MALLOC_STRESS_ELF): app/malloc_stress/malloc_stress.c | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(KILL_ELF): app/kill/kill.c | sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(dir $@)
	$(SDK_BIN_DIR)/menios-gcc $(EXTRA_CFLAGS) $< -o $@
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' $@"
endif

$(OBJDIR)/usermode:
	@mkdir -p $@

$(OBJDIR)/kernel:
	@mkdir -p $@


.PHONY: userland
ifeq ($(OS_NAME),linux)
userland: $(OUTPUT_DIR)/ld-menios-x86-64.so.1
$(OUTPUT_DIR)/ld-menios-x86-64.so.1: $(wildcard user/ld/*) include/dlfcn.h include/signal.h include/menios/rtld.h include/menios/elf64.h include/menios/elf_plan.h include/menios/image.h include/menios/syscall.h include/menios/syscall_user.h
	sh user/ld/build.sh $@
endif

userland: $(USERLAND_DEPS) doom $(OBJDIR)/usermode/curl.elf $(OBJDIR)/usermode/jq.elf
ifeq ($(OS_NAME),linux)
	@$(MAKE) sdk $(USER_ELF) $(USER_PROGRAM_ELFS)
	@rm -rf $(OUTPUT_DIR)/bin
	@mkdir -p $(OUTPUT_DIR)/bin
	cp $(USER_ELF) $(OUTPUT_DIR)/bin/user_demo
	@for prog in $(USERLAND_BINS); do \
		cp $(OBJDIR)/usermode/$$prog.elf $(OUTPUT_DIR)/bin/$$prog; \
	done
	@if [ -f "$(OUTPUT_DIR)/doom.elf" ]; then \
		echo "[DOOM] Installing doom.elf into $(OUTPUT_DIR)/bin"; \
		cp $(OUTPUT_DIR)/doom.elf $(OUTPUT_DIR)/bin/doom; \
	else \
		echo "[DOOM] doom.elf not linked (libc gaps), skipping binary install"; \
	fi
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make EXTRA_CFLAGS='$(EXTRA_CFLAGS)' userland"
endif

.PHONY: build
ifneq ($(filter binutils binutils-native,$(MAKECMDGOALS)),)
build: binutils-native
endif
build: $(BUILD_DEPS)
ifeq ($(OS_NAME),linux)
	@set -eux

	if [ ! -x "$(NASM)" ]; then echo "Missing required tool: $(NASM)"; exit 1; fi
	if [ ! -x "$(LD)" ]; then echo "Missing required tool: $(LD)"; exit 1; fi
	$(call assert_tools,$(BUILD_REQUIRED_TOOLS))

	mkdir -p $(OUTPUT_DIR) $(KERNEL_OBJ) $(OBJDIR)/usermode
	find $(KERNEL_OBJ) -type f -delete

	$(MAKE) $(OBJS)

	@for obj in $(OBJS); do \
		dest_dir="$(KERNEL_OBJ)/$$(dirname "$$obj")"; \
		mkdir -p "$$dest_dir"; \
		cp -f "$$obj" "$$dest_dir/"; \
	done
	$(LD) $(LDFLAGS) -o $(KERNEL) $(KERNEL_OBJ_FILES)

	install -D -m 644 vendor/libpayload-usb/LICENSE $(OUTPUT_DIR)/usr/share/doc/libpayload-usb/LICENSE

	@echo Syncing Limine assets
	@set -eu; \
	limine_path="$(LIMINE_PATH)"; \
	if [ ! -x "$$limine_path" ]; then \
		echo "Limine binary not found at $$limine_path"; \
		exit 1; \
	fi; \
	limine_dir="$(LIMINE_DIR)"; \
	mkdir -p $(OUTPUT_DIR)/EFI/BOOT; \
	if [ "$$limine_path" != "$(OUTPUT_DIR)/limine" ]; then \
		cp "$$limine_path" $(OUTPUT_DIR)/limine; \
	fi; \
	chmod +x $(OUTPUT_DIR)/limine; \
	for file in $(LIMINE_ASSETS); do \
		if [ -f "$$limine_dir/$$file" ]; then \
			cp "$$limine_dir/$$file" $(OUTPUT_DIR)/; \
		fi; \
	done; \
	for file in $(LIMINE_EFI); do \
		if [ -f "$$limine_dir/$$file" ]; then \
			cp "$$limine_dir/$$file" $(OUTPUT_DIR)/EFI/BOOT/; \
		fi; \
	done; \
	for file in limine limine-bios.sys limine-bios-cd.bin limine-uefi-cd.bin BOOTX64.EFI; do \
		if [ ! -f "$(OUTPUT_DIR)/$$file" ] && [ ! -f "$(OUTPUT_DIR)/EFI/BOOT/$$file" ]; then \
			echo "Required Limine asset $$file is missing"; \
			exit 1; \
		fi; \
		done

	@if test -d "$(BINUTILS_NATIVE_PREFIX)"; then \
		python3 scripts/stage_binutils.py --dest "$(OUTPUT_DIR)/bin" "$(BINUTILS_NATIVE_PREFIX)" $(BINUTILS_TOOLS); \
	fi

	@test -r "$(NETWORK_CONFIG)" || { echo "Missing NETWORK_CONFIG: $(NETWORK_CONFIG)"; exit 1; }
	python3 scripts/build_disk.py $(IMAGE_NAME).hdd $(OUTPUT_DIR) "$(NETWORK_CONFIG)" $(DISK_LAYOUT) $(if $(DISK_SIZE_MIB),--size-mib "$(DISK_SIZE_MIB)") $(if $(LEGACY_BIN_IMAGE),--from-fat32 "$(LEGACY_BIN_IMAGE)") $(if $(TLS_CA_BUNDLE),--tls-ca-bundle "$(TLS_CA_BUNDLE)")

	@echo Building ISO
	cp limine.conf $(OUTPUT_DIR)/limine.conf
	xorriso -as mkisofs -b limine-bios-cd.bin \
        -no-emul-boot -boot-load-size 4 -boot-info-table \
        --efi-boot limine-uefi-cd.bin \
        -efi-boot-part --efi-boot-image --protective-msdos-label \
        $(OUTPUT_DIR) -o $(IMAGE_NAME).iso
	$(OUTPUT_DIR)/limine bios-install $(IMAGE_NAME).iso
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make DISK_LAYOUT=$(DISK_LAYOUT) DISK_SIZE_MIB='$(DISK_SIZE_MIB)' TLS_CA_BUNDLE='$(TLS_CA_BUNDLE)' LEGACY_BIN_IMAGE='$(LEGACY_BIN_IMAGE)' EXTRA_CFLAGS='$(EXTRA_CFLAGS)' build"
endif

.PHONY: run
run:
	$(call assert_tools,$(QEMU_X86_64))
	$(QEMU_X86_64) $(QEMU_OPTS)

.PHONY: test
test: docker
	@set -eux

ifeq ($(OS_NAME),linux)
	@echo "Testing inside Linux"
ifneq ($(GCOV_ENABLED),)
	@echo "Coverage instrumentation enabled; cleaning previous profiling data"
	@rm -rf $(GCOV_DIR)
	@mkdir -p $(GCOV_DIR)
	@find . -name '*.gcda' -delete || true
	@find . -name '*.gcov' -delete || true
endif

	$(MAKE) test-dynamic-elf test-locale test-unicode test-usb test-mouse test-ext2 test-random test-rbtree test-vm-region test-ahci-dma test-scheduler test-percpu test-timer-hardware test-kernel-tls test-exception-log test-block-cache test-workqueue test-irq-entry test-heap-lifecycle test-arena-retirement test-net test-socket test-tcp test-poll test-dns test-ls test-moe test-netctl test-cron

	$(MAKE) test-core-host

	# Host-stubbed allocator stress test exercises user/libc/stdlib.c explicitly.
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_buddy_allocator.c \
		test/unity.c \
		test/stubs.c \
		src/kernel/fs/core/file.c \
		src/kernel/fs/vfs/vfs.c \
		src/kernel/fs/core/pipe.c \
		src/kernel/fs/tmpfs/tmpfs.c \
		src/kernel/fs/devfs/devfs.c \
		src/kernel/ipc/futex.c \
		src/kernel/syscall/syscall.c \
		src/kernel/net/socket.c \
		src/kernel/net/unix_socket.c \
			src/kernel/syscall/entry.c \
		src/kernel/mem/pmm.c \
		src/kernel/console/vprintk.c \
		src/kernel/console/ansi.c \
		src/kernel/proc/kcondvar.c \
		src/kernel/proc/kmutex.c \
		src/kernel/proc/signal.c \
		src/kernel/ipc/shm.c \
		src/kernel/ipc/posix_shm.c \
		src/kernel/core/rbtree.c src/kernel/user/vm_region.c \
		src/kernel/timer/tsc.c \
		src/kernel/block/block_cache.c \
		test/stubs_framebuffer.c \
		test/stubs_fat32.c \
		src/libc/itoa.c \
		src/libc/string.c \
		src/libc/time.c \
		src/libc/errno.c \
		user/libc/stdlib.c \
	-o test/test_buddy_allocator.c.bin ; \
	echo "Testing test/test_buddy_allocator.c" ; \
	test/test_buddy_allocator.c.bin ; \
	rc=$$?; \
	rm test/test_buddy_allocator.c.bin ; \
	if [ $$rc -ne 0 ]; then exit $$rc; fi;

	# Direct allocation tests require user/libc/stdlib.c to exercise custom alignment logic.
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_malloc_direct.c \
		test/unity.c \
		test/stubs.c \
		src/kernel/fs/core/file.c \
		src/kernel/fs/vfs/vfs.c \
		src/kernel/fs/core/pipe.c \
		src/kernel/fs/tmpfs/tmpfs.c \
	src/kernel/fs/devfs/devfs.c \
		src/kernel/ipc/futex.c \
		src/kernel/syscall/syscall.c \
		src/kernel/net/socket.c \
		src/kernel/net/unix_socket.c \
			src/kernel/syscall/entry.c \
		src/kernel/mem/pmm.c \
		src/kernel/console/vprintk.c \
	src/kernel/console/ansi.c \
	src/kernel/proc/kcondvar.c \
	src/kernel/proc/kmutex.c \
	src/kernel/proc/signal.c \
	src/kernel/ipc/shm.c \
	src/kernel/ipc/posix_shm.c \
	src/kernel/core/rbtree.c src/kernel/user/vm_region.c \
	src/kernel/timer/tsc.c \
	src/kernel/block/block_cache.c \
	test/stubs_framebuffer.c \
	test/stubs_fat32.c \
	src/libc/itoa.c \
	src/libc/string.c \
	src/libc/time.c \
src/libc/errno.c \
		user/libc/stdlib.c \
	-o test/test_malloc_direct.c.bin ; \
	echo "Testing test/test_malloc_direct.c" ; \
	test/test_malloc_direct.c.bin ; \
	rc=$$?; \
	rm test/test_malloc_direct.c.bin ; \
	if [ $$rc -ne 0 ]; then exit $$rc; fi;

	# Host-stubbed malloc stats test ensures diagnostics stay consistent.
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_malloc_stats.c \
		test/unity.c \
		test/stubs.c \
		src/kernel/fs/core/file.c \
		src/kernel/fs/vfs/vfs.c \
		src/kernel/fs/core/pipe.c \
		src/kernel/fs/tmpfs/tmpfs.c \
	src/kernel/fs/devfs/devfs.c \
		src/kernel/ipc/futex.c \
		src/kernel/syscall/syscall.c \
		src/kernel/net/socket.c \
		src/kernel/net/unix_socket.c \
			src/kernel/syscall/entry.c \
		src/kernel/mem/pmm.c \
		src/kernel/console/vprintk.c \
		src/kernel/console/ansi.c \
		src/kernel/proc/kcondvar.c \
		src/kernel/proc/kmutex.c \
		src/kernel/proc/signal.c \
		src/kernel/ipc/shm.c \
		src/kernel/ipc/posix_shm.c \
		src/kernel/core/rbtree.c src/kernel/user/vm_region.c \
		src/kernel/timer/tsc.c \
		src/kernel/block/block_cache.c \
		src/libc/itoa.c \
		src/libc/string.c \
		src/libc/time.c \
		src/libc/errno.c \
		test/stubs_framebuffer.c \
		test/stubs_fat32.c \
		user/libc/stdlib.c \
	-o test/test_malloc_stats.c.bin ; \
	echo "Testing test/test_malloc_stats.c" ; \
	test/test_malloc_stats.c.bin ; \
	rc=$$?; \
	rm test/test_malloc_stats.c.bin ; \
	if [ $$rc -ne 0 ]; then exit $$rc; fi;

	# system() tests validate shell invocation semantics.
	gcc -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_system.c \
		test/unity.c \
		test/stubs.c \
		src/kernel/fs/core/file.c \
		src/kernel/fs/vfs/vfs.c \
		src/kernel/fs/core/pipe.c \
		src/kernel/fs/tmpfs/tmpfs.c \
	src/kernel/fs/devfs/devfs.c \
		src/kernel/ipc/futex.c \
		src/kernel/syscall/syscall.c \
		src/kernel/net/socket.c \
		src/kernel/net/unix_socket.c \
			src/kernel/syscall/entry.c \
		src/kernel/mem/pmm.c \
		src/kernel/console/vprintk.c \
		src/kernel/console/ansi.c \
		src/kernel/proc/kcondvar.c \
		src/kernel/proc/kmutex.c \
		src/kernel/proc/signal.c \
		src/kernel/ipc/shm.c \
		src/kernel/ipc/posix_shm.c \
		src/kernel/core/rbtree.c src/kernel/user/vm_region.c \
		src/kernel/timer/tsc.c \
		src/kernel/block/block_cache.c \
		test/stubs_framebuffer.c \
		test/stubs_fat32.c \
		src/libc/itoa.c \
		src/libc/string.c \
		src/libc/time.c \
		src/libc/errno.c \
		user/libc/stdlib.c \
	-o test/test_system.c.bin ; \
	echo "Testing test/test_system.c" ; \
	test/test_system.c.bin ; \
	rc=$$?; \
	rm test/test_system.c.bin ; \
	if [ $$rc -ne 0 ]; then exit $$rc; fi;

	# brk/sbrk compatibility shim should behave like a contiguous mmap-backed heap.
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_brk_sbrk.c \
		test/unity.c \
		test/stubs.c \
		src/kernel/fs/core/file.c \
		src/kernel/fs/vfs/vfs.c \
		src/kernel/fs/core/pipe.c \
		src/kernel/fs/tmpfs/tmpfs.c \
		src/kernel/fs/devfs/devfs.c \
		src/kernel/ipc/futex.c \
		src/kernel/syscall/syscall.c \
		src/kernel/net/socket.c \
		src/kernel/net/unix_socket.c \
			src/kernel/syscall/entry.c \
		src/kernel/mem/pmm.c \
		src/kernel/console/vprintk.c \
		src/kernel/console/ansi.c \
		src/kernel/proc/kcondvar.c \
		src/kernel/proc/kmutex.c \
		src/kernel/proc/signal.c \
		src/kernel/ipc/shm.c \
		src/kernel/ipc/posix_shm.c \
		src/kernel/core/rbtree.c src/kernel/user/vm_region.c \
		src/kernel/timer/tsc.c \
		src/kernel/block/block_cache.c \
		test/stubs_framebuffer.c \
		test/stubs_fat32.c \
		src/libc/itoa.c \
		src/libc/mman.c \
		src/libc/brk.c \
		src/libc/string.c \
		src/libc/time.c \
		src/libc/errno.c \
		user/libc/stdlib.c \
	-o test/test_brk_sbrk.c.bin ; \
	echo "Testing test/test_brk_sbrk.c" ; \
	test/test_brk_sbrk.c.bin ; \
	rc=$$?; \
	rm test/test_brk_sbrk.c.bin ; \
	if [ $$rc -ne 0 ]; then exit $$rc; fi;

	# Exercise contiguous growth independently of the host's mmap layout.
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		-Dmmap=test_arena_map -Dmunmap=test_arena_unmap -Dbrk=test_brk -Dsbrk=test_sbrk \
		test/test_brk_growth.c test/unity.c src/libc/brk.c src/libc/errno.c \
		-o test/test_brk_growth.c.bin
	test/test_brk_growth.c.bin
	rm test/test_brk_growth.c.bin

	# Kernel heap virtual range accounting tests need kmalloc.
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_heap_virtual.c \
		test/unity.c \
		test/stubs.c \
		src/kernel/fs/core/file.c \
		src/kernel/fs/vfs/vfs.c \
		src/kernel/fs/core/pipe.c \
		src/kernel/fs/tmpfs/tmpfs.c \
	src/kernel/fs/devfs/devfs.c \
		src/kernel/ipc/futex.c \
		src/kernel/syscall/syscall.c \
		src/kernel/net/socket.c \
		src/kernel/net/unix_socket.c \
			src/kernel/syscall/entry.c \
		src/kernel/mem/pmm.c \
		src/kernel/console/vprintk.c \
		src/kernel/console/ansi.c \
		src/kernel/proc/kcondvar.c \
		src/kernel/proc/kmutex.c \
		src/kernel/proc/signal.c \
		src/kernel/ipc/shm.c \
		src/kernel/ipc/posix_shm.c \
		src/kernel/core/rbtree.c src/kernel/user/vm_region.c \
		src/kernel/timer/tsc.c \
		src/kernel/mem/kmalloc.c \
		src/kernel/block/block_cache.c \
		src/libc/itoa.c \
		src/libc/string.c \
		src/libc/time.c \
		src/libc/errno.c \
		test/stubs_framebuffer.c \
		test/stubs_fat32.c \
		user/libc/stdlib.c \
	-o test/test_heap_virtual.c.bin ; \
	echo "Testing test/test_heap_virtual.c" ; \
	test/test_heap_virtual.c.bin ; \
	rc=$$?; \
	rm test/test_heap_virtual.c.bin ; \
	if [ $$rc -ne 0 ]; then exit $$rc; fi;

	# Host-stubbed allocator stress test exercises user/libc/stdlib.c explicitly.
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_malloc_stress.c \
		test/unity.c \
		test/stubs.c \
		src/kernel/fs/core/file.c \
		src/kernel/fs/vfs/vfs.c \
		src/kernel/fs/core/pipe.c \
		src/kernel/fs/tmpfs/tmpfs.c \
	src/kernel/fs/devfs/devfs.c \
		src/kernel/ipc/futex.c \
		src/kernel/syscall/syscall.c \
		src/kernel/net/socket.c \
		src/kernel/net/unix_socket.c \
			src/kernel/syscall/entry.c \
		src/kernel/mem/pmm.c \
		src/kernel/console/vprintk.c \
	src/kernel/console/ansi.c \
	src/kernel/proc/kcondvar.c \
	src/kernel/proc/kmutex.c \
	src/kernel/proc/signal.c \
	src/kernel/ipc/shm.c \
	src/kernel/ipc/posix_shm.c \
	src/kernel/core/rbtree.c src/kernel/user/vm_region.c \
	src/kernel/timer/tsc.c \
	src/kernel/block/block_cache.c \
	src/libc/itoa.c \
	src/libc/string.c \
	src/libc/time.c \
	src/libc/errno.c \
	test/stubs_framebuffer.c \
	test/stubs_fat32.c \
	user/libc/stdlib.c \
-o test/test_malloc_stress.c.bin ; \
	echo "Testing test/test_malloc_stress.c" ; \
	test/test_malloc_stress.c.bin ; \
	rc=$$?; \
	rm test/test_malloc_stress.c.bin ; \
	if [ $$rc -ne 0 ]; then exit $$rc; fi;

	# scanf family tests exercise formatted input helpers.
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_scanf.c \
		user/libc/stdio.c \
		user/libc/stdlib.c \
		src/libc/string.c \
		src/libc/errno.c \
		src/libc/time.c \
		test/stubs_framebuffer.c \
		test/stubs_fat32.c \
	-o test/test_scanf.c.bin ; \
	echo "Testing test/test_scanf.c" ; \
	test/test_scanf.c.bin ; \
	rc=$$?; \
	rm test/test_scanf.c.bin ; \
	if [ $$rc -ne 0 ]; then exit $$rc; fi;
else
	@echo "Testing inside Docker"
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test"
endif

.PHONY: test-rbtree
test-rbtree:
	@mkdir -p $(BUILD_DIR)/test
	cc -std=c11 -O2 -ffreestanding -iquote include -c src/kernel/core/rbtree.c -o $(BUILD_DIR)/test/rbtree.o
	@if nm -u $(BUILD_DIR)/test/rbtree.o | grep -Eq '_(alloc|free)_pages|_?k?(malloc|calloc|realloc|free)$$'; then exit 1; fi
	cc -std=c11 -O2 -Wall -Wextra -Werror -DMENIOS_RBTREE_PROFILE -iquote include \
		src/kernel/core/rbtree.c test/test_rbtree.c -o $(BUILD_DIR)/test/test_rbtree
	$(BUILD_DIR)/test/test_rbtree

.PHONY: check-vm test-vm-region
check-vm: build vm-check-payload test-vm-region
	python3 scripts/qemu_vm_validation.py --image $(IMAGE_NAME).hdd --payload $(OUTPUT_DIR)/vm_check.elf

.PHONY: test-random
test-random:
ifeq ($(OS_NAME),linux)
	mkdir -p $(BUILD_DIR)/tests
	cc -std=c11 -Ivendor/tinycrypt/include test/hmac_drbg_check.c $(TINYCRYPT_SOURCES) -o $(BUILD_DIR)/tests/hmac_drbg
	$(BUILD_DIR)/tests/hmac_drbg
	cc -std=gnu11 -pthread -c test/host_sync.c -o $(BUILD_DIR)/tests/random_host_sync.o
	cc -std=gnu11 -DMENIOS_HOST_TEST -DMENIOS_NO_DEBUG -Iinclude -ffunction-sections -fdata-sections \
		-c src/kernel/fs/core/file.c -o $(BUILD_DIR)/tests/random_file.o
	cc -std=gnu11 -DMENIOS_KERNEL -DMENIOS_HOST_TEST -Iinclude -Ivendor/tinycrypt/include \
		-ffunction-sections -fdata-sections test/random_kernel_check.c test/random_alloc_check.c src/kernel/fs/core/poll.c \
		$(BUILD_DIR)/tests/random_file.o $(BUILD_DIR)/tests/random_host_sync.o -pthread \
		$(TINYCRYPT_SOURCES) -Wl,--gc-sections -o $(BUILD_DIR)/tests/random_kernel
	$(BUILD_DIR)/tests/random_kernel
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-random"
endif

.PHONY: check-random
check-random: build vm-check-payload
	@for mode in host absent delayed; do \
		python3 scripts/qemu_vm_validation.py --rng $$mode --image $(IMAGE_NAME).hdd --payload $(OUTPUT_DIR)/vm_check.elf || exit 1; \
	done
	python3 scripts/qemu_random_snapshot.py --image $(IMAGE_NAME).hdd --payload $(OUTPUT_DIR)/vm_check.elf

.PHONY: test-dynamic-elf dynamic-elf-check-payload
ifeq ($(OS_NAME),linux)
test-dynamic-elf:
	sh test/dynamic_elf/test.sh
dynamic-elf-check-payload: sdk-shared $(SDK_LIB) $(SDK_STARTUP) $(SDK_LIB_DIR)/crt0-dynamic.o $(SDK_LINKER_SCRIPT) $(SDK_DIR)/.headers-stamp $(SDK_DIR)/.tools-stamp
	sh test/dynamic_elf/build.sh
else
test-dynamic-elf dynamic-elf-check-payload:
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make $@"
endif

.PHONY: elf-lifecycle-check-payload
ifeq ($(OS_NAME),linux)
elf-lifecycle-check-payload: $(SDK_LIB) $(SDK_STARTUP) $(SDK_LINKER_SCRIPT) $(SDK_DIR)/.headers-stamp $(SDK_DIR)/.tools-stamp
	@mkdir -p $(BUILD_DIR)/test/elf-lifecycle
	$(SDK_BIN_DIR)/menios-gcc -ffunction-sections -fdata-sections -c test/elf_lifecycle/archive.c -o $(BUILD_DIR)/test/elf-lifecycle/archive.o
	$(SDK_BIN_DIR)/menios-ar rcs $(BUILD_DIR)/test/elf-lifecycle/hooks.a $(BUILD_DIR)/test/elf-lifecycle/archive.o
	$(SDK_BIN_DIR)/menios-gcc -ffunction-sections -fdata-sections -Wl,--gc-sections test/elf_lifecycle/hooks.c $(BUILD_DIR)/test/elf-lifecycle/hooks.a -o $(BUILD_DIR)/test/elf-lifecycle/hooks.elf
	$(SDK_BIN_DIR)/menios-gcc -Wl,--gc-sections test/elf_lifecycle/check.c -o $(BUILD_DIR)/test/elf-lifecycle/check.elf
else
elf-lifecycle-check-payload:
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make $@"
endif

.PHONY: ipc-check-payload
ipc-check-payload: $(SDK_LIB) $(SDK_STARTUP) $(SDK_LINKER_SCRIPT) $(SDK_DIR)/.headers-stamp $(SDK_DIR)/.tools-stamp
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	$(SDK_BIN_DIR)/menios-gcc -fno-builtin test/user_ipc_check.c -o $(BUILD_DIR)/test/ipc_check.elf
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make $@"
endif

.PHONY: unicode-check-payload
unicode-check-payload: $(SDK_LIB) $(SDK_STARTUP) $(SDK_LINKER_SCRIPT) $(SDK_DIR)/.headers-stamp $(SDK_DIR)/.tools-stamp
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	MENIOS_ENABLE_SSE=1 $(SDK_BIN_DIR)/menios-gcc -fno-builtin test/user_unicode_check.c -o $(BUILD_DIR)/test/unicode_check.elf
	MENIOS_ENABLE_SSE=1 $(SDK_BIN_DIR)/menios-gcc -fno-builtin test/user_locale_check.c -o $(BUILD_DIR)/test/locale_check.elf
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make $@"
endif

.PHONY: math-check-payload
math-check-payload: $(SDK_LIB) $(SDK_STARTUP) $(SDK_LINKER_SCRIPT) $(SDK_DIR)/.headers-stamp $(SDK_DIR)/.tools-stamp
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	MENIOS_ENABLE_SSE=1 $(SDK_BIN_DIR)/menios-gcc -fno-builtin -frounding-math test/user_math_check.c -lm -o $(BUILD_DIR)/test/math_check.elf
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make $@"
endif

.PHONY: tls-check-payload
tls-check-payload: sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	$(SDK_BIN_DIR)/menios-gcc test/user_tls_check.c -L$(SDK_LIB_DIR) -lmeniostls -lmbedtls -lmbedx509 -lmbedcrypto -o $(BUILD_DIR)/test/tls_check.elf
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make $@"
endif

.PHONY: curl-check-payload
curl-check-payload: $(OBJDIR)/usermode/curl.elf
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	MENIOS_ENABLE_SSE=1 $(SDK_BIN_DIR)/menios-gcc test/user_curl_check.c -L$(SDK_LIB_DIR) -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -o $(BUILD_DIR)/test/curl_check.elf
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make $@"
endif

.PHONY: vm-check-payload
vm-check-payload: sdk
ifeq ($(OS_NAME),linux)
	@mkdir -p $(OUTPUT_DIR)
	$(SDK_BIN_DIR)/menios-gcc -g -fno-omit-frame-pointer test/user_vm_check.c test/user_uaccess_check.c test/user_fs_bench.c test/user_signal_red_zone.S test/user_signal_fp.S test/user_signal_mask.c test/user_random_check.c test/user_futex_check.c test/user_sync_check.c test/user_thread_debug.c test/user_pthread_check.c test/user_libc_threads.c -o $(OUTPUT_DIR)/vm_check.elf
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make vm-check-payload"
endif

test-vm-region:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_vm_region.c test/unity.c src/kernel/core/rbtree.c src/kernel/user/vm_region.c \
		-o $(BUILD_DIR)/test/test_vm_region
	$(BUILD_DIR)/test/test_vm_region
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		-DMENIOS_VM_REGION_PROFILE -ffunction-sections -fdata-sections test/test_vm_lazy.c test/unity.c \
		src/kernel/core/rbtree.c src/kernel/user/vm_region.c src/kernel/user/vm.c src/kernel/mem/kmmap.c \
		-Wl,--gc-sections -o $(BUILD_DIR)/test/test_vm_lazy
	$(BUILD_DIR)/test/test_vm_lazy
	gcc -std=gnu11 -pthread -c test/host_sync.c -o $(BUILD_DIR)/test/pmm_host_sync.o
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		-DMENIOS_ALLOC_PROFILE -ffunction-sections -fdata-sections test/test_pmm_accounting.c test/unity.c test/stubs.c \
		src/kernel/mem/pmm.c src/libc/errno.c $(BUILD_DIR)/test/pmm_host_sync.o -pthread -Wl,--gc-sections -o $(BUILD_DIR)/test/test_pmm_accounting
	$(BUILD_DIR)/test/test_pmm_accounting
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-vm-region"
endif

.PHONY: test-ahci-dma
test-ahci-dma:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		-ffunction-sections -fdata-sections test/test_ahci_dma.c test/unity.c -Wl,--gc-sections \
		-o $(BUILD_DIR)/test/test_ahci_dma
	$(BUILD_DIR)/test/test_ahci_dma
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-ahci-dma"
endif

.PHONY: coverage coverage-report
coverage:
	@rm -rf $(GCOV_DIR)
	@mkdir -p $(GCOV_DIR)
	$(MAKE) GCOV=1 GCOV_DIR=$(GCOV_DIR) test
	$(MAKE) GCOV=1 GCOV_DIR=$(GCOV_DIR) coverage-report
	@find . -name '*.gcda' -delete || true
	@find . -name '*.gcno' -delete || true
	@find . -name '*.gcov' -delete || true
	@find $(GCOV_DIR) -name '*.gcov.json.gz' -delete || true

coverage-report:
ifeq ($(OS_NAME),linux)
	@./scripts/gcov-report.sh $(GCOV_DIR)
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && ./scripts/gcov-report.sh $(GCOV_DIR)"
endif

.PHONY: shell
shell:
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && /bin/bash"

.PHONY: doom
doom: sdk
ifeq ($(OS_NAME),linux)
	$(MAKE) -C vendor/genericdoom -f Makefile.menios
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make sdk && make -C vendor/genericdoom -f Makefile.menios"
endif

.PHONY: build-apps
build-apps:

TEMP_DISABLE_SUPERVISION_FLAGS = -DTEMP_DISABLE_SUPERVISION

build-temp-disable:
	$(MAKE) EXTRA_CFLAGS=${TEMP_DISABLE_SUPERVISION_FLAGS} build

.PHONY: get-doom-wad
get-doom-wad:
	@echo "Preparing IWADs..."
	@if [ ! -f $(OUTPUT_DIR)/doom1.wad ]; then \
		mkdir -p $(OUTPUT_DIR); \
		curl -L https://distro.ibiblio.org/slitaz/sources/packages/d/doom1.wad -o $(OUTPUT_DIR)/doom1.wad; \
	fi
	@if [ ! -f $(OUTPUT_DIR)/doom2.wad ]; then \
		mkdir -p $(OUTPUT_DIR); \
		curl -L https://www.pc-freak.net/files/doom-wad-files/Doom2.wad -o $(OUTPUT_DIR)/doom2.wad; \
	fi
ifneq ($(strip $(DOOM1_WAD)),)
	@if [ -f "$(DOOM1_WAD)" ]; then \
		echo "Copying DOOM II IWAD from $(DOOM1_WAD)"; \
		mkdir -p $(OUTPUT_DIR); \
		cp "$(DOOM1_WAD)" $(OUTPUT_DIR)/doom2.wad; \
	else \
		echo "warn: DOOM1_WAD='$(DOOM1_WAD)' not found, skipping"; \
	fi
else
	@echo "(optional) Set DOOM1_WAD=/path/to/DOOM1.WAD before make get-doom-wad to bundle DOOM I"
endif

ifneq ($(strip $(DOOM2_WAD)),)
	@if [ -f "$(DOOM2_WAD)" ]; then \
		echo "Copying DOOM II IWAD from $(DOOM2_WAD)"; \
		mkdir -p $(OUTPUT_DIR); \
		cp "$(DOOM2_WAD)" $(OUTPUT_DIR)/doom2.wad; \
	else \
		echo "warn: DOOM2_WAD='$(DOOM2_WAD)' not found, skipping"; \
	fi
else
	@echo "(optional) Set DOOM2_WAD=/path/to/DOOM2.WAD before make get-doom-wad to bundle DOOM II"
endif

.PHONY: binutils binutils-host binutils-native
binutils: binutils-host binutils-native

ifeq ($(OS_NAME),linux)
binutils-host: $(BINUTILS_BUILD_DIR)/Makefile
	$(MAKE) -C $(BINUTILS_BUILD_DIR) MAKEINFO=true
	$(MAKE) -C $(BINUTILS_BUILD_DIR) MAKEINFO=true install

$(BINUTILS_BUILD_DIR)/Makefile: Makefile $(BINUTILS_SRC_DIR)/configure
	@mkdir -p $(BINUTILS_BUILD_DIR)
	cd $(BINUTILS_BUILD_DIR) && CC=gcc AR=ar RANLIB=ranlib $(abspath $(BINUTILS_SRC_DIR))/configure \
		--target=x86_64-menios --prefix=$(BINUTILS_HOST_PREFIX) $(BINUTILS_CONFIGURE_FLAGS)

binutils-native: $(BINUTILS_NATIVE_BUILD_DIR)/Makefile
	MENIOS_ENABLE_SSE=1 MENIOS_SDK_ROOT=$(abspath $(SDK_DIR)) $(MAKE) -C $(BINUTILS_NATIVE_BUILD_DIR) MAKEINFO=true
	MENIOS_ENABLE_SSE=1 MENIOS_SDK_ROOT=$(abspath $(SDK_DIR)) $(MAKE) -C $(BINUTILS_NATIVE_BUILD_DIR) MAKEINFO=true install
	python3 scripts/stage_binutils.py --verify "$(BINUTILS_NATIVE_PREFIX)" $(BINUTILS_TOOLS)

$(BINUTILS_NATIVE_BUILD_DIR)/Makefile: Makefile $(BINUTILS_SRC_DIR)/configure $(SDK_LIB) $(SDK_STARTUP) $(SDK_LINKER_SCRIPT) $(SDK_DIR)/.headers-stamp tools/menios-gcc.sh | sdk
	rm -rf $(BINUTILS_NATIVE_BUILD_DIR)
	mkdir -p $(BINUTILS_NATIVE_BUILD_DIR)
	cd $(BINUTILS_NATIVE_BUILD_DIR) && \
		MENIOS_SDK_ROOT=$(abspath $(SDK_DIR)) \
		MENIOS_ENABLE_SSE=1 \
		CC='$(abspath tools/menios-gcc.sh) -nostdinc' \
		AR=$(abspath tools/menios-ar.sh) \
		RANLIB=$(abspath tools/menios-ranlib.sh) \
		bu_cv_header_utime_h=yes \
		ac_cv_header_utime_h=yes \
		ac_cv_func_utime=yes \
		ac_cv_func_fchmod=yes \
		ac_cv_func_isatty=yes \
		ac_cv_func_strcspn=yes \
		ac_cv_func_strspn=yes \
		ac_cv_tls=none \
		$(abspath $(BINUTILS_SRC_DIR))/configure \
		  --host=x86_64-menios \
		  --target=x86_64-menios \
		  --prefix=$(BINUTILS_NATIVE_PREFIX) \
		  $(BINUTILS_CONFIGURE_FLAGS) \
		  --with-zstd=no
else
binutils-host binutils-native: docker
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --platform linux/amd64 --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make $@"
endif

.PHONY: test-core-host
test-core-host:
	# Skip host-unsafe tests until proper stubs land.
	@mkdir -p $(BUILD_DIR)/test
	set -e; for file in $(HOST_TEST_SRCS); do \
		gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
			$$file \
			test/unity.c \
			test/stubs.c \
			src/kernel/fs/core/file.c \
		src/kernel/fs/vfs/vfs.c \
		src/kernel/fs/core/pipe.c \
		src/kernel/fs/tmpfs/tmpfs.c \
		src/kernel/fs/procfs/procfs.c src/kernel/hw/inventory.c \
		src/kernel/drivers/net/netdev.c \
		src/kernel/fs/devfs/devfs.c \
		src/kernel/ipc/futex.c \
		src/kernel/syscall/syscall.c \
		src/kernel/net/socket.c \
		src/kernel/net/unix_socket.c \
		src/kernel/syscall/entry.c \
			src/kernel/mem/pmm.c \
			src/kernel/console/vprintk.c \
		src/kernel/console/ansi.c \
		src/kernel/proc/kcondvar.c \
		src/kernel/proc/kmutex.c \
	src/kernel/proc/signal.c \
	src/kernel/ipc/shm.c \
	src/kernel/ipc/posix_shm.c \
			src/kernel/core/rbtree.c src/kernel/user/vm_region.c \
		src/kernel/timer/tsc.c \
			src/kernel/block/block_cache.c \
		test/stubs_framebuffer.c \
		test/stubs_fat32.c \
		src/libc/itoa.c \
		src/libc/string.c src/libc/unicode.c src/libc/utf8proc.c \
		src/libc/time.c \
		src/libc/errno.c \
		-o "$(BUILD_DIR)/test/$$(basename "$$file" .c).bin" ; \
		echo "Testing $$file" ; \
		"$(BUILD_DIR)/test/$$(basename "$$file" .c).bin" ; \
		rc=$$?; \
		rm "$(BUILD_DIR)/test/$$(basename "$$file" .c).bin" ; \
		if [ $$rc -ne 0 ]; then exit $$rc; fi; \
	done;

HOST_TEST_SRCS = \
	test/test_ansi.c \
	test/test_atomic.c \
	test/test_cat.c \
	test/test_char_device_registry.c \
	test/test_context_switch.c \
	test/test_devfs_io.c \
	test/test_fat32_lfn.c \
	test/test_gpf_error.c \
	test/test_init_supervision.c \
	test/test_ioctl.c \
	test/test_kcondvar.c \
	test/test_kmutex.c \
	test/test_libc_string.c \
	test/test_malloc_realloc.c \
	test/test_mosh_exec.c \
	test/test_mosh_line.c \
	test/test_mosh_pipeline.c \
	test/test_pathconf.c \
	test/test_pf_error.c \
	test/test_pipe.c \
	test/test_pseudo_stat.c \
	test/test_shm_cleanup.c \
	test/test_shm_manager.c \
	test/test_shutdown_command.c \
	test/test_uaccess_contract.c \
	test/test_uaccess_window.c \
	test/test_signal_syscalls.c \
	test/test_signal.c \
	test/test_spinlock.c \
	test/test_syscall_alarm.c \
	test/test_syscall_cwd.c \
	test/test_syscall_finalize.c \
	test/test_syscall_getpagesize.c \
	test/test_syscall_open.c \
	test/test_syscall_shm.c \
	test/test_syscall_shutdown.c \
	test/test_time_conv.c \
	test/test_timer_dispatch.c \
	test/test_tmpfs.c \
	test/test_tsc.c \
	test/test_vfs_list.c \
	test/test_vfs_open_create.c \
	test/test_vfs_open.c \
	test/test_virtual_to_physical.c \
	test/test_vsprintk.c \
	test/test_waitpid.c

.PHONY: test-exception-log
test-exception-log:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		-ffunction-sections -fdata-sections test/test_exception_log.c test/unity.c -Wl,--gc-sections \
		-o $(BUILD_DIR)/test/test_exception_log
	$(BUILD_DIR)/test/test_exception_log
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-exception-log"
endif

.PHONY: test-ext2
test-ext2: docker
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test/ext2-root
	printf ext2test > $(BUILD_DIR)/test/ext2-root/sample
	truncate -s 4M $(BUILD_DIR)/test/ext2-ro.img
	mke2fs -q -F -t ext2 -b 1024 -g 1024 -I 128 -d $(BUILD_DIR)/test/ext2-root $(BUILD_DIR)/test/ext2-ro.img
	gcc -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		$(EXT2_FLAGS) test/test_ext2_volume.c src/kernel/fs/ext2/ext2.c $(EXT2_SOURCES) test/unity.c \
		-o $(BUILD_DIR)/test/test_ext2_volume
	$(BUILD_DIR)/test/test_ext2_volume $(BUILD_DIR)/test/ext2-ro.img
	cp $(BUILD_DIR)/test/ext2-ro.img $(BUILD_DIR)/test/ext2-crash.img
	$(BUILD_DIR)/test/test_ext2_volume $(BUILD_DIR)/test/ext2-crash.img crash
	$(BUILD_DIR)/test/test_ext2_volume $(BUILD_DIR)/test/ext2-crash.img recover
	e2fsck -fn $(BUILD_DIR)/test/ext2-ro.img
	e2fsck -fn $(BUILD_DIR)/test/ext2-crash.img
	python3 scripts/ext2_crash_validation.py $(BUILD_DIR)/test/test_ext2_volume $(BUILD_DIR)/test/ext2-ro.img
	@for field in 'Free blocks' 'Free inodes'; do \
		before=$$(dumpe2fs -h $(BUILD_DIR)/test/ext2-ro.img 2>/dev/null | grep "^$$field:"); \
		after=$$(dumpe2fs -h $(BUILD_DIR)/test/ext2-crash.img 2>/dev/null | grep "^$$field:"); \
		test -n "$$before" && test "$$before" = "$$after" || exit 1; \
	done
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-ext2"
endif

.PHONY: test-block-cache
test-block-cache:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc $(GCOV_FLAGS) -std=gnu11 -pthread -c test/host_sync.c -o $(BUILD_DIR)/test/host_sync.o
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_block_cache.c test/unity.c $(BUILD_DIR)/test/host_sync.o -pthread \
		-o $(BUILD_DIR)/test/test_block_cache
	$(BUILD_DIR)/test/test_block_cache
	gcc -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_partition.c test/unity.c -o $(BUILD_DIR)/test/test_partition
	$(BUILD_DIR)/test/test_partition
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-block-cache"
endif

.PHONY: test-workqueue
test-workqueue:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc $(GCOV_FLAGS) -std=gnu11 -pthread -c test/host_sync.c -o $(BUILD_DIR)/test/host_sync.o
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		-ffunction-sections -fdata-sections test/test_workqueue.c test/unity.c $(BUILD_DIR)/test/host_sync.o \
		-Wl,--gc-sections -pthread -o $(BUILD_DIR)/test/test_workqueue
	$(BUILD_DIR)/test/test_workqueue
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-workqueue"
endif

.PHONY: test-timer-hardware
test-timer-hardware:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_timer_hardware.c test/unity.c -o $(BUILD_DIR)/test/test_timer_hardware
	$(BUILD_DIR)/test/test_timer_hardware
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_KERNEL -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_clocksource.c test/unity.c -o $(BUILD_DIR)/test/test_clocksource
	$(BUILD_DIR)/test/test_clocksource
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		-ffunction-sections -fdata-sections test/test_hpet.c test/unity.c -Wl,--gc-sections -o $(BUILD_DIR)/test/test_hpet
	$(BUILD_DIR)/test/test_hpet
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-timer-hardware"
endif

.PHONY: test-percpu
test-percpu:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc -std=gnu11 -DMENIOS_HOST_TEST -I./include -c src/kernel/arch/x86_64/percpu.c -o $(BUILD_DIR)/test/percpu.o
	gcc -std=gnu11 -idirafter ./include test/test_percpu.c $(BUILD_DIR)/test/percpu.o -o $(BUILD_DIR)/test/test_percpu
	$(BUILD_DIR)/test/test_percpu
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-percpu"
endif

.PHONY: test-kernel-tls
test-kernel-tls:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc $(GCOV_FLAGS) -std=gnu11 -pthread -c test/host_sync.c -o $(BUILD_DIR)/test/tls_host_sync.o
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_kernel_tls.c test/unity.c $(BUILD_DIR)/test/tls_host_sync.o -pthread -o $(BUILD_DIR)/test/test_kernel_tls
	$(BUILD_DIR)/test/test_kernel_tls
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-kernel-tls"
endif

.PHONY: test-scheduler
test-scheduler:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		-ffunction-sections -fdata-sections test/test_scheduler.c test/unity.c src/kernel/proc/tls.c \
		src/kernel/user/vm.c src/kernel/core/rbtree.c src/kernel/user/vm_region.c src/kernel/fs/core/file.c -Wl,--gc-sections \
		-o $(BUILD_DIR)/test/test_scheduler
	$(BUILD_DIR)/test/test_scheduler
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-scheduler"
endif

.PHONY: test-heap-lifecycle
test-heap-lifecycle:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		-ffunction-sections -fdata-sections test/test_heap_lifecycle.c test/unity.c -Wl,--gc-sections \
		-o $(BUILD_DIR)/test/test_heap_lifecycle
	$(BUILD_DIR)/test/test_heap_lifecycle
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		-DMENIOS_ALLOC_PROFILE -DMENIOS_HEAP_VERIFY_POINTERS -ffunction-sections -fdata-sections \
		test/test_heap_lifecycle.c test/unity.c -Wl,--gc-sections -o $(BUILD_DIR)/test/test_heap_profile
	$(BUILD_DIR)/test/test_heap_profile
	gcc -std=gnu11 -pthread -c test/host_sync.c -o $(BUILD_DIR)/test/heap_host_sync.o
	for mode in "" "-DMENIOS_ALLOC_PROFILE"; do \
		gcc -std=gnu11 -DMENIOS_HOST_TEST -DMENIOS_NO_DEBUG -DUNITY_EXCLUDE_SETJMP_H -DMENIOS_KERNEL_SLAB $$mode \
		-I./include -ffunction-sections -fdata-sections test/test_heap_lifecycle.c test/unity.c \
		$(BUILD_DIR)/test/heap_host_sync.o -pthread -Wl,--gc-sections -o $(BUILD_DIR)/test/test_kernel_slab && \
		$(BUILD_DIR)/test/test_kernel_slab || exit 1; \
	done
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-heap-lifecycle"
endif

.PHONY: test-arena-retirement
test-arena-retirement:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		-ffunction-sections -fdata-sections test/test_arena_retirement.c test/unity.c -Wl,--gc-sections \
		-o $(BUILD_DIR)/test/test_arena_retirement
	$(BUILD_DIR)/test/test_arena_retirement
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		-DMENIOS_ALLOC_PROFILE -ffunction-sections -fdata-sections test/test_arena_retirement.c test/unity.c \
		-Wl,--gc-sections -o $(BUILD_DIR)/test/test_user_profile
	$(BUILD_DIR)/test/test_user_profile
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		-DMENIOS_DISABLE_SLAB -ffunction-sections -fdata-sections test/test_arena_retirement.c test/unity.c \
		-Wl,--gc-sections -o $(BUILD_DIR)/test/test_without_slabs
	$(BUILD_DIR)/test/test_without_slabs
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-arena-retirement"
endif

.PHONY: test-irq-entry
test-irq-entry:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	nasm -f elf64 test/test_irq_entry.asm -o $(BUILD_DIR)/test/test_irq_entry.o
	gcc $(GCOV_FLAGS) -std=gnu11 -DUNITY_EXCLUDE_SETJMP_H -I./include -no-pie \
		test/test_irq_entry.c test/unity.c $(BUILD_DIR)/test/test_irq_entry.o \
		-Wl,-z,noexecstack -o $(BUILD_DIR)/test/test_irq_entry
	$(BUILD_DIR)/test/test_irq_entry
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-irq-entry"
endif

.PHONY: test-net
test-net:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc $(GCOV_FLAGS) -std=gnu11 -Wall -Wextra -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_net.c test/unity.c -o $(BUILD_DIR)/test/test_net
	$(BUILD_DIR)/test/test_net
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		-ffunction-sections -fdata-sections test/test_packet_file.c test/unity.c -Wl,--gc-sections \
		-o $(BUILD_DIR)/test/test_packet_file
	$(BUILD_DIR)/test/test_packet_file
	gcc $(GCOV_FLAGS) -std=gnu11 -Wall -Wextra -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_net_stack.c test/unity.c -o $(BUILD_DIR)/test/test_net_stack
	$(BUILD_DIR)/test/test_net_stack
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-net"
endif

.PHONY: test-socket
test-socket:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		-ffunction-sections -fdata-sections test/test_socket.c src/kernel/net/unix_socket.c test/unity.c -Wl,--gc-sections \
		-o $(BUILD_DIR)/test/test_socket
	$(BUILD_DIR)/test/test_socket
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		-ffunction-sections -fdata-sections test/test_udp.c src/kernel/net/unix_socket.c test/unity.c -Wl,--gc-sections \
		-o $(BUILD_DIR)/test/test_udp
	$(BUILD_DIR)/test/test_udp
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_inet.c src/libc/inet.c src/libc/socket.c src/libc/poll.c src/libc/fcntl.c src/libc/errno.c test/unity.c \
		-o $(BUILD_DIR)/test/test_inet
	$(BUILD_DIR)/test/test_inet
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_dhcp.c test/unity.c -o $(BUILD_DIR)/test/test_dhcp
	$(BUILD_DIR)/test/test_dhcp
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_network_config.c test/unity.c -o $(BUILD_DIR)/test/test_network_config
	$(BUILD_DIR)/test/test_network_config
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_init_network.c test/unity.c -o $(BUILD_DIR)/test/test_init_network
	$(BUILD_DIR)/test/test_init_network
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-socket"
endif

.PHONY: test-tcp
test-tcp:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc $(GCOV_FLAGS) -std=gnu11 -Wall -Wextra -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		$(LWIP_INCLUDES) test/test_tcp.c $(LWIP_SOURCES) test/unity.c -o $(BUILD_DIR)/test/test_tcp
	$(BUILD_DIR)/test/test_tcp
	gcc $(GCOV_FLAGS) -std=gnu11 -Wall -Wextra -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		$(LWIP_INCLUDES) -ffunction-sections -fdata-sections test/test_tcp_socket.c src/kernel/net/unix_socket.c $(LWIP_SOURCES) test/unity.c \
		-Wl,--gc-sections -o $(BUILD_DIR)/test/test_tcp_socket
	$(BUILD_DIR)/test/test_tcp_socket
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-tcp"
endif

.PHONY: test-dns
test-dns:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc $(GCOV_FLAGS) -std=gnu11 -Wall -Wextra -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_dns_wire.c test/unity.c -o $(BUILD_DIR)/test/test_dns_wire
	$(BUILD_DIR)/test/test_dns_wire
	gcc $(GCOV_FLAGS) -std=gnu11 -Wall -Wextra -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		test/test_netdb.c src/libc/inet.c src/libc/errno.c test/unity.c -o $(BUILD_DIR)/test/test_netdb
	$(BUILD_DIR)/test/test_netdb
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-dns"
endif

.PHONY: test-cron
test-cron:
	@mkdir -p $(BUILD_DIR)/test
	$(CC) -std=c11 -Wall -Wextra test/test_cron_schedule.c app/cron/schedule.c -o $(BUILD_DIR)/test/test_cron_schedule
	$(BUILD_DIR)/test/test_cron_schedule

.PHONY: test-ls
test-ls:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc -std=gnu11 -Wall -Wextra -idirafter ./include test/test_ls.c -o $(BUILD_DIR)/test/test_ls
	$(BUILD_DIR)/test/test_ls
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-ls"
endif

.PHONY: test-mouse
test-mouse:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc -std=gnu11 -Wall -Wextra -Werror -idirafter ./include test/mouse/events.c app/mouse/events.c -o $(BUILD_DIR)/test/test_mouse
	$(BUILD_DIR)/test/test_mouse
else
	$(DOCKER) run --rm --platform linux/amd64 -v "$$(pwd):/mnt" -w /mnt $(DOCKER_IMAGE) make test-mouse
endif

.PHONY: test-moe
test-moe:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc -std=gnu11 -Wall -Wextra -Werror -idirafter ./include test/test_moe.c app/moe/buffer.c app/moe/input.c -o $(BUILD_DIR)/test/test_moe
	$(BUILD_DIR)/test/test_moe
	gcc -std=gnu11 -Wall -Wextra -Werror -idirafter ./include test/test_moe_storage.c app/moe/buffer.c -o $(BUILD_DIR)/test/test_moe_storage
	$(BUILD_DIR)/test/test_moe_storage
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-moe"
endif

.PHONY: test-netctl
test-netctl:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc -std=gnu11 -Wall -Wextra -Werror -idirafter ./include test/test_netctl_ping.c -o $(BUILD_DIR)/test/test_netctl_ping
	$(BUILD_DIR)/test/test_netctl_ping
	gcc -std=gnu11 -Wall -Wextra -Werror -idirafter ./include test/netctl_udp_host.c app/netctl/udp_echo.c -o $(BUILD_DIR)/test/netctl_udp_host
	python3 test/test_netctl_udp.py $(BUILD_DIR)/test/netctl_udp_host
	gcc -std=gnu11 -Wall -Wextra -Werror -idirafter ./include test/netctl_tcp_host.c app/netctl/tcp_tools.c -o $(BUILD_DIR)/test/netctl_tcp_host
	python3 test/test_netctl_tcp.py $(BUILD_DIR)/test/netctl_tcp_host
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-netctl"
endif

.PHONY: test-poll
test-poll:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc $(GCOV_FLAGS) -std=gnu11 -Wall -Wextra -DMENIOS_NO_DEBUG -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -I./include \
		$(LWIP_INCLUDES) -ffunction-sections -fdata-sections test/test_poll.c src/kernel/net/unix_socket.c $(LWIP_SOURCES) test/unity.c \
		-Wl,--gc-sections -o $(BUILD_DIR)/test/test_poll
	$(BUILD_DIR)/test/test_poll
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) $(DOCKER_ENV) --mount type=bind,source=$$(pwd),target=/mnt $(DOCKER_IMAGE) /bin/sh -c "cd /mnt && make test-poll"
endif

src/libc/utf8proc.o $(SDK_OBJ_DIR)/src/libc/utf8proc.o: vendor/utf8proc/utf8proc.c vendor/utf8proc/utf8proc_data.c vendor/utf8proc/utf8proc.h

$(BUILD_DIR)/generated/terminus.inc: scripts/compile_terminus.py fonts/ter-u16n.bdf fonts/ter-u16b.bdf fonts/ter-u16v.bdf
	@mkdir -p $(@D)
	python3 $^ > $@.tmp && mv $@.tmp $@

src/kernel/framebuffer/fonts.o: $(BUILD_DIR)/generated/terminus.inc
src/kernel/framebuffer/fonts.o: override CFLAGS += -I$(BUILD_DIR)/generated

.PHONY: test-unicode
test-unicode: $(BUILD_DIR)/generated/terminus.inc
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -fno-builtin \
		-ffunction-sections -fdata-sections -Iinclude -I$(BUILD_DIR)/generated -Wl,--gc-sections \
		test/test_unicode_console.c test/unity.c src/kernel/framebuffer/fonts.c src/kernel/console/ansi.c \
		src/kernel/drivers/input/ps2kb/keytext.c src/libc/string.c src/libc/errno.c src/libc/unicode.c src/libc/utf8proc.c \
		-o $(BUILD_DIR)/test/test_unicode_console
	$(BUILD_DIR)/test/test_unicode_console
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_HOST_TEST -DUNITY_EXCLUDE_SETJMP_H -fno-builtin -Iinclude \
		test/test_unicode_stream.c test/unity.c user/libc/multibyte.c user/libc/wideio.c \
		src/libc/string.c src/libc/errno.c -ffunction-sections -fdata-sections -Wl,--gc-sections \
		-o $(BUILD_DIR)/test/test_unicode_stream
	$(BUILD_DIR)/test/test_unicode_stream
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) --platform linux/amd64 -v "$$(pwd):/mnt" -w /mnt $(DOCKER_IMAGE) make test-unicode
endif

LOCALE_PROFILES = $(addprefix config/locales/,C.json en_US.UTF-8.json es_ES.UTF-8.json pt_BR.UTF-8.json)
$(BUILD_DIR)/generated/locales.inc: scripts/compile_locales.py $(LOCALE_PROFILES)
	@mkdir -p $(@D)
	python3 $^ > $@.tmp && mv $@.tmp $@

$(addprefix $(SDK_OBJ_DIR)/src/libc/,locale.o string.o catalog.o collation.o monetary.o): src/libc/locale_internal.h
$(SDK_OBJ_DIR)/src/libc/locale.o: $(BUILD_DIR)/generated/locales.inc
$(SDK_OBJ_DIR)/src/libc/locale.o: private USERLIBC_CFLAGS += -I$(BUILD_DIR)/generated

.PHONY: test-locale
test-locale: $(BUILD_DIR)/generated/locales.inc
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc $(GCOV_FLAGS) -std=gnu11 -DMENIOS_HOST_TEST -DMENIOS_LOCALE_TEST -DUNITY_EXCLUDE_SETJMP_H \
		-fno-builtin -ffunction-sections -fdata-sections -Iinclude -I$(BUILD_DIR)/generated -Wl,--gc-sections \
		test/test_locale.c test/unity.c src/libc/locale.c src/libc/collation.c src/libc/string.c \
		src/libc/errno.c src/libc/unicode.c src/libc/utf8proc.c -o $(BUILD_DIR)/test/test_locale
	$(BUILD_DIR)/test/test_locale
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) --platform linux/amd64 -v "$$(pwd):/mnt" -w /mnt $(DOCKER_IMAGE) make test-locale
endif

.PHONY: test-unicode-coverage
test-unicode-coverage:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/unicode-coverage/test
	@find $(BUILD_DIR)/unicode-coverage/test -name '*.gcda' -delete
	$(MAKE) GCOV=1 BUILD_DIR=$(BUILD_DIR)/unicode-coverage HOST_TEST_SRCS=test/test_fat32_lfn.c test-core-host test-unicode test-locale
	python3 scripts/unicode_coverage.py $(BUILD_DIR)/unicode-coverage/test
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) --platform linux/amd64 -v "$$(pwd):/mnt" -w /mnt $(DOCKER_IMAGE) make test-unicode-coverage
endif

.PHONY: test-usb
test-usb:
ifeq ($(OS_NAME),linux)
	@mkdir -p $(BUILD_DIR)/test
	gcc -std=gnu11 -DMENIOS_HOST_TEST -DMENIOS_NO_DEBUG -DUNITY_EXCLUDE_SETJMP_H -Iinclude \
		-Ivendor/libpayload-usb/include test/test_usb_host.c src/kernel/drivers/usb/urb.c \
		src/kernel/drivers/usb/report.c test/unity.c -o $(BUILD_DIR)/test/test_usb
	$(BUILD_DIR)/test/test_usb
	gcc -std=gnu11 -DMENIOS_HOST_TEST -DMENIOS_NO_DEBUG -DUNITY_EXCLUDE_SETJMP_H -Iinclude \
		-Ivendor/libpayload-usb/include -ffunction-sections -fdata-sections -Wl,--gc-sections \
		test/test_usb_protocol.c vendor/libpayload-usb/usb_dev.c test/unity.c -o $(BUILD_DIR)/test/test_usb_protocol
	$(BUILD_DIR)/test/test_usb_protocol
else
	$(DOCKER) run --rm $(DOCKER_RUN_FLAGS) --platform linux/amd64 -v "$$(pwd):/mnt" -w /mnt $(DOCKER_IMAGE) make test-usb
endif

.PHONY: check-uaccess
check-uaccess:
	python3 scripts/check_kernel_uaccess.py
