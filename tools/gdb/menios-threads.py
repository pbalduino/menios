"""Menios user task inspection for QEMU's GDB stub."""
import gdb


def tasks():
    table = gdb.parse_and_eval("procs")
    first, last = table.type.range()
    for index in range(first, last + 1):
        task = table[index]
        if int(task) and int(task["user_mode"]):
            yield task


def read_word(address):
    return int.from_bytes(gdb.selected_inferior().read_memory(address, 8), "little")


def user_word(task, address):
    """Walk the task's own x86-64 page tables through the kernel direct map."""
    direct = int(gdb.parse_and_eval("(unsigned long)kernel_offset"))
    table = int(task["address_space_root"])
    for shift in (39, 30, 21, 12):
        entry = read_word(direct + table + ((address >> shift) & 511) * 8)
        if entry & 5 != 5:
            raise gdb.GdbError("Frame is outside mapped user memory")
        table = entry & 0x000ffffffffff000
        if shift == 12 or (shift in (30, 21) and entry & 128):
            mask = (1 << shift) - 1
            return read_word(direct + (table & ~mask) + (address & mask))


class TaskList(gdb.Command):
    """List Menios user tasks, their wait dependencies and CPU time."""

    def __init__(self):
        super().__init__("menios-threads", gdb.COMMAND_STATUS)

    def invoke(self, args, from_tty):
        gdb.write("PID  TID  STATE PRI  CPU(us)  WAIT-TID  NAME\n")
        for task in tasks():
            name = task["thread_name" if int(task["thread_name_set"]) else "name"].string()
            owner = task["joining"] if int(task["joining"]) else task["wait_owner"]
            owner_id = int(owner["tid"]) if int(owner) else 0
            gdb.write(f'{int(task["pid"]):3} {int(task["tid"]):4} {int(task["state"]):6} '
                      f'{int(task["priority"]):3} {int(task["exec_time"]):8} {owner_id:9}  {name}\n')


class TaskBacktrace(gdb.Command):
    """menios-bt TID -- symbolize a Menios user stack using loaded ELF symbols."""

    def __init__(self):
        super().__init__("menios-bt", gdb.COMMAND_STACK)

    def invoke(self, args, from_tty):
        wanted = int(gdb.parse_and_eval(args))
        task = next((t for t in tasks() if int(t["tid"]) == wanted), None)
        if task is None:
            raise gdb.GdbError(f"No user thread with TID {wanted}")
        regs = task["cpu_state"]
        if not int(regs) or not int(task["user_stack_size"]):
            raise gdb.GdbError("Thread has no saved user stack")
        pc, fp = int(regs["rip"]), int(regs["rbp"])
        if int(task) == int(gdb.parse_and_eval("current")) and int(gdb.parse_and_eval("$cs")) & 3 == 3:
            pc, fp = int(gdb.parse_and_eval("$rip")), int(gdb.parse_and_eval("$rbp"))
        base = int(task["user_stack_base_vaddr"])
        top = base + int(task["user_stack_size"])
        for index in range(32):
            if not 0 < pc < 1 << 47:
                break
            symbol = gdb.execute(f"info symbol {pc:#x}", to_string=True).strip()
            gdb.write(f"#{index} {pc:#018x} {symbol}\n")
            if not base <= fp <= top - 16 or fp & 7:
                break
            next_fp = user_word(task, fp)
            if next_fp <= fp:
                break
            pc, fp = user_word(task, fp + 8), next_fp


TaskList()
TaskBacktrace()
