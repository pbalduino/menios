# Directory listings

`ls /home/hello.s` prints the file operand and exits successfully. Relative operands resolve against the process's current directory. A missing path produces a diagnostic and exit status 1.

`ls` and `ls DIR` sort entries by bare name in C/POSIX byte order: uppercase
letters precede lowercase letters. A displayed directory suffix `/` does not
participate in sorting.

`ls -U` and `ls -U DIR` preserve the VFS enumeration order, including mount
points. That order depends on the filesystem; it is not necessarily creation
order. `--` ends options, allowing a directory name beginning with `-`.

`ls -l` includes octal permissions, numeric UID and GID, byte size and the modification time in the configured local timezone.

The command accepts one path. Directory listings have a 4 KiB limit. A listing that does not fit reports failure rather than partial output.

Validation: `make test-ls` checks directory ordering, regular files, symlinks, missing paths and write failures.
`scripts/qemu_shell_validation.py --listings-only` checks sorting and native
filesystem order in QEMU.
