// SPDX-License-Identifier: Dual BSD/GPL
#include <linux/module.h>
#include <linux/build_bug.h>
#include <linux/mm.h>
#include <linux/percpu.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/seqlock.h>
#include <linux/timekeeping.h>
#include "keystone-lease-idle.h"

/* No writes, allocation, locks shared with HOST, or printk while parked. */
#define IDLE_EVENTS 1024
struct idle_event {
  u64 id, begin, end, run_end, work_end;
  unsigned int state, source, outcome;
};
struct idle_cpu {
  seqcount_t seq;
  atomic_t signals;
  u64 since, epoch, wait_begin, next_id, pending_id;
  u64 ns[LEASE_STATE_COUNT], waits[LEASE_STATE_COUNT];
  u64 wait_ns[LEASE_STATE_COUNT], max_wait_ns[LEASE_STATE_COUNT];
  u64 entered_calls, no_entry_calls, unknown_calls;
  unsigned int state, wait_state;
  struct idle_event *events;
};
static DEFINE_PER_CPU(struct idle_cpu, idle_cpus);
static bool lease_idle_manage;
module_param(lease_idle_manage, bool, 0444);
MODULE_PARM_DESC(lease_idle_manage,
    "Opt-in leased CPU wait/wake state accounting; no forced frequency or deep sleep");
static struct proc_dir_entry *stats_entry, *events_entry;
static const char * const state_names[] = {
  "off", "control", "run_sm", "host_ack", "io_or_ocall_service",
  "no_runnable", "lease_exit"
};

bool keystone_idle_enabled(void) { return lease_idle_manage; }

void keystone_idle_state(enum lease_idle_state state)
{
  struct idle_cpu *s;
  u64 now;

  if (!lease_idle_manage)
    return;
  s = this_cpu_ptr(&idle_cpus);
  now = ktime_get_raw_ns();
  write_seqcount_begin(&s->seq);
  if (s->since && s->state != LEASE_OFF)
    s->ns[s->state] += now - s->since;
  s->state = state;
  s->since = now;
  if (state == LEASE_OFF)
    s->pending_id = 0;
  write_seqcount_end(&s->seq);
}

void keystone_idle_wait_begin(enum lease_idle_state state)
{
  struct idle_cpu *s;

  if (!lease_idle_manage)
    return;
  keystone_idle_state(state);
  s = this_cpu_ptr(&idle_cpus);
  write_seqcount_begin(&s->seq);
  s->wait_state = state;
  s->pending_id = 0;
  s->wait_begin = ktime_get_raw_ns();
  write_seqcount_end(&s->seq);
}

void keystone_idle_wait_end(unsigned int sources)
{
  struct idle_cpu *s;
  struct idle_event *e;
  u64 now, duration;

  if (!lease_idle_manage)
    return;
  s = this_cpu_ptr(&idle_cpus);
  now = ktime_get_raw_ns();
  write_seqcount_begin(&s->seq);
  duration = now - s->wait_begin;
  s->waits[s->wait_state]++;
  s->wait_ns[s->wait_state] += duration;
  s->max_wait_ns[s->wait_state] = max(s->max_wait_ns[s->wait_state], duration);
  e = &s->events[s->next_id % IDLE_EVENTS];
  e->id = ++s->next_id;
  e->begin = s->wait_begin;
  e->end = now;
  e->run_end = 0;
  e->work_end = 0;
  e->state = s->wait_state;
  e->source = sources ? sources : LEASE_WAKE_UNKNOWN;
  e->outcome = LEASE_RUN_UNKNOWN;
  s->pending_id = e->id;
  s->wait_begin = 0;
  write_seqcount_end(&s->seq);
  keystone_idle_state(LEASE_CONTROL);
}

void keystone_idle_run_end(enum lease_run_outcome outcome)
{
  struct idle_cpu *s;

  if (!lease_idle_manage)
    return;
  s = this_cpu_ptr(&idle_cpus);
  write_seqcount_begin(&s->seq);
  if (outcome == LEASE_RUN_ENTERED)
    s->entered_calls++;
  else if (outcome == LEASE_RUN_NO_ENTRY)
    s->no_entry_calls++;
  else
    s->unknown_calls++;
  if (s->pending_id) {
    struct idle_event *e = &s->events[(s->pending_id - 1) % IDLE_EVENTS];

    if (e->id == s->pending_id) {
      if (!e->run_end) {
        e->outcome = outcome;
        e->run_end = ktime_get_raw_ns();
      }
      if (outcome == LEASE_RUN_ENTERED)
        e->work_end = ktime_get_raw_ns();
    }
    if (outcome == LEASE_RUN_ENTERED)
      s->pending_id = 0;
  }
  write_seqcount_end(&s->seq);
  keystone_idle_state(LEASE_CONTROL);
}

void keystone_idle_signal(unsigned int cpu, unsigned int source)
{
  if (lease_idle_manage)
    atomic_or(source, &per_cpu(idle_cpus, cpu).signals);
}

