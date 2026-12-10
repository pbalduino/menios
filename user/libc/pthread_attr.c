#include <errno.h>
#include <pthread.h>
#include <stdint.h>

int pthread_attr_init(pthread_attr_t* attr) {
  if(!attr) { return EINVAL; }
  attr->stack_size = 1024 * 1024;
  attr->detach_state = PTHREAD_CREATE_JOINABLE;
  return 0;
}

int pthread_attr_destroy(pthread_attr_t* attr) {
  if(!attr) { return EINVAL; }
  attr->stack_size = 0;
  return 0;
}

int pthread_attr_getdetachstate(const pthread_attr_t* attr, int* state) {
  if(!attr || !attr->stack_size || !state) { return EINVAL; }
  *state = attr->detach_state;
  return 0;
}

int pthread_attr_setdetachstate(pthread_attr_t* attr, int state) {
  if(!attr || !attr->stack_size ||
     (state != PTHREAD_CREATE_JOINABLE && state != PTHREAD_CREATE_DETACHED)) {
    return EINVAL;
  }
  attr->detach_state = state;
  return 0;
}

int pthread_attr_getstacksize(const pthread_attr_t* attr, size_t* size) {
  if(!attr || !attr->stack_size || !size) { return EINVAL; }
  *size = attr->stack_size;
  return 0;
}

int pthread_attr_setstacksize(pthread_attr_t* attr, size_t size) {
  if(!attr || !attr->stack_size || size < PTHREAD_STACK_MIN || size > INTPTR_MAX) {
    return EINVAL;
  }
  attr->stack_size = size;
  return 0;
}
