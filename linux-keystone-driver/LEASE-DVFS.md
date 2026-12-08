# Ondemand plus HSM leased-core load adaptation, v1 (2026-11-16)

## Scope and status

Implemented in the Keystone driver on 192.168.64.128 as user wuju. No root or
sudo is used. Linux governor source, SM/PMP authorization, CPU lease protocol,
benchmark frequency defaults, and boot configuration are unchanged. The
compiled module is separate from the previously deployed module/rootfs.

This is a shared-policy adaptation for the VisionFive2 HSM CPU lease path,
not a new governor, Linux task scheduler, or hard real-time controller. The
housekeeping CPU must stay online for the entire lease, as required by the
existing group execution design. All sampled CPUs must belong to its CPUFreq
related_cpus policy. Other frequency domains are rejected when enabled.

## Measurement and control

Each leased CPU already maintains cumulative lease and driver WFI time.
Enabling adaptation automatically enables this accounting on every new HSM
lease, independently of lease_wait_accounting. Snapshots include open lease
and WFI intervals and use the existing per-CPU seqcounts. No seqcount writer
is left open across WFI.

The default 20 ms housekeeping work item calculates, for each CPU:

    busy = 100 * (delta_lease_ns - delta_driver_WFI_ns) / delta_lease_ns

Use the maximum CPU busy percentage in the shared policy, not the average.
An unused leased core waiting in WFI therefore does not dilute a busy core.
Counter discontinuities and new lease entries establish a fresh baseline.

Busy >= 80% requests the current policy maximum. Intermediate loads request
a nearest supported OPP based on the hardware minimum and current maximum;
0% requests removal of this layer's floor. Higher targets apply immediately
on the next sample; lower targets require five consecutive lower samples
(nominally 100 ms). Thermal/policy cap reductions bypass this delay.

Only an independent FREQ_QOS_MIN request is changed. Ondemand continues to
handle online Linux CPU load and may choose a higher frequency. Existing
user minimums, maximums and thermal constraints remain managed by CPUFreq.
The layer does not write clock/voltage registers, scaling_governor,
scaling_min_freq or scaling_max_freq. A governor other than ondemand releases
the floor on the next sample (work and accounting remain enabled).

The sampler starts only after a successful lease commit. Failed acquisition,
successful release initiation and driver teardown cancel delayed work, remove
the QoS request and drop the policy reference. No work takes the group mutex,
so synchronous cancellation while holding that mutex cannot deadlock on it.
There is no periodic adapter work outside an acquired lease.

## Enabling and observing on the board

The feature defaults OFF so existing performance baselines do not change.
Module parameters are selected at module load, not modified during a lease.
Stop workloads and cleanly release all leases before replacing/reloading a
driver; do not force unload an in-use module. Board deployment and module
loading require the board's normal authorized administration procedure.

Add these arguments to the board's existing driver load command, preserving
its other parameters:

    lease_cpufreq=1 lease_cpufreq_sample_ms=20
    lease_cpufreq_up_threshold=80 lease_cpufreq_down_samples=5

Use lease_cpufreq=0 (or omit it) for the original path. Limits are 10..1000 ms,
1..100 percent and 1..100 lower samples; invalid settings reject acquisition.
Use ondemand with the intended full scaling_min_freq/scaling_max_freq range.
The outer energy test must select --cpu-freq ondemand. A benchmark that locks
min=max at 1.5 GHz remains locked; this adapter does not undo that choice.

Read on the board (module name normally keystone_driver):

    cat /sys/module/keystone_driver/parameters/lease_cpufreq
    cat /sys/module/keystone_driver/parameters/lease_cpufreq_stats
    cat /sys/module/keystone_driver/parameters/lease_wait_stats
    cat /sys/devices/system/cpu/cpufreq/policy0/scaling_governor
    cat /sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq
    cat /sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq
    cat /sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq

lease_cpufreq_stats is CSV: schema,group,enabled,running,housekeeping,ondemand,
active_cpus,busy_pct,floor_khz,samples,changes,last_error. It reports the most
recent sample and this adapter's requested floor, NOT measured CPU frequency.
active_cpus counts leased CPUs, not busy CPUs. Counters restart per lease.
The lease_wait_stats CSV schema is unchanged; enabled now also reflects the
adapter's accounting requirement. For fair accounting-overhead comparisons,
set lease_wait_accounting=1 in both enabled and disabled tests.

## Reproducible verification

Run as wuju on the build host:

    sh /home/yx/Desktop/mirrors/VisionFive2_devl/keystone-driver/tests/check-lease-dvfs.sh

The script uses the same Buildroot initramfs GCC 12.2 toolchain as the kernel.
The rootfs toolchain is not interchangeable: its GCC plugin version differs.
Tests compile with -Wall -Wextra -Werror and undefined-behavior sanitization.
One suite tests residency deltas and hysteresis. The other includes the actual
adapter C file with mocked Linux APIs and tests default-off, failed policy/QoS
acquisition, reference cleanup, shared-policy peak load, QoS update failure,
governor changes, caps, all-inactive release and repeated stop/reacquire.
Mocks do not validate actual Linux concurrency, hotplug or hardware frequency.

The RISC-V module build uses W=1 and kernel MODPOST. Existing warnings in
keystone-ioctl.c are outside this change; the new adapter/group changes build
without warnings. Output, logs and hashes are under:

    /home/yx/Desktop/mirrors/VisionFive2_devl/work/keystone-lease-dvfs-v1/

Original modified files are backed up under:

    /home/yx/Desktop/mirrors/VisionFive2_devl/.codex-backups/lease-dvfs-20261116/original/

## Required board validation and limits

No new module has been loaded and no board power/performance claim is made.
Before data collection check compute-only, all-WFI, bursty I/O, governor
switching, policy cap changes, normal release and repeated lease sessions.
After release, running and floor_khz must be zero and effective minimum must
return to other outstanding policy constraints. Check dmesg for warnings.
Do not deliberately overheat the board to test thermal behavior.

Compare original ondemand, adapted ondemand and fixed-maximum runs with the
same workloads, accounting settings, cache preparation and no USB peripheral.
Record actual frequency, adapter stats, lease_wait_stats, time, power and
energy. The sampler's own overhead and delayed-work jitter require measurement.

Non-WFI residency includes enclave execution, SM execution, transitions and
active polling. It is NOT pure useful-compute utilization; WFI wholly inside
SM/runtime is not counted by driver WFI instrumentation. A spinning core can
still be classified busy. This version cannot guarantee a lower power draw
when one fewer core is used, especially with a shared frequency domain and
substantial board baseline power. Frequency changes and aggregate activity
statistics are also not a defense against timing/power side channels.
