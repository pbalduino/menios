# Native shell validation

Build with `make build`, then run this **inside meniOS**:

```
/bin/shell_check run
```

The supervisor runs `/bin/mosh /home/shell_validation.mosh`, creates an exclusive
per-run filename prefix in `/tmp`, waits for the script and removes its known
files even when an assertion fails. tmpfs currently has no directory-creation
operation, so the suite uses flat files. Each assertion prints PASS/FAIL, followed
by totals and `SHELL_SUITE_EXIT=0` on success. A missing summary, failed assertion,
failed child, or cleanup error produces a nonzero exit. Run it twice to check
repeatability. `shell_check run --negative` deliberately fails one assertion and
must return 1.

The script covers external execution and PATH lookup; cd/pwd, echo, export,
unset, help and exit; environment inheritance; `>`, `<`, `>>`, `2>`, `2>&1`;
three-stage pipelines and EOF; `&&`/`||`; touch, ls, cat, env, true/false, ps and
kill; tmpfs files; null/zero reads at sizes 0–65536 with guards; and caught/ignored
signal dispositions, blocked/pending masks and failed exec behavior. It tests
redirection of external commands; redirection/pipelines of parent-shell builtins
are not implemented by this change.

The companion host controller validates the interactive parts with real PS/2
keyboard events:

```
python3 scripts/qemu_shell_validation.py --cpus 1
python3 scripts/qemu_shell_validation.py --cpus 2
```

It boots the existing image with `-snapshot`, runs two positive suites and a
negative control, checks all expected assertion counts, exercises PATH completion
and history, then runs `cat /dev/zero`, Ctrl+Z, jobs, bg, fg and Ctrl+C. It checks
stopped state with ps, renewed reads after bg, SIGINT exit and shell recovery.
`--interactive-only` skips the scripts for focused keyboard/job-control testing.
`--listings-only` checks directory contents, mount-point isolation, default
name sorting and `ls -U` enumeration order; see
[VFS directory listings](architecture/vfs_directory_listing.md).
`--powerdown-only` runs the network/procfs and root-filesystem smoke checks, injects an
ACPI power-button event through QMP, and requires one deferred shutdown callback
and a successful QEMU exit. It exercises SCI-to-worker handoff without running
the shell script or interactive job-control suite:

```sh
python3 scripts/qemu_shell_validation.py --powerdown-only --timeout 90
```

The controller rejects guest exceptions, imposes timeouts, terminates its own QEMU process,
and retains serial output, screenshots and LAPIC samples in the printed artifact
directory. It never writes the source disk image or the user's COM1 log.

Two configured virtual CPUs do not establish SMP support. Snapshot runs do not
validate persistence across boots. These checks complement host unit tests;
they do not establish correctness of every shell feature or every filesystem.

## USB and international input checks

