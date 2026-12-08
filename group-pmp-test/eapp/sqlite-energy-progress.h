#ifndef KEYSTONE_SQLITE_ENERGY_PROGRESS_H
#define KEYSTONE_SQLITE_ENERGY_PROGRESS_H
#include "group-pmp-sqlite-vfs-shared.h"
#define SQLITE_ENERGY_MARKER "keystone-sqlite-energy-r6-adapter-v1"
#define SQLITE_ENERGY_FLAG UINT64_C(128)
#define SQLITE_ENERGY_MAGIC UINT64_C(0x53514c454e455231)
#define SQLITE_ENERGY_OFFSET (GROUP_PMP_SQLITE_VFS_UTM_BYTES - UINT64_C(64))
/* One writer per Worker. These advisory counters never authorize a request.
 * The tail is directly mapped, beyond both rings' descriptors/completions. */
struct sqlite_energy_progress {
  uint64_t magic, worker, total_bytes, admitted_bytes, completed_bytes;
  uint64_t reserved[3];
};
typedef char sqlite_energy_layout_check[(sizeof(struct sqlite_energy_progress)==64 &&
    SQLITE_ENERGY_OFFSET % 64 == 0 &&
    GROUP_PMP_SQLITE_VFS_RING_COMPLETION_OFFSET_FOR_SLOT(1) +
      GROUP_PMP_SQLITE_VFS_BATCH_MAX * sizeof(struct group_pmp_sqlite_vfs_status)
        <= SQLITE_ENERGY_OFFSET) ? 1 : -1];
#endif
