/* Compile-only data-flow fixtures for scripts/check_kernel_uaccess.py. */
#include <kernel/syscall.h>
#include <kernel/uaccess.h>
#include <string.h>

struct request { const char *data; };

static char forwarded(const char *value) { return *value; }

char alias(syscall_frame_t *frame) {
    const char *value = (const char *)frame->rdi;
    return forwarded(value);
}

char nested(proc_info_p task, syscall_frame_t *frame) {
    struct request input;
    if (!uaccess_read(task, &input, (void *)frame->rdi, sizeof(input))) return 0;
    return input.data[0];
}

void raw_copy(char *dest, syscall_frame_t *frame) {
    memcpy(dest, (const void *)frame->rdi, 1);
}

struct ops { void (*consume)(const char *); };
void callback(struct ops *ops, syscall_frame_t *frame) {
    ops->consume((const char *)frame->rdi);
}

bool checked(proc_info_p task, syscall_frame_t *frame, char *dest) {
    struct request input;
    return uaccess_read(task, &input, (const void *)frame->rdi, sizeof(input)) &&
           uaccess_read(task, dest, input.data, 1);
}

uintptr_t address_only(syscall_frame_t *frame) {
    const char *value = (const char *)frame->rdi;
    return (uintptr_t)&value[1];
}
