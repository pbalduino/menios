#ifndef MENIOS_FUTEX_H
#define MENIOS_FUTEX_H

/* Operations on aligned 32-bit words. WAIT takes a relative timeout in us. */
#define MENIOS_FUTEX_WAIT 0
#define MENIOS_FUTEX_WAKE 1
#define MENIOS_FUTEX_REQUEUE 3
#define MENIOS_FUTEX_CMP_REQUEUE 4
#define MENIOS_FUTEX_WAIT_CANCEL 8
#define MENIOS_FUTEX_PRIVATE 128
#define MENIOS_FUTEX_FOREVER (~0ull)

/* Lock operations track the owning task across exit and exec. */
#define MENIOS_FUTEX_TRY_ACQUIRE 5
#define MENIOS_FUTEX_RELEASE 6
#define MENIOS_FUTEX_WAIT_OWNER 7
#define MENIOS_FUTEX_ROBUST 1
#define MENIOS_FUTEX_INHERIT 2
#define MENIOS_FUTEX_OWNER_DIED (~0u)
#define MENIOS_FUTEX_UNRECOVERABLE (~1u)
#endif
