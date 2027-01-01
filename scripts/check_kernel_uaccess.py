#!/usr/bin/env python3
"""Check direct user-address flows in syscall implementations with Clang's C AST."""
import argparse
import bisect
import json
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
REGISTERS = {"rdi", "rsi", "rdx", "r10", "r8", "r9"}
# Arguments consumed as memory by functions which do not perform uaccess.
SINKS = {"memcpy": (0, 1), "memmove": (0, 1), "memset": (0,), "memcmp": (0, 1),
         "strlen": (0,), "strnlen": (0,), "strcpy": (0, 1), "strcmp": (0, 1),
         "sprintf": (0, 1), "snprintf": (0, 2)}
# Destination of a kernel snapshot. Pointer fields in that snapshot are still user addresses.
READS = {"uaccess_read": 1, "user_buffer_in": 0, "proc_user_copy_in": 1}
WRAPPERS = {"ImplicitCastExpr", "CStyleCastExpr", "ParenExpr", "ConstantExpr"}

def children(node):
    return node.get("inner", [])

def unwrap(node):
    while node.get("kind") in WRAPPERS and children(node):
        node = children(node)[0]
    return node

def decl(node):
    return unwrap(node).get("referencedDecl", {})

def local_id(node):
    node = unwrap(node)
    if node.get("opcode") == "&":
        return local_id(children(node)[0])
    return decl(node).get("id")

def walk(node):
    yield node
    for child in children(node):
        yield from walk(child)

def pointer(node):
    return "*" in node.get("type", {}).get("qualType", "")

class Function:
    def __init__(self, definition):
        self.body = children(definition)[-1]
        self.name = definition["name"]
        self.args = [n["id"] for n in children(definition) if n["kind"] == "ParmVarDecl"]
        self.tainted = set()
        self.snapshots = set()

    def derived(self, expr):
        node = unwrap(expr)
        kind = node.get("kind")
        kids = children(node)
        if kind == "DeclRefExpr":
            return local_id(node) in self.tainted
        if kind == "MemberExpr":
            if node["name"] in REGISTERS and "syscall_frame_t" in kids[0].get("type", {}).get("qualType", ""):
                return True
            return pointer(node) and any(local_id(v) in self.snapshots for v in walk(kids[0]))
        if kind == "ConditionalOperator":
            return any(self.derived(v) for v in kids[1:])
        if kind == "BinaryOperator" and node.get("opcode") in ("+", "-"):
            operands = [v for v in kids if pointer(v)] if pointer(node) else kids
            return any(self.derived(v) for v in operands)
        if kind == "UnaryOperator" and node.get("opcode") == "&":
            inner = unwrap(kids[0])
            return inner.get("kind") in ("ArraySubscriptExpr", "MemberExpr") and self.derived(children(inner)[0])
        return False

