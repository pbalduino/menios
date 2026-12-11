# Issue Dependency Diagrams

The meniOS project has grown to over 100+ tracked issues with complex interdependencies. To maintain readability, the dependency visualization has been split into multiple focused diagrams.

## Current network and console status (2026-12-08)

The PNG diagrams described below are historical snapshots. For the current
network dependency graph, use [issue #431](https://github.com/pbalduino/menios/issues/431).
e1000/raw Ethernet, ARP/IPv4/ICMP, UDP/TCP sockets, DHCP, persistent policy and
DNS are implemented (#67/#430/#68/#69/#432/#70/#433/#434/#435/#436/#444/#437).
#72 diagnostics and #73 extensions still have outstanding work.

`ls` ordering (#443) and the independent `moe` console editor (#445) are delivered.
Full termios (#336) remains open; it is not a hard dependency of moe's initial
raw-console implementation. See [network usage](userspace/network.md),
[moe](userspace/moe.md) and [milestone updates](MILESTONES.md).

## Kernel scheduling and timing

The [dispatch diagram](diagrams/kernel_dispatch.png) follows a user worker between processors and identifies the operations owned by the BSP. Its [Graphviz source](diagrams/kernel_dispatch.dot) accompanies the historical dependency snapshots.

## Available Diagrams

### 1. Critical Path (`issue_dependencies_critical.png`) 🔴

**Focus:** The critical path to TCC/GCC native compilation

**Size:** 237KB (compact and readable)

**Shows:**
- Foundation issues (all complete ✅)
- TCC blockers: #337 (Signal API ✅), #338 (Float parsing ✅) - **COMPLETE!**
- TCC port: #190 - **READY TO START!**
- binutils port: #191 - **BLOCKED BY #371**
- Bug blocker: #371 (ld freeze) - **CRITICAL**
- Timeline: TCC ready to start, binutils blocked pending bug fix

**Use this for:**
- Understanding what's blocking native compilation
- Prioritizing toolchain work
- Tracking progress to TCC milestone

**Key Insights:**
- ✅ TCC has zero blockers - ready to start!
- ⚠️ binutils build complete but blocked by ld freeze bug (#371)
- 🚨 #371 is the critical blocker for native compilation

---

### 2. libc Ecosystem (`issue_dependencies_libc.png`) 📚

**Focus:** All C standard library implementation work

**Size:** 494KB

**Shows:**
- Foundation: Minimal libc #193 (complete ✅)
- Doom libc gaps: #304-#310 (all complete ✅)
- **TCC blockers:** #337 (Signal API ✅ CLOSED), #338 (Float parsing ✅ CLOSED)
- **Stubbed functions:** #364 (parent), #367-#369, #347, #21, #327
  - ✅ stat/fstat/lstat (complete for FAT32, skeletal)
  - ✅ access(), realpath() (complete)
  - ⚠️ pathconf() (partial - #368)
  - ✅ chmod/fchmod (#365); ✅ utime (#317)
  - ✅ pseudo-fs metadata (#366); ✅ rich FAT32 metadata (#367)
  - ✅ brk/sbrk (#423 - libc shim)
  - ❌ gets() (deliberately not implemented - security vulnerability)
- Thread safety: #339 (depends on pthread #109)
- Extended features: stdio, math, regex, TTY helpers, multiplexing
- IPv4 UDP/TCP sockets and DNS are now implemented; AF_UNIX, locale, wide-char and dynamic loader work remain separate.

**Use this for:**
- Understanding libc completeness
- Planning POSIX compliance work
- Identifying gaps for specific programs

**Key Categories:**
- ✅ **Complete:** Basic libc, Doom gaps, Signal API, Float parsing
- 🟡 **Stubbed Functions:** #364 tracking (partially complete - stat family done)
- 🔵 **Threading:** Thread-safe libc (after pthread)
- 🟡 **Extended:** Additional POSIX features
- 🟣 **Future:** Nice-to-have features

**Recent Progress:**
- ✅ #337 (Signal API) - CLOSED
- ✅ #338 (Float parsing) - CLOSED - TCC blockers resolved! 🎉
- ✅ #371 (ld freeze bug) - **CLOSED** - as and ld working! 🎉
- ✅ #373 (realpath command) - **CLOSED** - Quick win complete! 🎉
- ✅ #364 (Stubbed functions) - CLOSED (93% complete: 13/14 functions, only gets() remains)
- ✅ #370 (stat command) - **CLOSED** - File metadata tool now ships in `/bin/stat`
- 🆕 #372 (shutdown command) - NEW - Clean ACPI power-off from userland (quick win)
- ✅ #191 (binutils) - Build complete, **READY FOR TESTING** (unblocked)

**Recently Closed (21 issues):**
- #58, #137, #138, #145, #149, #151, #152, #153, #155, #167, #168, #226, #284, #285, #316, #337, #338, #364, #371, #373, #423

---

### 3. Hardware Infrastructure (`issue_dependencies_hardware.png`) ⚡

**Focus:** ACPI, PCI, device drivers, audio, and networking

**Size:** ~250KB

**Shows:**
- PCI infrastructure: #335, #280 (complete ✅)
- UACPI integration: #276 (complete ✅ – 22/22 primitives)
- Work queue / IRQ / I/O port infrastructure (#278/#279/#281) marked complete ✅
- Drivers ready to implement:
  - #67 (e1000 network) — now completed; see the current graph above
  - #336 (termios)
  - #382 / #383 (audio stack)
- Networking stack — the snapshot predates the completed IPv4/UDP/TCP/DHCP/DNS deliveries

**Use this for:**
- Planning driver bring-up now that ACPI infrastructure is done
- Prioritising networking vs. audio milestones
- Tracking remaining hardware-focused work after UACPI

**Current network note:** e1000 and the host IPv4 stack are delivered. Remaining network work is tracked in #431.

---

### 4. Full Diagram (`issue_dependencies_full.png`) 📊

**Focus:** Complete dependency graph (all issues)

**Size:** 894KB (large and complex)

**Shows:** Everything - all 100+ issues with all dependencies

**Use this for:**
- Reference/archive purposes
- Comprehensive dependency analysis
- When you need to see the full picture

**Note:** This diagram is intentionally complex and may have overlapping elements. Use the focused diagrams above for specific areas.

---

## Quick Reference

| Diagram | Size | Issues | Best For |
|---------|------|--------|----------|
| **Critical** | 237KB | ~15 | TCC/toolchain path |
| **libc** | 494KB | ~30 | Library implementation |
| **Hardware** | 239KB | ~15 | Drivers & ACPI |
| **Full** | 894KB | 100+ | Complete reference |

## Color Coding

All diagrams use consistent color coding:

- 🟢 **Green (dashed):** Complete ✅
- 🔴 **Red/Pink:** Critical blockers ⚠️
- 🔵 **Blue:** Threading/concurrency
- 🟡 **Yellow/Orange:** Medium priority / In progress
- 🟣 **Purple:** Future / Nice to have
- ⚪ **Gray:** Background/foundation

## Source Files

Diagrams are generated from Graphviz `.dot` files:

- `issue_dependencies_critical.dot` → `.png`
- `issue_dependencies_libc.dot` → `.png`
- `issue_dependencies_hardware.dot` → `.png`
- `issue_dependencies_full.dot` → `.png`

To regenerate:
```bash
cd docs/diagrams
dot -Tpng kernel_dispatch.dot -o kernel_dispatch.png
dot -Tpng issue_dependencies_critical.dot -o issue_dependencies_critical.png
dot -Tpng issue_dependencies_libc.dot -o issue_dependencies_libc.png
dot -Tpng issue_dependencies_hardware.dot -o issue_dependencies_hardware.png
sfdp -Tpng issue_dependencies_full.dot -o issue_dependencies_full.png
```

**Note:** The full diagram uses `sfdp` instead of `dot` for better force-directed layout.

## Maintenance

When updating diagrams:

1. **Add new issues** to the appropriate diagram(s)
2. **Update status** when issues are completed (change to green/dashed)
3. **Add dependencies** as edges between nodes
4. **Regenerate PNGs** using the commands above
5. **Update this README** if adding new diagram categories

## Related Documentation

- [ISSUE_DEPENDENCY_ANALYSIS.md](ISSUE_DEPENDENCY_ANALYSIS.md) - Detailed text analysis
- [MILESTONES.md](MILESTONES.md) - Project milestones
- [Road to GCC](road/road_to_gcc.md) - Compilation roadmap
- [Road to Doom](road/road_to_doom.md) - Gaming milestone

---

**Diagram Snapshot:** 2025-10-31
**Documentation Updated:** 2026-12-08
**Total Issues Tracked:** 100+
**Diagrams:** 4 (3 focused + 1 complete)

---

## Historical Blocking Issue: #279

**Issue #279 (Dynamic IRQ handler registration)** was a blocker in the original snapshot. IRQ registration and e1000 are now implemented; the following list records the earlier dependency rationale.

### Blocked Issues

1. **#276** - UACPI kernel interface (ACPI System Control Interrupt handling)
2. **#67** - e1000 network driver (TX/RX interrupts)
3. **#382** - AC'97 audio driver (DMA buffer completion interrupts)
4. **#383** - Kernel audio core (interrupt notification path)
5. **#33** - Audio subsystem parent (blocks entire audio stack for Doom)

### Impact

Without #279:
- ❌ No ACPI event handling (power button, thermal events)
- ❌ No interrupt-driven networking (must use inefficient polling)
- ❌ No audio subsystem (blocks Doom audio milestone)
- ❌ Cannot achieve acceptable audio latency

### Recommendation

**Historical dependency rationale for #279:**
- ACPI infrastructure (1 issue)
- Networking stack (1 issue)
- Audio subsystem (3 issues + Doom milestone)
