#!/usr/bin/env python3
"""Validate moe with real PS/2 keys and reboot a disposable persistent disk."""
import argparse
import json
from pathlib import Path
import re
import shutil
import socket
import subprocess
import tempfile
import time


def boot(image, out, phase):
    serial = out / f"serial-{phase}.log"
    with tempfile.TemporaryDirectory(prefix="moe-qmp-") as sockets:
        qmp_path = Path(sockets) / "qmp.sock"
        command = ["qemu-system-x86_64", "-smp", "2", "-M", "q35,hpet=on", "-m", "2G",
                   "-vga", "std", "-nic", "user,model=e1000", "-no-reboot", "-display", "none", "-monitor", "none",
                   "-device", "ahci,id=ahci", "-device", "ide-hd,drive=hd0,bus=ahci.0",
                   "-drive", f"file={image},format=raw,if=none,id=hd0", "-serial", f"file:{serial}",
                   "-qmp", f"unix:{qmp_path},server=on,wait=off", "-rtc", "base=utc,clock=host"]
        with (out / f"qemu-{phase}.stderr").open("w") as errors:
            process = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=errors)
            connection = None
            try:
                deadline = time.monotonic() + 10
                while not qmp_path.exists():
                    if process.poll() is not None or time.monotonic() > deadline:
                        raise RuntimeError("QEMU startup failed")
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
                        reply = json.loads(stream.readline())
                        if "return" in reply:
                            return reply["return"]
                        if "error" in reply:
                            raise RuntimeError(reply["error"])

                def log():
                    return serial.read_text(errors="replace") if serial.exists() else ""

                def wait(text, start=0, timeout=60):
                    deadline = time.monotonic() + timeout
                    while time.monotonic() < deadline:
                        current = log()[start:]
                        if re.search(r"User page fault|Page fault caught|General protection|panic|System halted", current, re.I):
                            raise AssertionError("Guest exception")
                        if text in current:
                            return
                        if process.poll() is not None:
                            raise RuntimeError("Guest exited")
                        time.sleep(.15)
                    raise TimeoutError(text)

                def key(name):
                    qmp("human-monitor-command", {"command-line": "sendkey " + name + " 40"})
                    time.sleep(.15)

                def type_text(text):
                    mapping = {" ": "spc", "/": "slash", ".": "dot", "-": "minus", "_": "shift-minus",
                               ">": "shift-dot", "=": "equal", "\n": "ret"}
                    for char in text:
                        key("shift-" + char.lower() if char.isupper() else mapping.get(char, char))

                def line(text):
                    type_text(text + "\n")
                    time.sleep(1)

                def screenshot(name, cursor=None, cleared=None):
                    path = out / f"{phase}-{name}.ppm"
                    # Redraws are asynchronous; a capture can land between clearing
                    # the old cell and painting the new cursor. Wait for completion.
                    deadline = time.monotonic() + 5
                    while True:
                        try:
                            qmp("screendump", {"filename": str(path)})
                            if cursor is not None:
                                magic, dimensions, maximum, pixels = path.read_bytes().split(b"\n", 3)
                                assert magic == b"P6" and maximum == b"255"
                                width, height = map(int, dimensions.split())
                                assert len(pixels) == width * height * 3

                                def background(cell):
                                    row, col = cell
                                    # Current framebuffer console uses 8x16 cells and 10px margins.
                                    offset = ((10 + row * 16) * width + 10 + col * 8) * 3
                                    return pixels[offset:offset + 3]

                                if cursor == "visible":
                                    cells = [(r, c) for r in range((height - 20) // 16 - 2)
                                             for c in range((width - 20) // 8)
                                             if background((r, c)) == b"\xc0\xc0\xc0"]
                                    assert len(cells) == 1, (name, "expected one visible cursor", cells)
                                else:
                                    assert background(cursor) == b"\xc0\xc0\xc0", (name, "cursor is invisible", cursor)
                                if cleared is not None:
                                    assert background(cleared) == b"\0\0\0", (name, "stale cursor", cleared)
                            return
                        except AssertionError:
                            if time.monotonic() >= deadline:
                                raise
                            time.sleep(.1)

                qmp("qmp_capabilities")
                wait("[mosh] main entry")
                time.sleep(2)
                if phase == "edit":
                    start = len(log())
                    line("moe /home/moetest")
                    wait("^S Save", start)
                    screenshot("empty", cursor=(0, 0))
                    type_text("alpha\nbeta")
                    key("home"); key("tab"); key("shift-tab")
                    key("end"); key("backspace"); type_text("a")
                    key("ctrl-d"); key("ctrl-z")
                    key("up"); key("ctrl-a"); key("delete"); type_text("a")
                    key("ctrl-e"); key("down"); key("ctrl-e")
                    screenshot("edited", cursor=(1, 4), cleared=(0, 0))
                    start = len(log()); key("ctrl-s"); wait("Saved", start)
                    key("ctrl-q")
                    line("cat /home/moetest > /dev/ttyS0")
                    wait("alpha\nbeta")
                    start = len(log()); line("moe /home/moetest"); wait("^S Save", start)
                    type_text("discard")
                    key("ctrl-q"); wait("Discard unsaved changes?")
                    key("n"); key("ctrl-q"); key("y")
                    # Exercise a tall/wide file without changing its contents.
                    start = len(log()); line("moe /home/viewport"); wait("^S Save", start)
                    for _ in range(55):
                        key("down")
                    key("end")
                    for _ in range(8):
                        key("left")
                    screenshot("scrolled", cursor="visible")
                    key("pgup"); key("up")
                    for _ in range(65):
                        key("left")
                    screenshot("scroll-back", cursor="visible")
                    key("pgdn"); key("home")
                    screenshot("page", cursor="visible")
                    key("ctrl-s"); time.sleep(1); key("ctrl-q")
                    start = len(log()); line("shell_check moe-signals")
                    wait("MOE SIGNALS PASS", start)
                    line("/bin/echo moe-shell-usable > /dev/ttyS0")
                    wait("\nmoe-shell-usable\n")
                else:
                    line("cat /home/moetest > /dev/ttyS0")
                    wait("alpha\nbeta")
                    start = len(log()); line("moe /home/moetest"); wait("^S Save", start)
                    screenshot("reopened", cursor=(0, 0))
                    key("right")
                    screenshot("moved", cursor=(0, 1), cleared=(0, 0))
                    key("end")
                    screenshot("end", cursor=(0, 5), cleared=(0, 1))
                    key("ctrl-q")
                    line("/bin/echo moe-reboot-passed > /dev/ttyS0")
                    wait("\nmoe-reboot-passed\n")
                qmp("quit")
                process.wait(timeout=10)
            finally:
                if connection:
                    connection.close()
                if process.poll() is None:
                    process.terminate()
                    try:
                        process.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path, default=Path("menios.hdd"))
    parser.add_argument("--artifacts", type=Path)
    args = parser.parse_args()
    out = (args.artifacts or Path(tempfile.mkdtemp(prefix="menios-moe-"))).resolve()
    out.mkdir(parents=True, exist_ok=True)
    print(f"Artifacts: {out}", flush=True)
    image = out / "moe.hdd"
    shutil.copyfile(args.image, image)
    viewport = out / "viewport"
    viewport.write_text("\n".join(f"line{i:02d}-" + "x" * 220 for i in range(70)))
    subprocess.run(["mcopy", "-o", "-i", str(image) + "@@2M", str(viewport), "::/home/viewport"], check=True)
    boot(image, out, "edit")
    subprocess.run(["mcopy", "-o", "-i", str(image) + "@@2M", "::/home/moetest", str(out / "saved")], check=True)
    assert (out / "saved").read_bytes() == b"alpha\nbeta"
    subprocess.run(["mcopy", "-o", "-i", str(image) + "@@2M", "::/home/viewport", str(out / "viewport-saved")], check=True)
    assert (out / "viewport-saved").read_bytes() == viewport.read_bytes()
    boot(image, out, "reboot")
    print("PASS moe keys, scrolling, save, discard, shell return and reboot persistence", flush=True)


if __name__ == "__main__":
    main()
