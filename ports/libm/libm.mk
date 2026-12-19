# QEMU can return the remainder with incorrect x87 quotient bits from FPREM1.
# Select musl's 80-bit C implementation to obtain both results consistently.
override ARCH_SRCS = $(filter-out ./src/math/x86_64/remquol.c,$(sort $(wildcard $(ARCH_GLOBS))))

# Use musl's architecture overrides and generated private headers.
include Makefile

menios-libm.a: $(filter obj/src/math/% obj/src/fenv/%,$(LIBC_OBJS))
	$(AR) rcs $@ $^