unsigned int keystone_idle_take_signals(void)
{
  if (!lease_idle_manage)
    return 0;
  return atomic_xchg(&this_cpu_ptr(&idle_cpus)->signals, 0);
}

static int idle_stats_show(struct seq_file *m, void *unused)
{
  unsigned int cpu, state;

  seq_puts(m, "schema,epoch,cpu,snapshot_raw_ns,enabled,current_state,state,state_ns,waits,wait_ns,max_wait_ns,entered_calls,no_entry_calls,unknown_calls,event_total,retained_first\n");
  for_each_possible_cpu(cpu) {
    struct idle_cpu *s = &per_cpu(idle_cpus, cpu);

    for (state = 0; state < LEASE_STATE_COUNT; state++) {
      u64 now, ns, since, waits, wait_ns, maximum, entered, no_entry, unknown, total;
      unsigned int seq, current_state;

      do {
        seq = read_seqcount_begin(&s->seq);
        now = ktime_get_raw_ns();
        current_state = s->state;
        since = s->since;
        ns = s->ns[state];
        waits = s->waits[state];
        wait_ns = s->wait_ns[state];
        maximum = s->max_wait_ns[state];
        entered = s->entered_calls;
        no_entry = s->no_entry_calls;
        unknown = s->unknown_calls;
        total = s->next_id;
      } while (read_seqcount_retry(&s->seq, seq));
      if (current_state == state && current_state != LEASE_OFF && since)
        ns += now - since;
      seq_printf(m, "1,%llu,%u,%llu,%u,%s,%s,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
          s->epoch, cpu, now, lease_idle_manage, state_names[current_state], state_names[state],
          ns, waits, wait_ns, maximum, entered, no_entry, unknown, total,
          total > IDLE_EVENTS ? total-IDLE_EVENTS+1 : 1);
    }
  }
  return 0;
}

static int idle_events_show(struct seq_file *m, void *unused)
{
  unsigned int cpu;

  seq_puts(m, "schema,epoch,cpu,id,begin_raw_ns,end_raw_ns,duration_ns,state,wake_sources,first_run_end_raw_ns,first_run_outcome,work_observed_raw_ns\n");
  for_each_possible_cpu(cpu) {
    struct idle_cpu *s = &per_cpu(idle_cpus, cpu);
    u64 last = READ_ONCE(s->next_id), id;

    for (id = last > IDLE_EVENTS ? last-IDLE_EVENTS+1 : 1; id <= last; id++) {
      struct idle_event e;
      unsigned int seq;

      do {
        seq = read_seqcount_begin(&s->seq);
        e = s->events[(id-1) % IDLE_EVENTS];
      } while (read_seqcount_retry(&s->seq, seq));
      if (e.id != id)
        continue; /* Reader detects gaps using monotonically increasing IDs. */
      seq_printf(m, "1,%llu,%u,%llu,%llu,%llu,%llu,%s,%u,%llu,%u,%llu\n",
          s->epoch, cpu, id, e.begin, e.end, e.end-e.begin,
          state_names[e.state], e.source, e.run_end, e.outcome, e.work_end);
    }
  }
  return 0;
}
DEFINE_PROC_SHOW_ATTRIBUTE(idle_stats);
DEFINE_PROC_SHOW_ATTRIBUTE(idle_events);

int keystone_idle_init(void)
{
  unsigned int cpu;
  u64 epoch = ktime_get_raw_ns();

  BUILD_BUG_ON(sizeof(struct idle_cpu) > 1024);
  for_each_possible_cpu(cpu) {
    struct idle_cpu *s = &per_cpu(idle_cpus, cpu);
    seqcount_init(&s->seq);
    atomic_set(&s->signals, 0);
    s->epoch = epoch;
  }
  if (!lease_idle_manage)
    return 0;
  /* Module percpu sections have a small allocation limit. Allocate the large
   * rings before publishing proc readers or starting any leased CPU writer. */
  for_each_possible_cpu(cpu) {
    struct idle_cpu *s = &per_cpu(idle_cpus, cpu);

    s->events = kvcalloc(IDLE_EVENTS, sizeof(*s->events), GFP_KERNEL);
    if (!s->events) {
      keystone_idle_exit();
      return -ENOMEM;
    }
  }
  stats_entry = proc_create("keystone_lease_idle_stats", 0444, NULL, &idle_stats_proc_ops);
  events_entry = proc_create("keystone_lease_idle_events", 0444, NULL, &idle_events_proc_ops);
  if (!stats_entry || !events_entry) {
    keystone_idle_exit();
    return -ENOMEM;
  }
  return 0;
}

void keystone_idle_exit(void)
{
  unsigned int cpu;

  /* Leases are released by the caller; drain proc readers before freeing. */
  proc_remove(events_entry);
  proc_remove(stats_entry);
  events_entry = stats_entry = NULL;
  for_each_possible_cpu(cpu) {
    struct idle_cpu *s = &per_cpu(idle_cpus, cpu);

    kvfree(s->events);
    s->events = NULL;
  }
}
