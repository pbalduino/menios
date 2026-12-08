# Directory listings

`ls` and `ls DIR` sort entries by bare name in C/POSIX byte order: uppercase
letters precede lowercase letters. A displayed directory suffix `/` does not
participate in sorting.

`ls -U` and `ls -U DIR` preserve the VFS enumeration order, including mount
points. That order depends on the filesystem; it is not necessarily creation
order. `--` ends options, allowing a directory name beginning with `-`.

The command accepts one directory and retains the existing 4 KiB listing
limit. A listing that does not fit reports failure rather than partial output.

Validation: `make test-ls` checks controlled enumeration, suffixes, relative
paths, empty directories, interrupted/short writes and write failure.
`scripts/qemu_shell_validation.py --listings-only` checks sorting and native
filesystem order in QEMU.
