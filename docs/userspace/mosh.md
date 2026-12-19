# mosh — meniOS shell

`mosh` is the meniOS command shell, installed as `/bin/mosh` and started by
init for interactive use. It provides line editing, history, completion,
job control and a small scripting language.

The examples below run inside meniOS unless marked as host commands.

## Commands and directories

```sh
help
pwd
cd /home
ls
moe /home/test.mosh
```

`help` lists built-ins. `cd` changes the current directory and updates `PWD`;
`pwd` prints it. Commands containing `/` use an explicit path. Other commands
are searched in `PATH`, with `/bin` as the fallback when `PATH` is missing or
empty. See the [ls guide](ls.md) for directory listings and the
[moe guide](moe.md) for editing files.

`time COMMAND` measures a command's duration. `exit` leaves the shell with
the previous command's status; `exit N` supplies a status from 0 to 255.

## Line editing and completion

| Key | Action |
| --- | --- |
| Left / Right | Move within the input line |
| Home / Ctrl+A | Move to the beginning of the line |
| End / Ctrl+E | Move to the end of the line |
| Backspace / Delete | Delete before / at the cursor |
| Up / Down | Browse command history |
| Ctrl+R | Search history backwards |
| Tab | Complete a command or path; repeated Tab cycles candidates |
| Ctrl+L | Clear the screen and redraw the input line |
| Ctrl+C | Cancel input or interrupt the foreground job |
| Ctrl+Z | Stop the foreground job |

History retains up to 16 entries in memory for the current shell session.
At command position, completion searches `PATH`; arguments and explicit
paths use file completion. FAT32 may display executable names in uppercase.
Command completion matches ASCII prefixes without regard to case and keeps
the listed spelling. See [PATH completion](../architecture/shell_completion.md)
for candidate filtering and limits.

Foreground applications can handle keys themselves: for example, Ctrl+Z
means undo in moe.

## Variables and exit status

```sh
set greeting=hello
echo $greeting
export DEMO=menios
env
unset DEMO
false
echo $?
```

`set NAME=VALUE` assigns a shell variable. `export NAME=VALUE` also makes it
available to child processes; `export NAME` exports an existing variable.
`unset NAME` removes it. With no arguments, `set` lists shell variables and
`export` lists the environment.

`$?` expands to the previous command's exit status: zero means success, and
a nonzero value indicates failure. In the example above, `echo $?` prints
`1`. Read it before running another command, which would replace the status.

## Redirection, pipelines and sequences

```sh
ls /bin > /home/bin.txt
cat < /home/bin.txt
/bin/echo saved >> /home/bin.txt
ls /missing 2> /home/error.txt
ls /missing > /home/output.txt 2>&1
cat /home/bin.txt | cat
true && echo success
false || echo failed
echo first; echo second
```

`>` creates or truncates a file; `>>` appends. `<` supplies standard input,
`2>` redirects standard error, and `2>&1` duplicates standard output onto
standard error. Pipes connect external commands. `&&` runs the next command
after success, `||` after failure, and `;` runs commands in sequence.

Redirection and pipelines are not implemented for parent-shell built-ins
such as `cd` or `pwd`. `echo` falls back to the external utility when it sees
redirection or a pipe; `/bin/echo` selects that utility explicitly.

Files under `/home` on the default ext2 root survive reboot of that disk.
`/tmp` is volatile, and `make build` creates a fresh disk image.

## Background and stopped jobs

A trailing `&` starts an external command in the background. The shell
prints its job number and process ID. `jobs` lists tracked jobs; these job
numbers are distinct from the PIDs shown by `ps`.

After stopping a foreground command with Ctrl+Z, use `bg %1` to resume job 1
in the background or `fg %1` to resume it in the foreground. Substitute the
number reported by `jobs`; the `%` prefix is optional. `fg` without an
argument prefers the most recent stopped job. Ctrl+C interrupts a foreground
job and returns control to the shell.

For network configuration and DHCP service management, use the
[network commands](network.md). The default boot configuration already
starts DHCP through init; another background DHCP process is unnecessary.

## Scripts and startup

Create a script with `moe /home/test.mosh`, save it, then run:

```sh
mosh /home/test.mosh
```

Scripts use one command or compound expression per line. Blank lines and
lines beginning with `#` after whitespace are ignored. The final line need
not end with a newline. A script returns the last command's status unless
it uses `exit`. `mosh -c true` executes a single command argument and exits.
Neither script mode nor `-c` loads the interactive startup file.

Mosh has its own brace-based control syntax. For example, a script can contain:

```text
set items=[alpha, beta]
for item in $items { echo $item }
if true { echo ready } else { echo failed }
function greet() { echo Hello $1; }
greet world
```

`while CONDITION { COMMANDS }` repeats while the condition succeeds. Keep
each complete construct on one line. Functions accept positional arguments
`$1` through `$9`.

Before showing its first interactive prompt, Mosh runs `$HOME/.moshrc` if
present. If `HOME` is absent, empty, invalid or resolves to `/`, it uses
`/home/.moshrc`. Use this file for shell preferences such as exported
variables. Persistent network policy belongs in `/etc/network.conf` and
is applied by init, independently of interactive shells.

## Limits and validation

Mosh is not a POSIX-compatible shell. Do not assume Bash quoting, globbing,
command substitution or multiline control syntax. Interactive input has a
256-byte buffer, including the terminator, and pipelines support up to eight
segments. Prefer short commands and paths without spaces.

On the host, `make test` includes the Mosh execution, line-editing and pipeline
tests. After building a guest image, run the QEMU validation on the host:

```sh
python3 scripts/qemu_shell_validation.py --cpus 1
```

See [shell validation](../shell_validation.md) for the complete procedure and
interactive job-control checks.

## Mounted filesystems

Run `mount` or `cat /proc/mounts` to see the active volumes and options. The default image stores programs in `/bin` on ext2 and boot files in `/boot` on FAT32. The shell searches `/bin:/usr/bin:/usr/local/bin:/sbin:/usr/sbin:/usr/local/sbin`. Use `readlink /bin/sh` to see the relative target `mosh`.

`ln -s TARGET LINK` creates a symbolic link on ext2 or tmpfs. `ln TARGET LINK` creates a hard link on the same ext2 volume. A read-only mount rejects either operation.

To mount a spare ext2 volume read-only at an existing directory, run `mount -r -t ext2 /dev/sata1p2 /mnt`. Use `umount /mnt` after closing files and leaving the directory.

## Command aliases

Define a session-local shortcut with `alias ping='netctl ping'`. Running `ping 10.0.2.2 -c 4` forwards all additional arguments. Use `alias` to list definitions, `alias ping` to inspect one and `unalias ping` to remove it. Put definitions in `/home/.moshrc` for startup.

Mosh expands the command word at the beginning of each sequence and pipeline stage before resolving functions, built-ins or executable names. Explicit paths and ordinary arguments keep their spelling. Redirection and background markers belong on the invocation. A definition accepts command words separated by whitespace inside matching single or double quotes. Shell operators and embedded quotes are rejected in a value. Mosh stores up to 32 aliases, each with a 31-byte identifier and a 127-byte value. Expansion must fit the 255-byte command line. Cycles fail with status 1.

The default startup file invokes `motd`. Separate messages in `/etc/motd` with a line containing `---`. The command chooses one of the messages, reads up to 64 KiB, and skips output when `$HOME/.hushlogin` exists. Init gives Mosh a console stderr. Mosh writes debug traces on a separate close-on-exec serial descriptor, so `2>file` captures command errors.

The line editor moves and deletes by UTF-8 scalar and counts display columns when redrawing. See [international keyboard input](unicode.md).
