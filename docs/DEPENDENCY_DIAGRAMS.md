# Project diagrams

The issue graphs record GitHub state on 2026-12-11. Green boxes are closed issues
and yellow boxes are open issues. A solid arrow runs from a prerequisite to
the issue that uses it. Dashed blue arrows connect a subtask to its tracker.
A dotted arrow identifies a duplicate. Closure can also mean that work moved to
another issue, as happened with #341 and the socket tracker #71.

| View | Contents | Source | Image |
| --- | --- | --- | --- |
| Native compilation | TCC #190 and its signal, math and native binutils dependencies | [DOT](diagrams/issue_dependencies_critical.dot) | [PNG](diagrams/issue_dependencies_critical.png) |
| libc | SDK facilities, POSIX threads, sockets and descriptor readiness | [DOT](diagrams/issue_dependencies_libc.dot) | [PNG](diagrams/issue_dependencies_libc.png) |
| Hardware | ACPI, PCI, e1000, host IPv4, socket delivery and audio | [DOT](diagrams/issue_dependencies_hardware.dot) | [PNG](diagrams/issue_dependencies_hardware.png) |
| Full project | All 438 issues in the snapshot, including issues with no recorded relationship | [DOT](diagrams/issue_dependencies_full.dot) | [PNG](diagrams/issue_dependencies_full.png) |
| Kernel dispatch | User pthread placement, service on the bootstrap processor, blocking and wakeup | [DOT](diagrams/kernel_dispatch.dot) | [PNG](diagrams/kernel_dispatch.png) |

The full graph includes GitHub blocking relations and sub-issues, prerequisites
listed in issue descriptions, and the implementation relations shown in the
focused views. Issue labels give the status explicitly so they remain readable
in monochrome. The [SMP roadmap](road/road_to_smp.md) describes the execution
paths shown in the dispatch diagram.

Regenerate all PNGs from the repository root with Graphviz. Each source
specifies its layout where it differs from the default.

```sh
for source in docs/diagrams/*.dot; do
    dot -Tpng "$source" -o "${source%.dot}.png"
done
```
