#ifndef SIGN_RESERVE_H
#define SIGN_RESERVE_H
#include "protocol.h"
typedef char sign_reserve_fits[sizeof(struct sign_reserve_payload)<=KEYSTONE_RESERVE_BYTES?1:-1];
static inline int sign_reserve_call(struct keystone_reserve_io *io) {
  KEYSTONE_ABI_INIT(io, KEYSTONE_YXSTM_ABI_FEATURES);
#ifdef SIGN_TEST_PLATFORM
  extern int sign_test_reserve(struct keystone_reserve_io *);
  return sign_test_reserve(io);
#else
  return SYSCALL_2(RUNTIME_SYSCALL_YXSTM_SLOT_COMMAND,io,sizeof(*io));
#endif
}
#endif
