#ifndef MENIOS_INCLUDE_MENIOS_SYSCALL_H
#define MENIOS_INCLUDE_MENIOS_SYSCALL_H

#ifdef __cplusplus
extern "C" {
#endif

// System call numbers shared between kernel and userland.
#define SYS_READ        0
#define SYS_WRITE       1
#define SYS_OPEN        2
#define SYS_CLOSE       3
#define SYS_LSEEK       8
#define SYS_MMAP        9
#define SYS_MUNMAP     11
#define SYS_PIPE       22
#define SYS_YIELD      24
#define SYS_SLEEP      35
#define SYS_GETPID     39
#define SYS_DUP        32
#define SYS_DUP2       33
#define SYS_FORK       57
#define SYS_EXECVE     59
#define SYS_EXIT       60
#define SYS_WAITPID    61
#define SYS_LISTDIR    62
#define SYS_STDIN_POLL 63
#define SYS_PROC_KILL  64
#define SYS_PROC_LIST  65
#define SYS_KILL       66
#define SYS_SIGACTION  67
#define SYS_SIGPROCMASK 68
#define SYS_GETSOCKOPT 69
#define SYS_FCNTL      72
#define SYS_IOCTL      73
#define SYS_SHMGET     74
#define SYS_SHMAT      75
#define SYS_SHMDT      76
#define SYS_SHMCTL     77
#define SYS_CHDIR      78
#define SYS_GETCWD     79
#define SYS_GETPAGESIZE 80
#define SYS_TIME        81
#define SYS_GETTIMEOFDAY 82
#define SYS_NANOSLEEP   83
#define SYS_CLOCK_GETTIME 84
#define SYS_CLOCK_SETTIME 85
#define SYS_CLOCK_GETRES  86
#define SYS_SETITIMER     87
#define SYS_GETITIMER     88
#define SYS_ALARM         89
#define SYS_SIGRETURN     90
#define SYS_INPUT_EVENT   91
#define SYS_UNLINK        92
#define SYS_MKDIR         93
#define SYS_RMDIR         94
#define SYS_RENAME        95
#define SYS_SIGPENDING    96
#define SYS_SIGWAITINFO   97
#define SYS_SIGSUSPEND    98
#define SYS_STAT           99
#define SYS_FSTAT         100
#define SYS_LSTAT         101
#define SYS_CHMOD         102
#define SYS_FCHMOD        103
#define SYS_UTIME         104
#define SYS_SHUTDOWN      105
#define SYS_MKNOD         106
#define SYS_SOCKET          107
#define SYS_BIND            108
#define SYS_CONNECT         109
#define SYS_LISTEN          110
#define SYS_ACCEPT          111
#define SYS_SOCKET_SHUTDOWN 112
#define SYS_GETSOCKNAME     113
#define SYS_GETPEERNAME     114
#define SYS_SETSOCKOPT      115
#define SYS_SENDTO          116
#define SYS_RECVFROM        117
#define SYS_SENDMSG         118
#define SYS_RECVMSG         119
#define SYS_POLL            120
#define SYS_THREAD_CREATE 121
#define SYS_THREAD_EXIT 122
#define SYS_THREAD_JOIN 123
#define SYS_THREAD_DETACH 124
#define SYS_THREAD_SELF 125
#define SYS_THREAD_CONTEXT 126
#define SYS_THREAD_SET_CONTEXT 127
#define SYS_THREAD_KILL 128
#define SYS_THREAD_CANCEL 129
#define SYS_THREAD_CANCELSTATE 130
#define SYS_THREAD_CANCELTYPE 131
#define SYS_THREAD_TESTCANCEL 132
#define SYS_FUTEX 133
#define SYS_THREAD_SETNAME 134
#define SYS_THREAD_GETNAME 135
#define SYS_THREAD_LIST 136
#define SYS_THREAD_TRACE 137
#define SYS_THREAD_LOCK_SAMPLES 138
#define SYS_PPOLL 139
#define SYS_PSELECT 140
#define SYS_SELECT 141
#define SYS_EPOLL_CREATE1 142
#define SYS_EPOLL_CTL 143
#define SYS_EPOLL_WAIT 144
#define SYS_GETRANDOM 145
#define SYS_MOUNT 146
#define SYS_UMOUNT 147
#define SYS_SYMLINK 148
#define SYS_READLINK 149
#define SYS_LINK 150
#define SYS_CHOWN 151
#define SYS_FSYNC 152
#define SYS_TRUNCATE 153
#define SYS_FTRUNCATE 154
#define SYS_SHM_OPEN 155
#define SYS_MAP_IMAGE 157
#define SYS_SHM_UNLINK 156
#define SYS_MPROTECT 10

#ifdef __cplusplus
}
#endif

#endif
