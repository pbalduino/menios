#include <errno.h>
#include <pthread.h>

#define ATTR_LIFECYCLE(kind) \
  int pthread_##kind##attr_init(pthread_##kind##attr_t* attr) { \
    if(!attr) { return EINVAL; } \
    *attr = (pthread_##kind##attr_t){0}; \
    return 0; \
  } \
  int pthread_##kind##attr_destroy(pthread_##kind##attr_t* attr) { return attr ? 0 : EINVAL; }

#define ATTR_FIELD(kind, name, field, maximum) \
  int pthread_##kind##attr_set##name(pthread_##kind##attr_t* attr, int value) { \
    if(!attr || value < 0 || value > maximum) { return EINVAL; } \
    attr->field = value; \
    return 0; \
  } \
  int pthread_##kind##attr_get##name(const pthread_##kind##attr_t* attr, int* value) { \
    if(!attr || !value) { return EINVAL; } \
    *value = attr->field; \
    return 0; \
  }

ATTR_LIFECYCLE(mutex)
ATTR_LIFECYCLE(cond)
ATTR_LIFECYCLE(barrier)
ATTR_LIFECYCLE(rwlock)
ATTR_FIELD(mutex, pshared, pshared, PTHREAD_PROCESS_SHARED)
ATTR_FIELD(cond, pshared, pshared, PTHREAD_PROCESS_SHARED)
ATTR_FIELD(barrier, pshared, pshared, PTHREAD_PROCESS_SHARED)
ATTR_FIELD(rwlock, pshared, pshared, PTHREAD_PROCESS_SHARED)
ATTR_FIELD(mutex, type, type, PTHREAD_MUTEX_ERRORCHECK)
ATTR_FIELD(mutex, robust, robust, PTHREAD_MUTEX_ROBUST)
ATTR_FIELD(mutex, protocol, protocol, PTHREAD_PRIO_INHERIT)
ATTR_FIELD(rwlock, kind_np, kind, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP)