Run `python3 scripts/qemu_shell_validation.py --usb xhci` or `--usb ehci` against the standard disk image to exercise two LUNs, the live hardware inventory and ext2 unmount after clean and surprise removal. The xHCI case also reads a signed mouse movement and disconnects a nested hub. [USB validation](architecture/usb.md#validation)

Use `--unicode-only` to type a dead-key sequence and a Compose character through the international PS/2 layout, delete a complete UTF-8 character, retype it and verify the bytes printed by Mosh. [Unicode checks and coverage](userspace/unicode.md#reproducing-the-checks)

## Script execution

Mosh accepts `mosh path/to/script` and `mosh -c command` (one command argument).
Script mode skips the interactive startup file and prompt, runs one command or
compound expression per line, accepts comments/blank lines and a final line
without a newline, and returns the last command's status. `exit [0..255]` returns
the specified status, or the previous status when omitted. `$?` expands to the
previous command's decoded exit status. Scripts longer than
the per-line buffer fail with status 2. The script descriptor is close-on-exec.
This is Mosh syntax, not a claim of POSIX shell compatibility.

## Regressions covered

The three-command pipeline caught a lost wakeup in `kcondvar_broadcast`: setting
READY before `proc_mark_ready` prevented insertion into the scheduler queue.
Broadcast now lets the scheduler own that transition. `make test-scheduler`
checks that all waiters enter the real ready queue exactly once. Process listings
also expose stopped processes as `T`, allowing the keyboard controller to assert
suspension without relying on the prompt alone.

Signal reset/resumption and streaming device behavior are described in
[the syscall ABI](architecture/syscall_abi.md) and
[file descriptors](architecture/file_descriptors.md). Completion behavior and
its FAT32 constraints are described in [PATH completion](architecture/shell_completion.md).

The negative control also covers status propagation. Mosh expands `$?` to the
previous command result; the assertion recorder rejects nonnumeric input rather
than converting an unexpanded token into a false success. The host controller
rejects an unexpected suite exit immediately.

## Host validation (2026-12-07)

`make build`, `make test` (369 passed, 2 ignored, no failures, plus scanf checks)
and `make test-scheduler` (13 passed) succeeded. After adding `$?` and preserving numeric arguments before redirects, the affected
host suites were rerun: 13 execution tests and 37 line-editor tests passed,
along with signal, cat, devfs and pipeline tests. The two full-suite skips cover
a native signal frame and a large sbrk growth rejected by the host.

The child-script exit-status case also checks numeric arguments before output
redirection: `echo exit 7 > file` must write `exit 7`, while `2> file` redirects
stderr. Operator spacing retains adjacent descriptor prefixes and the parser no
longer consumes separated numeric arguments as file descriptors.

The interactive test exposed a nonblocking wait bug: `waitpid(WNOHANG)` marked
its caller WAITING even when it returned immediately. A timer could then remove
Mosh from the run queue after `jobs`, leaving nobody able to resume a stopped
child. Nonblocking polls now preserve the caller's runnable state and clear
blocking-wait bookkeeping; syscall regression tests cover active and stopped
children without pending status changes.

## Native validation (2026-12-07)

In one QEMU boot with one configured CPU, the guest script reported 27 passed /
1 deliberately failed / exit 1 for the negative control, then 28 passed / 0 failed /
exit 0 twice. The subsequent interactive phase exposed the WNOHANG bug described
above. After that correction, the syscall/signal suite passed (17 passed,
1 native-frame skip), and `--interactive-only` completed on fresh boots with
both one and two configured CPUs: PATH completion, history, continuous zero
reads, stopped state in ps, jobs, bg, fg, SIGINT termination and shell recovery.
No guest exception occurred in those final focused runs.

## Editor and configuration workflows

[moe](userspace/moe.md) is a standalone console editor, separate from Mosh's
command-line editor. Its keybindings include Ctrl+S/Q for save/quit, Ctrl+Z for
undo, arrows with scrolling, Tab/Shift+Tab and whole-line deletion. Console input
reservation keeps Mosh from consuming these keys while waiting for moe.

```sh
make test-ls test-moe
python3 scripts/qemu_moe_validation.py
```

The native editor runner uses a disposable persistent disk, real PS/2 keys and
framebuffer captures. It verifies save/reopen, explicit discard, vertical and
horizontal scrolling, unchanged file bytes after navigation, return to Mosh,
external stop/resume/termination and persistence after reboot. `shell_check
moe-signals` is its guest-side signal/ownership assertion. This does not replace
the shell job-control regression above.

Use `moe /etc/network.conf` followed by `netctl network validate` and
`netctl network reload` for guest-side network tests. The init-supervised
network service, rather than `.moshrc`, owns boot configuration. See
[network usage](userspace/network.md) for DHCP, static settings and DNS.

## Integrated validation (2026-12-09)

After #321, #349 and #447–#454, `make test` completed with 531 Unity tests,
zero failures and two existing host exclusions across 78 Unity executables;
the standalone scanf tests also passed. Focused targets passed for the scheduler
(24 tests, including the subsequently added real cache/OOM case), block cache
(11), workqueue (6), and exception output (1).

The FAT32-root image used in that run passed 34 native VM checks and the interactive shell checks,
including FAT32 write/read with e1000 present, completion/history and job-control
recovery. A separate `--powerdown-only` run handled the SCI event through the
worker and powered off without a fault. The Arch-native GCC 16.2.1 image also
passed all 34 VM checks; see [build tools](tools.md#build-integration).

These runs validate the current scheduler with one or two configured vCPUs;
they do not establish SMP support. The two full-suite exclusions remain native
signal-frame verification and a large sbrk growth rejected by the host.

## Interactive mouse

After `make build`, run the four console configurations from the repository root.

```sh
for mode in none ps2 usb both; do
    python3 scripts/qemu_shell_validation.py --mouse "$mode" || exit 1
done
```

The no-mouse case writes a visible marker and checks for a diagnostic without a screen clear. With a mouse, the guest checks the device label, cursor displacement, clicks, drags, wheel direction, keyboard exit, return to the shell and delivery to independent subscribers. USB coverage includes two simultaneous mice and replacement after the last mouse disconnects.
