#!/usr/bin/env python3
"""Exercise the guest suite and interactive Mosh paths in a disposable QEMU boot."""
import argparse
import json
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess
import tempfile
import time


def parse_allocator_metrics(serial):
    # cat emits 512-byte writes; diagnostic reads can split a field mid-word.
    start = serial.index("enabled: 1\n")
    data = re.sub(r"syscall_read: pid=\d+ fd=\d+ (?:rc=-?\d+|len=\d+ buf=[a-f0-9]+)\n", "",
                  serial[start:]).split("pointer caller requested_bytes sequence", 1)[0]
    values = {key: [int(n) for n in row.split()] for key, row in
              re.findall(r"(?m)^([a-z][a-z0-9_]*): ([0-9]+(?: [0-9]+)*)$", data)}
    for key in ("heap_scan", "heap_alloc_ticks", "heap_free_ticks", "heap_wait_ticks", "heap_irq_ticks",
                "pmm_pages", "pmm_alignment", "pmm_words", "pmm_bits", "pmm_alloc_ticks", "pmm_free_ticks"):
        if len(values.get(key, [])) != 5 or not values[key][0]:
            raise AssertionError(f"incomplete allocator profile: {key}")
    return values


def exercise_mouse(mode, qmp, hmp, log, wait_for, line, key):
    cursor = r"\x1b\[(\d+);(\d+)H\+"
    identity = r"(USB|PS/2) #(\d+)  ([^\n\x1b]+?)  \[q quit\]"

    def absent():
        before = len(log())
        line("echo screen-marker")
        wait_for(lambda t: re.search(r"^screen-marker.*$", t[before:], re.M), "console marker")
        start = len(log())
        line("mouse")
        text = wait_for(lambda t: "Process mouse exited with status 256" in t[start:], "diagnostic exit")
        assert "mouse: no mouse detected" in text[start:]
        assert "\x1b[2J" not in text[start:], "cleared the console without a mouse"

    def launch():
        start = len(log())
        line("mouse")
        text = wait_for(lambda t: re.search(cursor, t[start:]), "initial cursor")[start:]
        return start, tuple(map(int, re.search(cursor, text).groups()))

    def move():
        qmp("input-send-event", {"events": [{"type": "rel", "data": {"axis": axis, "value": value}}
                                           for axis, value in (("x", 3), ("y", -2))]})

    def button(name, down):
        qmp("input-send-event", {"events": [{"type": "btn", "data": {"button": name, "down": down}}]})

    def gesture(action, expected):
        before = len(log())
        action()
        return wait_for(lambda t: expected in t[before:], expected)[before:]

    def exercise(index, transport, last):
        hmp(f"mouse_set {index}")
        before = len(log())
        move()
        text = wait_for(lambda t: re.search(cursor, t[before:]), "cursor movement")
        point = tuple(map(int, re.findall(cursor, text[before:])[-1]))
        assert point == (last[0] - 2, last[1] + 3), (transport, point, last)
        kind, source, name = re.findall(identity, text[start:])[-1]
        assert kind == transport and name, (kind, transport, name)
        return point, source

    if mode == "none":
        absent()
    else:
        start, point = launch()
        devices = qmp("query-mice")
        if mode in ("usb", "both"):
            index = next(m["index"] for m in devices if "ps/2" not in m["name"].lower())
            point, original = exercise(index, "USB", point)
        if mode in ("ps2", "both"):
            index = next(m["index"] for m in devices if "ps/2" in m["name"].lower())
            point, _ = exercise(index, "PS/2", point)
        gesture(lambda: button("left", True), "press left")
        gesture(lambda: button("left", False), "click left")
        gesture(lambda: button("right", True), "press right")
        gesture(move, "drag start right")
        gesture(lambda: button("right", False), "drag end right")
        gesture(lambda: button("wheel-up", True), "scroll up +1")
        button("wheel-up", False)
        point = (point[0] - 2, point[1] + 3)
        if mode == "both":
            # Hold on PS/2, move on USB, then release on PS/2.
            gesture(lambda: button("middle", True), "press middle")
            usb_index = next(m["index"] for m in devices if "ps/2" not in m["name"].lower())
            point, _ = exercise(usb_index, "USB", point)
            hmp(f"mouse_set {index}")
            text = gesture(lambda: button("middle", False), "click middle")
            assert "drag start middle" not in text
        if mode == "usb":
            before = len(log())
            qmp("device_add", {"driver": "usb-mouse", "bus": "hc.0", "id": "second"})
            wait_for(lambda t: "mouse ready" in t[before:], "second USB mouse")
            known = {m["index"] for m in devices}
            second = next(m["index"] for m in qmp("query-mice") if m["index"] not in known)
            point, new_id = exercise(second, "USB", point)
            assert new_id != original
            before = len(log())
            gesture(lambda: button("middle", True), "press middle")
            qmp("device_del", {"id": "second"})
            text = wait_for(lambda t: "disconnected" in t[before:], "return to remaining mouse")
            assert "click middle" not in text[before:]
            qmp("device_del", {"id": "usbmouse"})
            wait_for(lambda t: "Process mouse exited with status 256" in t[before:], "last disconnect")
            absent()
            before = len(log())
            qmp("device_add", {"driver": "usb-mouse", "bus": "hc.0", "id": "replacement"})
            wait_for(lambda t: "mouse ready" in t[before:], "USB HID reattach")
            start, _ = launch()
            assert re.search(identity, log()[start:])[2] not in (original, new_id)
        before = len(log())
        key("q")
        wait_for(lambda t: "Process mouse exited with status 0" in t[before:], "keyboard exit")
        before = len(log())
        line("shell_check pointer-readers")
        wait_for(lambda t: "pointer readers ready" in t[before:], "two independent subscribers")
        move()
        wait_for(lambda t: "pointer buttons ready" in t[before:], "button and wheel reader")
        qmp("input-send-event", {"events": [{"type": "btn", "data": {"down": True, "button": btn}}
                                            for btn in ("left", "wheel-up")]})
        qmp("input-send-event", {"events": [{"type": "btn", "data": {"down": False, "button": btn}}
                                            for btn in ("left", "wheel-up")]})
        wait_for(lambda t: "Process shell_check exited with status 0" in t[before:], "independent delivery")
    line("echo mouse-done > /dev/ttyS0")
    wait_for(lambda t: "\nmouse-done\n" in t, "usable shell")
    print(f"PASS mouse {mode}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path, default=Path("menios.hdd"))
    parser.add_argument("--cpus", type=int, choices=(1, 2), default=2)
    parser.add_argument("--timeout", type=float, default=600)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--mouse", choices=("none", "ps2", "usb", "both"), help="verify the interactive mouse command")
    mode.add_argument("--usb", choices=("xhci","ehci"), help="verify USB storage, hotplug and input")
    mode.add_argument("--unicode-only", action="store_true", help="exercise the international PS/2 layout through Mosh")
    mode.add_argument("--allocator-profile", action="store_true", help="collect kernel heap/PMM measurements")
    mode.add_argument("--interactive-only", action="store_true", help="skip the guest script suite")
    mode.add_argument("--powerdown-only", action="store_true", help="verify SCI defers shutdown to the worker")
    mode.add_argument("--listings-only", action="store_true", help="check directory listings in a fresh snapshot")
    parser.add_argument("--qemu", default="qemu-system-x86_64")
    parser.add_argument("--artifacts", type=Path)
    args = parser.parse_args()
    out = args.artifacts or Path(tempfile.mkdtemp(prefix="menios-shell-"))
    out = out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    print(f"Artifacts: {out}", flush=True)
    serial = out / "serial.log"
    case_count = sum(line.startswith("/bin/shell_check record ")
                     for line in Path(__file__).with_name("shell_validation.mosh").read_text().splitlines())
    # Keep the socket short even if the artifact directory is deeply nested.
    with tempfile.TemporaryDirectory(prefix="menios-qmp-") as sockets:
        qmp_path = Path(sockets) / "qmp.sock"
        command = [args.qemu, "-smp", str(args.cpus), "-M", "q35,hpet=on", "-m", "2G",
                   "-vga", "std", "-nic", "user,model=e1000", "-no-reboot", "-snapshot", "-display", "none", "-monitor", "none",
                   "-device", "ahci,id=ahci", "-device", "ide-hd,drive=hd0,bus=ahci.0",
                   "-drive", f"file={args.image.resolve()},format=raw,if=none,id=hd0",
                   "-serial", f"file:{serial}", "-qmp", f"unix:{qmp_path},server=on,wait=off",
                   "-rtc", "base=utc,clock=host"]
        if args.mouse:
            if args.mouse in ("none", "usb"):
                command[command.index("q35,hpet=on")] += ",i8042=off"
                command.extend(["-device", "qemu-xhci,id=hc", "-device", "usb-kbd,bus=hc.0"])
            elif args.mouse == "both":
                command.extend(["-device", "qemu-xhci,id=hc"])
            if args.mouse in ("usb", "both"):
                command.extend(["-device", "usb-mouse,bus=hc.0,id=usbmouse"])
        if args.usb:
            hc = "qemu-xhci" if args.usb == "xhci" else "usb-ehci"
            command.extend(["-device", hc + ",id=usb"])
            if args.usb == "xhci":
                command.extend(["-device", "usb-hub,bus=usb.0,port=1,id=hub",
                                "-device", "usb-hub,bus=usb.0,port=1.1,id=nested",
                                "-device", "usb-kbd,bus=usb.0,port=1.1.1,id=kbd",
                                "-device", "usb-mouse,bus=usb.0,port=1.2,id=mouse"])
        with (out / "qemu.stderr").open("w") as errors:
            process = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=errors)
            connection = None
            try:
                deadline = time.monotonic() + 10
                while not qmp_path.exists():
                    if process.poll() is not None or time.monotonic() > deadline:
                        raise RuntimeError("QEMU did not create its QMP socket")
                    time.sleep(.1)
                connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                connection.settimeout(10)
                connection.connect(str(qmp_path))
                stream = connection.makefile("rwb", buffering=0)
                stream.readline()

                def qmp(name, arguments=None):
                    request = {"execute": name}
                    if arguments is not None:
                        request["arguments"] = arguments
                    stream.write((json.dumps(request) + "\n").encode())
                    while True:
                        response = json.loads(stream.readline())
                        if "return" in response:
                            return response["return"]
                        if "error" in response:
                            raise RuntimeError(response["error"])

                def hmp(text):
                    return qmp("human-monitor-command", {"command-line": text})

                def log():
                    return serial.read_text(errors="replace") if serial.exists() else ""

                def wait_for(predicate, description):
                    deadline = time.monotonic() + args.timeout
                    while time.monotonic() < deadline:
                        text = log()
                        if re.search(r"User page fault|Page fault caught|General protection|panic|System halted", text, re.I):
                            raise AssertionError("Guest exception; see serial.log")
                        if predicate(text):
                            return text
                        if process.poll() is not None:
                            raise RuntimeError("QEMU exited before " + description)
                        time.sleep(.2)
                    raise TimeoutError(description)

                def key(name):
                    hmp("sendkey " + name + " 40")
                    time.sleep(.07)

                def type_text(text):
                    keys = {" ": "spc", "/": "slash", "_": "shift-minus", "-": "minus",
                            ">": "shift-dot", "|": "shift-backslash", ".": "dot"}
                    for char in text:
                        key("shift-" + char.lower() if char.isupper() else keys.get(char, char))

                def line(text):
                    type_text(text)
                    key("ret")

                def capture(name):
                    qmp("stop")
                    try:
                        qmp("screendump", {"filename": str(out / (name + ".ppm"))})
                        (out / (name + "-lapic.txt")).write_text(hmp("info lapic"))
                    finally:
                        qmp("cont")

                qmp("qmp_capabilities")
                wait_for(lambda t: "[mosh] entering main loop" in t or "[mosh] main entry" in t, "shell boot")
                time.sleep(2)
                if args.allocator_profile:
                    for cmd, program in (("malloc_stress 2048", "malloc_stress"),
                                         ("ls /home", "ls"), ("cat /proc/netdev", "cat")):
                        start = len(log())
                        line(cmd)
                        wait_for(lambda t: f"Process {program} exited with status 0" in t[start:], cmd)
                    start = len(log())
                    line("cat /proc/heap_profile > /dev/ttyS0")
                    result = wait_for(lambda t: "Process cat exited with status 0" in t[start:],
                                      "allocator profile")[start:]
                    values = parse_allocator_metrics(result)
                    report = {"vcpu": args.cpus, "seed": "0xc0ffee", "iterations": 2048, "metrics": values}
                    (out / "allocator.json").write_text(json.dumps(report, indent=2) + "\n")
                    print("PASS allocator profile", flush=True)
                    return
                if args.mouse:
                    exercise_mouse(args.mouse, qmp, hmp, log, wait_for, line, key)
                    return
                if args.usb:
                    # Named block nodes outlive device_del. A fresh attachment must
                    # see the on-disk contents through a new kernel device identity.
                    flash = Path(sockets) / "flash.hdd"
                    shutil.copyfile(args.image, flash)
                    qmp("blockdev-add", {"driver": "raw", "node-name": "flash",
                                         "file": {"driver": "file", "filename": str(flash)}})
                    spare = Path(sockets) / "spare.raw"
                    with spare.open("wb") as f:
                        f.truncate(2*1024*1024)
                    qmp("blockdev-add", {"driver": "raw", "node-name": "spare",
                                         "file": {"driver": "file", "filename": str(spare)}})
                    def attach(index):
                        qmp("device_add", {"driver":"usb-bot", "bus":"usb.0","port":"2",
                                           "id":"stick","attached":False})
                        for lun, drive in enumerate(("flash","spare")):
                            qmp("device_add", {"driver":"scsi-hd", "bus":"stick.0",
                                               "drive":drive, "lun":lun, "scsi-id":0})
                        qmp("qom-set", {"path":"/machine/peripheral/stick", "property":"attached","value":True})
                        wait_for(lambda t: f"registered block device 'usb{index}p3'" in t and
                                 f"registered block device 'usb{index+1}' (4096 blocks of 512 bytes)" in t,
                                 "two LUNs and partition scan")
                    if args.usb == "xhci":
                        wait_for(lambda t: "keyboard ready" in t and "mouse ready" in t, "nested USB HID")
                    def checked(text, program, status=0):
                        start = len(log())
                        line(text)
                        wait_for(lambda t: f"Process {program} exited with status {status << 8}\n" in t[start:], text)
                    def inventory():
                        start = len(log())
                        checked("lsh > /dev/ttyS0", "lsh")
                        return log()[start:]
                    attach(0)
                    if "driver=usb-storage" not in inventory():
                        raise AssertionError("USB storage missing from lsh")
                    checked("mount -t ext2 /dev/usb0p3 /home", "mount")
                    checked("echo usb-persist > /home/home/usb-check", "echo")
                    checked("umount /home","umount")
                    start = len(log())
                    line("echo first-done > /dev/ttyS0")
                    wait_for(lambda t: "\nfirst-done\n" in t[start:], "USB write and unmount")
                    qmp("device_del", {"id": "stick"})
                    wait_for(lambda t: "usb: detached address=" in t[start:], "USB removal")
                    if "driver=usb-storage" in inventory():
                        raise AssertionError("Removed USB storage still present in lsh")
                    attach(2)
                    checked("mount -t ext2 /dev/usb2p3 /home", "mount")
                    start = len(log())
                    line("cat /home/home/usb-check > /dev/ttyS0")
                    wait_for(lambda t: "\nusb-persist\n" in t[start:], "persisted USB file after reconnect")
                    if args.usb == "xhci":
                        usb_index = next(m["index"] for m in qmp("query-mice")
                                         if "ps/2" not in m["name"].lower())
                        hmp(f"mouse_set {usb_index}")
                        start = len(serial.read_bytes())
                        qmp("input-send-event", {"events":[{"type":"rel","data":{"axis":"x","value":5}},
                                                          {"type":"rel","data":{"axis":"y","value":-3}}]})
                        line("cat /dev/mouse0 > /dev/ttyS0")
                        wait_for(lambda _: struct.pack("<iiiii",5,-3,0,0,0) in serial.read_bytes()[start:],
                                 "relative pointer event through /dev/mouse0")
                        start = len(log())
                        qmp("device_del", {"id":"hub"})
                        wait_for(lambda t: t[start:].count("usb: detached address=") >= 4, "nested hub teardown")
                    start = len(log())
                    qmp("device_del", {"id": "stick"})
                    wait_for(lambda t: "usb: detached address=" in t[start:], "removal while mounted")
                    checked("umount /home", "umount", 1)
                    checked("umount /home", "umount")
                    print(f"PASS {args.usb} ext2 write, unplug, reconnect and read")
                    return
                if args.unicode_only:
                    start = len(log())
                    type_text("echo ")
                    key("ctrl-alt-f2")
                    key("apostrophe")
                    key("e")
                    key("compose")
                    key("a")
                    key("e")
                    key("backspace")  # delete the complete UTF-8 scalar
                    key("compose")
                    key("a")
                    key("e")
                    key("ctrl-alt-f1")
                    type_text(" > /dev/ttyS0")
                    key("ret")
                    wait_for(lambda t: re.search(r"(?m)^éæ$", t[start:]), "UTF-8 through PS/2 and Mosh")
                    print("PASS PS/2 layout switch, dead key and Compose through guest stdin")
                    return
                start = len(log())
                line("cat /proc/netdev > /dev/ttyS0")
                wait_for(lambda t: re.search(r"(?m)^eth0 52:54:00:12:34:56 yes up ", t[start:]),
                         "network interface status through procfs")
                start = len(log())
                line("echo net-disk-ok > /home/net-disk-check")
                line("cat /home/net-disk-check > /dev/ttyS0")
                wait_for(lambda t: "\nnet-disk-ok\n" in t[start:], "AHCI write/read with shared network IRQ")
                print("PASS /proc/netdev and root filesystem write/read with e1000 present", flush=True)
                if args.powerdown_only:
                    qmp("system_powerdown")
                    process.wait(timeout=args.timeout)
                    text = log()
                    if process.returncode != 0 or text.count("acpi: deferred power-button shutdown") != 1:
                        raise AssertionError("Expected exactly one deferred power-button callback")
                    if re.search(r"User page fault|Page fault caught|General protection|panic|System halted", text, re.I):
                        raise AssertionError("Guest exception during deferred shutdown")
                    print("PASS SCI IRQ deferred power-button shutdown", flush=True)
                    return
                if args.listings_only:
                    start = len(log())
                    line("lsh | less")
                    first_page = wait_for(lambda t: re.search(r"less 1-(\d+)  Space/Enter", t[start:]),
                                          "first hardware page")
                    height = int(re.search(r"less 1-(\d+)  Space/Enter", first_page[start:])[1])
                    start = len(log())
                    key("spc")
                    wait_for(lambda t: f"less {height + 1}-" in t[start:], "second hardware page")
                    start = len(log())
                    key("b")
                    wait_for(lambda t: f"less 1-{height}" in t[start:], "previous hardware page")
                    start = len(log())
                    key("q")
                    wait_for(lambda t: re.search(r"mosh:[^>\n]*>", t[start:]), "prompt after less")
                    print("PASS lsh | less forward/back/quit", flush=True)
                    def listing(path, label):
                        start = len(log())
                        begin, end = f"listing-{label}-begin", f"listing-{label}-end"
                        line(f"/bin/echo {begin} > /dev/ttyS0")
                        wait_for(lambda t: f"\n{begin}\n" in t[start:], label + " begin")
                        command = f"ls {path} > /dev/ttyS0"
                        line(command)
                        # The keyboard debug stream shares ttyS0 with ls. Wait for the
                        # next prompt before injecting another command into its output.
                        marker = "[mosh] segment raw=" + command + "\n"
                        def finished(text):
                            _, seen, after = text[start:].partition(marker)
                            return seen and re.search(r"mosh:[^>\n]*>", after)
                        completed = wait_for(finished, label + " ls completion")
                        if "exited with code" in completed[start:].partition(marker)[2]:
                            raise AssertionError(f"{command} failed")
                        line(f"/bin/echo {end} > /dev/ttyS0")
                        text = wait_for(lambda t: f"\n{end}\n" in t[start:], label + " end")
                        block = text[start:].split(f"\n{begin}\n", 1)[1].split(f"\n{end}\n", 1)[0]
                        return re.findall(r"(?m)^([A-Za-z0-9_./-]+)$", block)

                    if listing("/home/hello.s", "absolute-file") != ["/home/hello.s"]:
                        raise AssertionError("ls failed to print an absolute file operand")
                    line("cd /home")
                    if listing("hello.s", "relative-file") != ["hello.s"]:
                        raise AssertionError("ls failed to print a relative file operand")
                    line("cd /")
                    root = listing("/", "root")
                    for name in ("tmp/", "dev/", "proc/"):
                        if root.count(name) != 1:
                            raise AssertionError(f"Root mount entry {name}: {root}")
                    if listing("/tmp", "empty-tmp"):
                        raise AssertionError("Fresh tmpfs is not empty")
                    line("touch /tmp/listing-fixture")
                    if listing("/tmp/", "tmp") != ["listing-fixture"]:
                        raise AssertionError("tmpfs listing contains unrelated entries")
                    proc = listing("/proc", "proc")
                    expected_proc = [
                        "blockcache", "cpus", "devices", "hardware", "heap_profile", "heapinfo",
                        "loadavg", "meminfo", "mounts", "netdev", "processes", "tls_clock",
                    ]
                    if proc != expected_proc:
                        raise AssertionError(f"Expected /proc listing {expected_proc}, got {proc}")
                    dev = listing("/dev", "dev")
                    if not {"zero", "null", "tty0", "eth0"}.issubset(dev) or {"tmp/", "dev/", "proc/"}.intersection(dev):
                        raise AssertionError(f"Unexpected devfs entries: {dev}")
                    for path, names in (("/", root), ("/dev", dev)):
                        if names != sorted(names, key=lambda name: name.removesuffix("/")):
                            raise AssertionError(f"Unsorted {path}: {names}")
                    line("touch /tmp/zeta")
                    line("touch /tmp/alpha")
                    line("touch /tmp/Beta")
                    raw = listing("-U /tmp", "unsorted")
                    expected = ["Beta", "alpha", "zeta", "listing-fixture"]
                    if raw != expected:
                        raise AssertionError(f"Directory order changed: {raw}")
                    if listing("/tmp", "sorted") != sorted(expected):
                        raise AssertionError("Default ls did not sort by name")
                    capture("listings")
                    qmp("quit")
                    process.wait(timeout=5)
                    print("PASS native root, tmpfs, procfs and devfs listings", flush=True)
                    return

                for index, suffix in enumerate(() if args.interactive_only else (" --negative", "", "")):
                    start = len(log())
                    line("/bin/shell_check run" + suffix + " > /dev/ttyS0")
                    expected = 1 if suffix else 0
                    text = wait_for(lambda t: "SHELL_SUITE_EXIT=" in t[start:], f"guest suite {index + 1}")
                    exits = re.findall(r"SHELL_SUITE_EXIT=(\d+)", text[start:])
                    if not exits or int(exits[-1]) != expected:
                        raise AssertionError(f"Unexpected suite exit: {exits}, expected {expected}")
                    summaries = re.findall(r"SHELL_SUITE passed=(\d+) failed=(\d+) total=(\d+)", text[start:])
                    if not summaries or tuple(map(int, summaries[-1])) != (case_count - expected, expected, case_count):
                        raise AssertionError(f"Unexpected suite summary: {summaries}")
                    capture(f"suite-{index + 1}")
                    print(f"PASS guest suite {index + 1} (expected exit {expected})", flush=True)

                # Real line editor: PATH completion and history, via keyboard events.
                start = len(log())
                type_text("ec")
                key("tab")
                line(" completion-marker > /dev/ttyS0")
                wait_for(lambda t: "\ncompletion-marker\n" in t[start:], "PATH completion")
                start = len(log())
                key("up")
                key("ret")
                wait_for(lambda t: "\ncompletion-marker\n" in t[start:], "history recall")
                print("PASS PATH completion and history", flush=True)

                start = len(log())
                line("cat /dev/zero")
                text = wait_for(lambda t: "path=/dev/zero" in t[start:], "continuous zero reads")
                pid = re.findall(r"syscall_open: pid=(\d+) path=/dev/zero", text[start:])[-1]
                reads = f"syscall_read: pid={pid} fd=3 rc=512"
                wait_for(lambda t: t[start:].count(reads) >= 20, "zero reads before Ctrl+Z")
                key("ctrl-z")
                time.sleep(2)
                stopped_start = len(log())
                line("ps > /dev/ttyS0")
                wait_for(lambda t: re.search(rf"(?m)^[ \t]*{pid}[ \t]+\d+[ \t]+T[ \t]+cat[ \t]*$", t[stopped_start:]), "stopped cat in ps")
                capture("stopped")
                line("jobs")
                line("bg")
                baseline = log().count(reads)
                wait_for(lambda t: t.count(reads) >= baseline + 20, "bg resumes reads")
                line("fg")
                time.sleep(1)
                key("ctrl-c")
                wait_for(lambda t: "Process cat exited with status 2" in t[start:], "SIGINT termination")
                start = len(log())
                line("/bin/echo interactive-ok > /dev/ttyS0")
                wait_for(lambda t: "\ninteractive-ok\n" in t[start:], "shell recovery")
                capture("interactive")
                print("PASS Ctrl+Z, jobs, bg, fg, Ctrl+C and shell recovery", flush=True)
                qmp("quit")
                process.wait(timeout=5)
            finally:
                if connection is not None:
                    connection.close()
                if process.poll() is None:
                    process.terminate()
                    try:
                        process.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()
    print("PASS native shell validation", flush=True)


if __name__ == "__main__":
    main()
