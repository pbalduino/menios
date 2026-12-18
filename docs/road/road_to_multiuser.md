# Road to Multi-User Support

This document outlines the work needed to evolve meniOS from a single-user system into a kernel and userland with user identities, enforced permissions, and authenticated sessions. The implementation stages below are future planning material, not active commitments.

## Priority Decision — 2026-12-07, Reaffirmed 2026-12-10

Multi-user support remains a nice-to-have feature, deferred with no target date. Updating this roadmap does not reprioritize implementation. The current priority remains memory safety, data integrity, stability, and useful single-user features.

Resume this initiative only after an explicit decision to prioritize multi-user support. Do not introduce credentials, authentication, or user-based permission enforcement solely to address individual review findings now. In particular, ownership checks for `kill()` ([code review item 2.4](../code_review_report.md#24-adiado--permissões-de-kill-dependem-do-suporte-a-múltiplos-usuários)) remain deferred until the identity and signal authorization model is defined. Special protection for essential processes such as `init` is a separate decision.

## Goals & Non-Goals

- Give each process credentials that the kernel uses to authorize access to files, processes, IPC, devices, and privileged operations.
- Define ownership and permission semantics for every supported filesystem, including persistence where required.
- Authenticate accounts in userland and launch shells with the appropriate credentials and session state.
- Supply libc interfaces, account administration tools, and tests that exercise permission boundaries.

The first milestone should use a bounded local account/group model and an explicitly defined administrative identity. ACLs, mandatory access control, PAM, network directories, multi-factor authentication, setuid/setgid executables, and `su`/`sudo` are outside that initial scope. Define their unsupported behavior rather than silently granting privileges. A login process can start privileged and permanently drop privileges without requiring setuid executables.

SMP, NUMA, pthreads, and a GUI are not prerequisites. Future threading work must preserve the credential and resource-lifetime rules established here.

## Multiple Sessions Are Not Multiple Users

Several terminal sessions may run under the same identity. TTY/termios, process groups, and pseudoterminals can therefore be developed for single-user applications and remote access without activating this roadmap.

- [#169 — TTY subsystem](https://github.com/pbalduino/menios/issues/169) and [#336 — termios](https://github.com/pbalduino/menios/issues/336) cover related terminal foundations; reconcile their overlapping scopes before implementation.
- [#462 — device readiness](https://github.com/pbalduino/menios/issues/462) plans `poll()` integration for console/TTY devices; that work must follow the read semantics of the implemented line discipline.
- PTYs and session/foreground-process-group support are further work for independent remote shells. Existing Mosh job tracking and console ownership by PID are not a complete POSIX session model.
- A Telnet client or server is a userland protocol implementation over the existing TCP sockets. A conventional server connects a shell to a PTY. Telnet access itself neither creates user isolation nor provides encrypted credential transport.
- The current moe uses keyboard events and console-ownership interfaces specific to meniOS. Running it through a remote PTY would require adapting its input/output path; adding accounts would not provide that adaptation.

Multiple accounts do not require multiple simultaneous sessions in the first delivery. Conversely, multiple sessions alone do not establish security boundaries between accounts.

## Current Starting Point — Checked 2026-12-10

| Area | Current implementation and remaining gap |
| --- | --- |
| Process identity | `proc_info_t` in `include/kernel/proc.h` has no UID/GID credentials or supplementary groups. The system has an implicit single-user policy, not an implemented root/user distinction. |
| File metadata | `struct stat` exposes UID/GID fields, and the ext2 driver supplies persistent inode ownership. Filesystems with synthetic ownership use zero. |
| Mode changes | `SYS_CHMOD` and `SYS_FCHMOD` already delegate to filesystem operations. FAT32 maps writable bits to its read-only attribute; tmpfs stores mode metadata in memory. Neither constitutes complete user/group authorization. |
| Creation mask | `umask()` in `src/libc/stat.c` keeps a static libc value. It is not a kernel-enforced process creation mask and does not provide the required lifecycle/exec semantics. |
| Storage | The default root is writable ext2. VFS also mounts the FAT32 ESP, devfs, procfs and tmpfs. |
| Signals | `syscall_kill_handler()` rejects the kernel process as a target but does not check caller/target ownership. Existing signals and Mosh job control can be reused with explicit authorization/session rules. |
| Terminal | `/dev/tty0` supports basic I/O, console claim/release, and `TIOCGWINSZ`. Termios attributes, full session control, and PTYs remain separate work. |
| Tests | Filesystem metadata, process lifecycle, and terminal features have existing tests. Cross-user authorization cannot be claimed from those tests. |

Current code references: [process state](../../include/kernel/proc.h), [filesystem metadata](../../include/kernel/fs/core.h), [syscalls](../../src/kernel/syscall/syscall.c), [libc stat APIs](../../src/libc/stat.c), and [terminal operations](../../src/kernel/fs/core/file.c).

## Phase Breakdown

### Phase 1: Credential Model and Lifecycle

- Define real/effective IDs, saved-ID behavior, primary and supplementary groups, and a kernel-owned creation mask. Document any deliberately unsupported POSIX operations.
- Extend `proc_info_t` and define bootstrap credentials for init, user processes, and kernel workers. Do not infer administrative privilege from a PID or from being a kernel thread.
- Specify inheritance and cleanup through fork, exec, exit, and failed process creation. An ordinary exec must not reset credentials or the creation mask.
- Define the initial administrative policy, permitted identity transitions, and permanent privilege dropping before exposing setters to applications.
- Add UID/GID query/set interfaces and group APIs through `include/`, `include/menios/syscall.h`, libc, and the syscall handlers, following the existing ABI conventions.

**Deliverables**

- Credential data model and authorization helpers with documented ownership/lifetime rules.
- Tests for inheritance, rejected identity changes, group bounds, and inability to regain privileges after a permanent drop.
- An x86-64 implementation plan matching the current target; future architecture builds are independent work.

### Phase 2: Ownership Metadata and Storage Policy

- Extend VFS/driver metadata to carry real owner/group values and supported mode bits, including through `stat()` and descriptor-based operations.
- Define ownership at creation, group inheritance, directory search permissions, and kernel application of `umask`.
- Specify devfs/procfs ownership and visibility, plus in-memory ownership for tmpfs and IPC objects.
- Select a persistent storage strategy before placing account databases or private home directories on disk.

FAT32 has no native Unix UID/GID or full mode storage. Choose and document one of these approaches:

1. Use fixed owner/group/mode policy for FAT32 mounts and a filesystem with persistent POSIX metadata for private data, such as the ext2 root.
2. Design protected auxiliary metadata, including synchronization with file creation, rename, deletion, and recovery. This has its own persistence and consistency costs.

A mount-wide policy alone cannot represent different owners for individual home directories on the same FAT32 volume. Existing FAT32 `chmod` support must not be presented as that capability. The writable ext2 root can store per-user ownership. Credential checks still belong in the kernel.

**Deliverables**

- A filesystem support matrix, persistence policy, and image packaging/migration plan.
- Reboot tests for ownership and permissions on the selected persistent backend; tmpfs metadata is intentionally volatile.
- Consistent handling of unsupported ownership/mode operations.

### Phase 3: Permission Enforcement and Isolation

- Enforce authorization in shared kernel/VFS paths, including parent-directory search/create/delete rules, file reads/writes/exec, truncation, mode changes, and future ownership changes.
- Define descriptor behavior across credential changes, fork/dup/exec, and existing open handles. Review inherited descriptors before launching an unprivileged program; pathname checks alone do not constrain already-open resources.
- Apply caller/target policy to signals and process information. Cover IPC/shared memory and device access, including raw disk/network/framebuffer interfaces.
- Gate administrative operations such as network configuration, clock changes, shutdown, and future mount operations. Preserve ordinary socket use according to the selected policy.
- Review address-space isolation, user-copy paths, mappings, and hardware access for cross-user exposure, building on existing memory protections rather than assuming UID fields create isolation.
- Specify ABI-compatible errors: authorization failures use the appropriate `EACCES`/`EPERM`; `ENOTTY` describes an inappropriate ioctl, not a generic lack of permission.
- Define shared writable-directory rules, including sticky-bit behavior if `/tmp` is shared, and safe defaults for filesystems that cannot represent the requested policy.

**Deliverables**

- An operation-by-identity permission matrix, enforced in the kernel rather than relying on cooperative applications.
- Host and native tests for two unprivileged identities and an administrator, covering both allowed and denied operations.
- No authenticated multi-user release before these checks cover the exposed interfaces. Isolation is a prerequisite for login, not a final optional hardening pass.

### Phase 4: Accounts, Authentication, and Session Launch

- Define local account/group lookup and separate public account metadata from protected password hashes, for example `/etc/passwd`, `/etc/group`, and `/etc/shadow`.
- Use an established password-hashing implementation with unique salts and configurable cost. Evaluate Argon2id or an appropriate established alternative against the available runtime and memory budget; do not use plain SHA-256 or a custom reduced bcrypt implementation. See [OWASP password storage guidance](https://cheatsheetseries.owasp.org/cheatsheets/Password_Storage_Cheat_Sheet.html).
- Consume trustworthy randomness for salt generation from [#139 — CSPRNG/getrandom](https://github.com/pbalduino/menios/issues/139), or document a trusted offline provisioning mechanism. Failure to obtain suitable randomness must not create predictable credentials.
- Implement `login` in userland. After successful authentication, establish the intended terminal/session, groups and IDs, drop privileges, set a controlled environment and home directory, and exec the selected shell. Abort on any failed transition.
- Add bounded parsing, protected credential updates, secret handling, and authentication retry limits without logging passwords or hashes.
- Integrate login with init's configuration. Keep explicit single-user/autologin deployment options; do not implicitly require passwords for every existing development boot.

**Deliverables**

- A local console login/logout path and protected persistent account storage.
- Correct restoration/release of terminal state and session resources after normal exit, suspension where supported, or failure.
- A separate decision for remote authentication and encrypted transport; a local login milestone does not require Telnet or SSH.

### Phase 5: Userland and Administration

- Add account/group lookup interfaces and basic tools such as `id`, `whoami`, `passwd`, and ownership administration for the supported privilege model.
- Update existing tools to display ownership and report kernel permission failures. File access decisions must remain in the kernel.
- Define home directory creation, shell selection, default modes, and an initial offline administrative workflow. An unprivileged `passwd` needs an explicitly designed privileged update mechanism; do not add implicit privilege escalation.
- Document recovery access, account provisioning, and migration of existing images. Preserve boot-critical files and configuration permissions.

**Deliverables**

- Usable account provisioning and maintenance, libc interfaces, and user documentation.
- Integration tests for command exit codes, file ownership display, home isolation, and rejected account changes.

### Phase 6: Resource Limits and Operational Follow-ups

- Define baseline global/per-account bounds for process, descriptor, and memory consumption, with accounting across fork and shared resources. Do not treat a libc allocator cap as a kernel resource limit.
- Add bounded diagnostics for authentication and authorization failures without exposing secrets or private process data.
- Assess quotas, audit retention, richer administrative delegation, and advanced authentication only after the initial model is validated.

**Deliverables**

- Documented resource limits and remaining availability limitations, with exhaustion/recovery tests for the chosen scope.
- Follow-up issues for optional features; mandatory access checks from Phase 3 must already be complete.

## Testing Strategy

- Reuse the host tests under `test/` and the project's `make test`/focused targets. Add tests for credentials, filesystem metadata, authorization, and account parsing when those components are implemented.
- Validate fork/exec inheritance, failed privilege drops, group changes, invalid inputs, and cleanup on all error paths.
- Exercise path and descriptor access, directory traversal, shared temporary directories, signal delivery, IPC, procfs visibility, and privileged devices with separate identities.
- Use isolated QEMU images to test ownership persistence, login/logout, incorrect credentials, provisioning failures, and simultaneous sessions if included in the milestone.
- Preserve existing single-user boot, Mosh/moe behavior, redirection, pipes, network tools, and tests. Remote-editor support requires its own validation.
- Treat host tests as component evidence, not proof of native isolation. Record the tested configuration and limits with each delivery.

## Suggested Milestone Ordering

1. Agree on the credential model and filesystem policy; implement credential lifecycle and test metadata in memory.
2. Implement the chosen persistent ownership backend and kernel authorization together, including device/process/IPC boundaries.
3. Integrate terminal/session foundations as needed for the selected login interface. These can also advance independently for single-user consumers.
4. Deliver local login and account tools only after authorization, storage protection, and password provisioning are validated.
5. Expand resource controls, simultaneous sessions, and remote access according to actual requirements.

Each milestone should have bounded acceptance criteria, tests, and documentation. No dates or new implementation issues are assigned by this roadmap update.

## Related Issues and Completed Foundations

| Reference | Role and status |
| --- | --- |
| #65, #189, #181 | Existing VFS, FAT32 writing, and tmpfs foundations. They do not establish per-user authorization. |
| #365, #366, #367, #317 | Completed mode, pseudo-filesystem metadata, FAT32 metadata, and timestamp work. FAT32 remains limited by its native format; tmpfs data remains volatile. |
| [#232](https://github.com/pbalduino/menios/issues/232#issuecomment-7552784194) | Closed as **not planned** on 2026-12-09. The useful chmod/fchmod subset exists; chown, ownership enforcement, and the broader proposal were not delivered. Create or rescope follow-ups only when multi-user work is explicitly prioritized. |
| [#227](https://github.com/pbalduino/menios/issues/227) | Writable ext2 with persistent ownership and modes. |
| [#169](https://github.com/pbalduino/menios/issues/169), [#336](https://github.com/pbalduino/menios/issues/336), [#462](https://github.com/pbalduino/menios/issues/462) | TTY, termios, and device readiness work shared with single-user applications. PTY/session scope must be made explicit when planned. |
| [#139](https://github.com/pbalduino/menios/issues/139) | Kernel randomness for in-system credential provisioning is available with the QEMU entropy device. Physical machines still need a trusted seed source. |

Older issue examples and file paths are design history, not implementation specifications. Reconcile dependencies and acceptance criteria against the code before starting each phase.

## Open Decisions After Reprioritization

- Initial credential API subset, saved-ID rules, supplementary-group bounds, and administrative policy.
- Persistent metadata backend, FAT32 mount policy, and disk-image migration strategy.
- Supported terminal/session model and whether simultaneous logins are included initially.
- Password-hashing library, resource budget, entropy/provisioning path, and credential-update mechanism.
- Baseline resource limits, recovery workflow, and optional remote access scope.

---

**Last Updated:** 2026-12-17
**Status:** Deferred, nice to have. This update corrects the roadmap; it implements no credentials, authentication, permissions, or session features.
**Timeline:** No target date. Implementation requires explicit reprioritization.

## Root home and boot file visibility

On the ext2 image, `/root` belongs to UID 0 with mode 0700. When process credentials and VFS permission checks land, only root may list, traverse or open its contents. The same root-only access applies to boot files (kernel, Limine configuration and EFI loaders). Mount policy must enforce this on the FAT32 volume, including alternate mounts and the legacy FAT-only layout, where ordinary users still need access to userland files. Access to a parent disk or partition device must require appropriate privilege. Read-only sector protection applies to root as well.

Validate with two distinct credentials. UID 0 can read boot files and traverse `/root`; a non-root user gets `EACCES` for listing, lookup, open and direct access by known name. Include alternate mount paths, raw disk reads and the legacy boot layout. Until the kernel enforces credentials, directory mode bits record the intended policy.
