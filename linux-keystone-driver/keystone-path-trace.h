/* SPDX-License-Identifier: Dual BSD/GPL */
#ifndef KEYSTONE_PATH_TRACE_H
#define KEYSTONE_PATH_TRACE_H
#include <linux/jump_label.h>
enum keystone_path_stage {
  PATH_READY_PUBLISH = 1, PATH_READY_ENQUEUE, PATH_READY_DEQUEUE,
  PATH_READY_ACK, PATH_READY_RESUME, PATH_MASTER_ENTER, PATH_MASTER_RETURN,
  PATH_READY_SM_RETURN
};
extern struct static_key_false keystone_path_enabled;
void keystone_path_emit(unsigned long stage, unsigned long group,
    unsigned long generation, unsigned long hart, unsigned long sequence,
    unsigned long value);
static inline void keystone_path_trace(unsigned long stage, unsigned long group,
    unsigned long generation, unsigned long hart, unsigned long sequence,
    unsigned long value)
{
  if (static_branch_unlikely(&keystone_path_enabled))
    keystone_path_emit(stage, group, generation, hart, sequence, value);
}
int keystone_path_init(void);
void keystone_path_exit(void);
#endif
