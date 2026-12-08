// SPDX-License-Identifier: Dual BSD/GPL
#include <linux/module.h>
#include <linux/percpu.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/timekeeping.h>
#include <linux/slab.h>
#include <linux/mm.h>
#include <linux/irqflags.h>
#include "keystone-path-trace.h"

#define PATH_CAPACITY 65536
struct path_record { u64 ns, stage, group, generation, hart, sequence, value; };
struct path_cpu { struct path_record *records; unsigned int count; u64 dropped; };
static DEFINE_PER_CPU(struct path_cpu, path_cpus);
static struct proc_dir_entry *path_entry;
DEFINE_STATIC_KEY_FALSE(keystone_path_enabled);
static bool lease_path_trace;
module_param(lease_path_trace, bool, 0444);
MODULE_PARM_DESC(lease_path_trace, "Diagnostic only: bounded READY/ACK timeline; default off");

void keystone_path_emit(unsigned long stage, unsigned long group,
    unsigned long generation, unsigned long hart, unsigned long sequence,
    unsigned long value)
{
  struct path_cpu *p;
  unsigned long flags;
  unsigned int i;

  /* Single local writer, no cross-hart lock, allocation, I/O or overwrite. */
  local_irq_save(flags);
  p = this_cpu_ptr(&path_cpus);
  i = p->count;
  if (p->records && i < PATH_CAPACITY) {
    p->records[i] = (struct path_record){ktime_get_raw_ns(), stage, group,
                                       generation, hart, sequence, value};
    smp_store_release(&p->count, i + 1);
  } else {
    p->dropped++;
  }
  local_irq_restore(flags);
}

static int path_show(struct seq_file *m, void *unused)
{
  unsigned int cpu, i;

  seq_puts(m, "schema,cpu,index,raw_ns,stage,group,generation,hart,sequence,value,dropped\n");
  for_each_possible_cpu(cpu) {
    struct path_cpu *p = &per_cpu(path_cpus, cpu);
    unsigned int count = smp_load_acquire(&p->count);
    u64 dropped = READ_ONCE(p->dropped);

    seq_printf(m, "1,%u,0,0,0,0,0,0,0,%u,%llu\n", cpu, count, dropped);
    for (i = 0; i < count; ++i) {
      const struct path_record *r = &p->records[i];
      seq_printf(m, "1,%u,%u,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
          cpu, i + 1, r->ns, r->stage, r->group, r->generation, r->hart,
          r->sequence, r->value, dropped);
    }
  }
  return 0;
}
DEFINE_PROC_SHOW_ATTRIBUTE(path);

int keystone_path_init(void)
{
  unsigned int cpu;

  if (!lease_path_trace)
    return 0;
  for_each_possible_cpu(cpu) {
    struct path_cpu *p = &per_cpu(path_cpus, cpu);
    p->records = kvcalloc(PATH_CAPACITY, sizeof(*p->records), GFP_KERNEL);
    if (!p->records)
      goto fail;
  }
  path_entry = proc_create("keystone_path_trace", 0400, NULL, &path_proc_ops);
  if (path_entry) {
    static_branch_enable(&keystone_path_enabled);
    return 0;
  }
fail:
  keystone_path_exit();
  return -ENOMEM;
}

void keystone_path_exit(void)
{
  unsigned int cpu;

  if (static_branch_unlikely(&keystone_path_enabled))
    static_branch_disable(&keystone_path_enabled);
  proc_remove(path_entry);
  path_entry = NULL;
  for_each_possible_cpu(cpu) {
    kvfree(per_cpu(path_cpus, cpu).records);
    per_cpu(path_cpus, cpu).records = NULL;
  }
}
