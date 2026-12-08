#ifndef SIGN_DIAGNOSTICS_H
#define SIGN_DIAGNOSTICS_H
#include "diagnostics-protocol.h"
#include <stddef.h>
#ifdef SIGN_TEST_PLATFORM
#define SIGN_DIAG_LOCAL _Thread_local
#else
#define SIGN_DIAG_LOCAL
#endif
static SIGN_DIAG_LOCAL struct sign_diag_config sd_config;
static SIGN_DIAG_LOCAL struct sign_diag_header sd_header;
static SIGN_DIAG_LOCAL struct sign_diag_record *sd_records;
static int sign_diag_init(void) {
  sd_header=(struct sign_diag_header){0};
  sd_records=NULL;
  if (copy_from_shared(&sd_config,SIGN_DIAG_CONFIG_OFFSET,sizeof(sd_config))) return -1;
  if (!sd_config.every) return 0;
  if (sd_config.magic!=SIGN_DIAG_MAGIC || sd_config.every>100000 ||
      !sd_config.requests || sd_config.requests>100000) return -1;
  sd_header=(struct sign_diag_header){SIGN_DIAG_MAGIC,sd_config.every,0,0,0};
  return 0;
}
static uint64_t sign_diag_now(void) { return sd_config.every ? group_pmp_rdtime() : 0; }
static int sign_diag_selected(uint64_t id) {
  return sd_config.every && id && id<=sd_config.requests && (id-1)%sd_config.every==0;
}
static void sign_diag_record(uint64_t stage,uint64_t id,uint64_t batch,uint64_t tick) {
  if (!sign_diag_selected(id)) return;
  if (!sd_records || sd_header.count>=SIGN_DIAG_CAPACITY) { ++sd_header.dropped; return; }
  sd_records[sd_header.count++]=(struct sign_diag_record){tick ? tick : group_pmp_rdtime(),stage,id,batch};
}
static int sign_diag_finish(void) {
  int error;
  if (!sd_config.every) return 0;
  error=copy_to_shared_utm(SIGN_DIAG_OUTPUT_OFFSET+sizeof(sd_header),sd_records,
                         sd_header.count*sizeof(sd_records[0]));
  if (error) return -1;
  sd_header.finished=1;
  return copy_to_shared_utm(SIGN_DIAG_OUTPUT_OFFSET,&sd_header,sizeof(sd_header));
}
/* Eyrie maps a 128 KiB private user stack, not a heap beyond the ELF's _end.
 * Keep this 64 KB frame alive through the whole run and deferred export. The
 * noinline boundary avoids reserving it when diagnostics are disabled. */
static __attribute__((noinline)) int sign_diag_run_enabled(int (*run)(void)) {
  struct sign_diag_record records[SIGN_DIAG_CAPACITY];
  int result;
  sd_records=records;
  if (copy_to_shared_utm(SIGN_DIAG_OUTPUT_OFFSET,&sd_header,sizeof(sd_header))) {
    sd_records=NULL;
    return 18;
  }
  result=run();
  sd_records=NULL;
  return result;
}
static int sign_diag_run(int (*run)(void)) {
  if (sign_diag_init()) return 18;
  return sd_config.every ? sign_diag_run_enabled(run) : run();
}
#endif