def audit(path, clang):
    command = [clang, "-target", "x86_64-unknown-none", "-std=gnu11", "-ffreestanding",
               "-nostdinc", "-Iinclude", "-Ivendor/tinycrypt/include", "-DMENIOS_KERNEL", "-DUACPI_KERNEL_INITIALIZATION",
               "-Wno-everything", "-fsyntax-only", "-Xclang", "-ast-dump=json", str(path)]
    ast = json.loads(subprocess.check_output(command, cwd=ROOT))
    funcs = {n["name"]: Function(n) for n in children(ast) if n.get("kind") == "FunctionDecl"
             and children(n) and children(n)[-1]["kind"] == "CompoundStmt"
             and "includedFrom" not in n.get("loc", {})}
    lines = [m.start() for m in re.finditer(b"\n", path.read_bytes())]
    findings = set()

    def report(fn, n, action):
        loc = n.get("range", {}).get("begin", {})
        pos = loc.get("expansionLoc", loc).get("offset", 0)
        findings.add((bisect.bisect_left(lines, pos)+1, fn.name, action))

    def inspect(fn, n, address=False):
        kind, op, kids = n.get("kind"), n.get("opcode"), children(n)
        if kind == "UnaryExprOrTypeTraitExpr": return  # sizeof/alignof do not dereference the operand
        if kind == "VarDecl" and kids and fn.derived(kids[-1]):
            fn.tainted.add(n["id"])
        if kind == "BinaryOperator" and op == "=" and fn.derived(kids[1]):
            binding = local_id(kids[0])
            if binding: fn.tainted.add(binding)
        if not address and kids and fn.derived(kids[0]) and (
                kind == "ArraySubscriptExpr" or (kind == "UnaryOperator" and op == "*") or
                (kind == "MemberExpr" and n.get("isArrow"))):
            report(fn, n, "direct user memory access")
        if kind == "CallExpr" and kids:
            name = decl(kids[0]).get("name", "")
            args = kids[1:]
            if name in READS and len(args) > READS[name]:
                binding = local_id(args[READS[name]])
                if binding: fn.snapshots.add(binding)
            for i, arg in enumerate(args):
                if not fn.derived(arg): continue
                if i in SINKS.get(name, ()):
                    report(fn, n, "unchecked argument to " + name)
                if not name and pointer(arg):
                    report(fn, n, "unchecked pointer passed to callback")
                callee = funcs.get(name)
                if callee and i < len(callee.args):
                    callee.tainted.add(callee.args[i])
        for child in kids:
            inspect(fn, child, op == "&" or (address and kind in WRAPPERS))

    while True:
        before = sum(len(f.tainted)+len(f.snapshots) for f in funcs.values())
        for fn in funcs.values(): inspect(fn, fn.body)
        if before == sum(len(f.tainted)+len(f.snapshots) for f in funcs.values()): break
    return findings

# Reviewed architecture boundaries. A new caller or instruction needs review by
# the architecture and VM maintainers whenever the transfer interface changes.
TRANSFER_FILES = {
    "stac": {"src/kernel/arch/x86_64/uaccess.S"},
    "clac": {"src/kernel/arch/x86_64/uaccess.S", "src/kernel/arch/x86_64/cpu.c"},
    "x86_copy_user_bytes": {"src/kernel/arch/x86_64/uaccess.S", "src/kernel/arch/x86_64/cpu.c"},
    "cpu_copy_user_bytes": {"include/kernel/arch/x86_64/cpu.h", "src/kernel/arch/x86_64/cpu.c",
                            "src/kernel/proc/proc.c"},
}


def check_boundaries(paths):
    names = re.compile(r"\b(?:" + "|".join(TRANSFER_FILES) + r")\b", re.I)
    for path in paths:
        source = re.sub(r"/\*.*?\*/|//[^\n]*", lambda m: "\n" * m[0].count("\n"),
                        path.read_text(), flags=re.S)
        relative = path.relative_to(ROOT).as_posix()
        for line, contents in enumerate(source.splitlines(), 1):
            for match in names.finditer(contents):
                if relative not in TRANSFER_FILES[match[0].lower()]:
                    yield f"{relative}:{line}: {match[0]} outside its reviewed transfer boundary"


def check_fixtures(clang):
    fixture = ROOT / "test/uaccess/flows.c"
    expected = {"forwarded", "nested", "raw_copy", "callback"}
    results = {name for _, name, _ in audit(fixture, clang)}
    if results != expected:
        raise RuntimeError(f"{fixture}: expected diagnostics in {sorted(expected)}, got {sorted(results)}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--clang", default="clang")
    parser.add_argument("files", nargs="*", type=Path)
    args = parser.parse_args()
    check_fixtures(args.clang)
    paths = args.files or [p for p in sorted((ROOT/"src/kernel").rglob("*.c"))
                           if re.search(r"syscall_frame_t|user_buffer_|proc_user_copy_|uaccess_",p.read_text())]
    count = 0
    for path in paths:
        for line, name, message in sorted(audit(path.resolve(), args.clang)):
            print(f"{path}:{line}: {name}: {message}")
            count += 1
    if not args.files:
        sources = (p for directory in ("src/kernel", "include/kernel")
                   for p in (ROOT / directory).rglob("*") if p.suffix in {".c", ".h", ".S", ".s", ".asm"})
        for message in check_boundaries(sources):
            print(message)
            count += 1
    print(f"uaccess: {len(paths)} translation units, {count} unchecked accesses")
    return bool(count)

if __name__ == "__main__":
    sys.exit(main())
