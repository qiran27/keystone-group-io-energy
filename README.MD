# Keystone Group I/O and Energy

基于 Keystone / RISC-V 的多飞地协作、异步 I/O 与共享 CPU 调频实验原型。仓库包含 Master/Worker 飞地应用、Host、Runtime、SDK、Linux 驱动和 Security Monitor（SM）的配套代码。

本文以**当前目录中的实现**为准，重点说明 Sync / Async 的调用路径、OCALL 返回语义和完成等待位置。签名请求与 SQLite I/O 使用不同的异步协议，不能把两者的 Sync / Async 理解为同一个开关，也不能把 `ACK` 一律理解为业务完成。

## 1. 目录

| 目录 | 内容 |
| --- | --- |
| [group-pmp-test](group-pmp-test/) | Host runner、Master/Worker 应用、签名服务、SQLite I/O 及部署脚本 |
| [sm](sm/) | 组成员、受保护共享区域、权限交接和飞地执行控制 |
| [linux-keystone-driver](linux-keystone-driver/) | Linux 侧设备接口、事件传递、租借核管理等 |
| [runtime](runtime/) | 飞地内 Runtime，应用系统调用与 SBI/OCALL 桥接 |
| [sdk](sdk/) | 飞地应用及 Host 的接口和公共 ABI |

默认实验拓扑为 Host 与 Master 共用 CPU0，Worker 分布在 CPU1–3 的三条 lane 上；一条 lane 可以包含多个 Worker，但同一时刻只能执行其中一个。下文中的“请求”“一波”“buffer 批次”分别按各业务协议定义，不等同于 CPU 时间片。

## 2. 先区分三种返回

1. **Host 处理函数返回**：Host 已执行完该次处理函数，可以继续服务其他事件。不一定已经恢复调用飞地。
2. **飞地侧 `ocall(...)` 返回**：调用飞地已被恢复，并取得该 OCALL 的返回数据。具体意味着准入、完成还是控制握手，由协议和恢复条件决定。
3. **业务请求完成**：签名结果已被汇聚并送达 Host，或所需 I/O、解密/认证及应用处理已经完成。不能只根据 `CALL_STATUS_OK` 或 `ack.status == 0` 判断。

共同的 OCALL 桥接为：

```text
Eapp ocall(...)
  -> SDK: RUNTIME_SYSCALL_OCALL
  -> Runtime: dispatch_edgecall_ocall(...)
  -> SBI: STOP_EDGE_CALL_HOST
  -> SM / driver 记录并通知 Host
  -> Host 处理 edge call
  -> 立即恢复，或挂接完成回调后再恢复
  -> Runtime 检查 edge-call 返回状态
  -> Eapp ocall(...) 返回
```

源码入口：[SDK `ocall`](sdk/src/app/syscall.c#L18)、[Runtime `dispatch_edgecall_ocall`](runtime/call/syscall.c#L97)、[Host `dispatch_and_resume_group_ocall`](group-pmp-test/host/group-pmp-test-runner.cpp#L2860)。

Host 分派器会调用 `incoming_call_dispatch`，随后检查是否有 `deferred_completion`。有则[挂接完成回调](group-pmp-test/host/group-pmp-test-runner.cpp#L2918)，没有才[直接请求恢复飞地](group-pmp-test/host/group-pmp-test-runner.cpp#L2973)。所以 **Host handler 返回不等于 enclave OCALL 已返回**。

## 3. 签名服务：Sync 与 Async

### 3.1 共同的数据路径

```text
Host 本地负载发生器
  -> Master 的 UTM 输入邮箱
  -> Master 复制为私有快照、校验并接收请求
  -> 受保护 TSR 主槽 / Async 预备槽
  -> Worker 在 EPM 内使用私钥签名
  -> TSR 结果
  -> Master 校验、关联并汇聚结果
  -> Master 的 UTM 输出邮箱
  -> Host 接收结果，增加 received
```

这是本地签名基准，不是外部网络请求直接进入 Worker。签名任务使用 TSR 交接，**不是由 Host 把每条请求写入各 Worker 的 Data UTM，也不是 Worker 逐请求 OCALL 到 Host 做签名**。

### 3.2 飞地 OCALL 与 Host 处理位置

| 环节 | Sync | Async | 源码位置 |
| --- | --- | --- | --- |
| Master 与 Host 交换邮箱 | 使用 `exchange()` 中的 `ocall(1, ...)` | 使用同一调用点 | [group-pmp-sign-master.c:103](group-pmp-test/eapp/group-pmp-sign-master.c#L103)，实际 OCALL 在 [107](group-pmp-test/eapp/group-pmp-sign-master.c#L107) |
| Host 业务处理 | 读取完成结果、控制下一波准入、写入输入邮箱 | 读取完成结果、按 credits 持续补入请求 | [`run_sign_service`](group-pmp-test/host/sign-service.hpp#L39)，[OCALL 事件循环](group-pmp-test/host/sign-service.hpp#L440) |
| Host edge-call ACK | `group_pmp_ocall_ack` | 同一函数 | [group-pmp-test-runner.cpp:1829](group-pmp-test/host/group-pmp-test-runner.cpp#L1829) |
| Host 恢复 Master | `dispatch_and_resume_group_ocall` | 同一调用点 | [sign-service.hpp:569](group-pmp-test/host/sign-service.hpp#L569) |
| Worker 执行实际签名 | **不使用 Host OCALL** | **不使用 Host OCALL**，包括预备槽任务 | [主槽签名](group-pmp-test/eapp/group-pmp-sign-worker.c#L88)、[预备槽签名](group-pmp-test/eapp/group-pmp-sign-worker.c#L34) |

`group_pmp_ocall_ack` 只校验控制 payload 并返回固定 ACK；签名的主要 Host 业务处理在 `run_sign_service` 中，不能把这个 ACK 函数本身当成签名处理函数。

### 3.3 每次签名 OCALL 返回代表什么

Master 的一次 `exchange()` 同时承载两个方向的数据：

1. OCALL **之前**，Master 把已有的完成结果、`accepted`、`completed` 和 `credits` 写入输出邮箱。
2. Host 接收其中的结果，按准入规则构造下一份输入邮箱，再执行 ACK 和恢复操作。
3. OCALL **返回之后**，Master 才把这份输入邮箱复制到 EPM，校验请求，并递增 `outgoing.accepted`。

依据：[输出发布与 OCALL](group-pmp-test/eapp/group-pmp-sign-master.c#L103)、[返回后的私有快照与准入](group-pmp-test/eapp/group-pmp-sign-master.c#L130)、[Host 写输入邮箱](group-pmp-test/host/sign-service.hpp#L559)。

因此，对本次 Host 新送入的请求而言：

- **OCALL 成功返回只表示这次邮箱交换/控制握手完成，尚不能表示 Master 已准入，更不能表示签名已完成。**
- Master 准入以返回后通过校验并增加 `accepted` 为准；后续交换才能把该计数通知 Host。
- Worker 签名结束后，Master 还要汇聚结果。Host 在[处理 `output.responses` 时](group-pmp-test/host/sign-service.hpp#L506)增加 `received`，这才是服务端到端的返回完成点。
- 同一次交换可以返回旧请求的完成结果，并带回新请求；这些状态必须按请求 ID 区分。

### 3.4 Sync：Host 在哪里等待整波请求完成

**实际整波屏障在 [`sign_admission_budget`](group-pmp-test/signing/admission.h#L33)，不是某个“同步签名 OCALL”内部：**

```c
if (mode == SIGN_MODE_SYNC) {
    if (sent != received) return 0;
    if (credits > workers) credits = workers;
}
```

这里的 `sent`、`received` 是累计计数。上一波仍有任意已发请求未返回时，预算为零，Host 不会发送下一波。上一波全部返回后，才允许发送最多 `workers` 条请求，还要受当前 credits 和实际已到达请求数限制。

对应的 Host 调用和等待位置：

| 位置 | 作用 |
| --- | --- |
| [`run_sign_service` 第 523 行](group-pmp-test/host/sign-service.hpp#L523) | 根据 `sent`、`received` 调用准入函数，计算本次 `budget` |
| [`while (!wake)` 第 529 行](group-pmp-test/host/sign-service.hpp#L529) | 预算为零时不能向输入邮箱补新请求，继续等待/处理事件 |
| [`wait_event(ms)` 第 557 行](group-pmp-test/host/sign-service.hpp#L557) | 等待 Worker/组事件或超时 |
| [`wait_event` 定义第 263 行](group-pmp-test/host/sign-service.hpp#L263) | 通过驱动的 `groupWaitEvents` / `groupWaitEvent` 等待通知 |
| [结果接收第 506 行](group-pmp-test/host/sign-service.hpp#L506) | 接收 Master 已汇聚结果并递增 `received`，后续重新计算准入预算 |

这是一种**并行执行、按波阻塞准入**的 Sync：一波内多个 Worker 可以并行，不是全局一次只签一条。`--burst` 定义负载到达批次，也不等于 Sync 的执行波大小。

Host 收到部分完成事件就可以恢复 Master 去汇聚部分结果，因此不存在“必须等整波完成才返回每一次 `ocall(1)`”的规则。整波条件约束的是**下一波新请求的发送**。

### 3.5 Async：没有逐波完成屏障

Async 也调用 `sign_admission_budget`，但不执行 Sync 分支中的 `sent != received` 判断。只要有 credits 且请求已经到达，即可在旧请求未全部返回时继续向 Master 提交。

Master 使用固定主槽，并按配置使用 lane 共享预备槽；`--reserve-slots 0` 的 Async 仍是信用额度流水线，但不启用预备槽。配置一个 Worker/lane 和一个预备槽/lane 时，形成主槽与预备槽接续的双槽路径。

主槽派发/汇聚见 [`sign_master_run`](group-pmp-test/eapp/group-pmp-sign-master.c#L154)，预备槽处理见 [`service_reserves`](group-pmp-test/eapp/group-pmp-sign-master.c#L35)。Worker 的 `WAIT_READY`、`COMPUTE_ACQUIRE`、`COMPUTE_DONE` 和预备槽 `TAKE` / `FINISH` 均走 Runtime/SM，不是 Host OCALL：

- [Worker 主槽协议](group-pmp-test/eapp/group-pmp-sign-worker.c#L65)。
- [`sign_reserve_call` 使用槽系统调用](group-pmp-test/signing/reserve.h#L5)。
- [Runtime 槽等待路径](runtime/call/syscall.c#L1618)使用 `STOP_LANE_WAIT_ENCLAVE`，不是 `STOP_EDGE_CALL_HOST`。

**Async 仍要等待整轮所有请求完成后才能结束测试，但不在每波之间等待。** Host 在 [`received == requests`](group-pmp-test/host/sign-service.hpp#L514) 时记录服务窗口终点；[第 586 行](group-pmp-test/host/sign-service.hpp#L586)进一步核对 `received`、`accepted` 和 `completed`。随后等待 Worker 退出、验签及写结果文件不应混同于逐波屏障或签名服务窗口。

## 4. SQLite I/O：Sync 与 Async

### 4.1 模式和 Host 入口

下文 Sync 指 `sync-no-extent`，Async 指 `async-no-extent`，映射见 [`sqlite_benchmark_io_mode`](group-pmp-test/host/group-pmp-test-runner.cpp#L1262)。`adaptive-extent` 是另一个 I/O 合并策略，不能与共享 CPU 调频算法混为一谈。

两种模式共用 OCALL ID [`GROUP_PMP_SQLITE_VFS_OCALL_ID = 2`](group-pmp-test/eapp/group-pmp-sqlite-vfs-shared.h#L64)，并在[此处](group-pmp-test/host/group-pmp-test-runner.cpp#L11843)注册为 `group_pmp_sqlite_async_vfs`。**函数名带 `async`，不代表调用它的必然是 Async 模式。**

| 层次 | Sync | Async |
| --- | --- | --- |
| Host OCALL 解析与校验 | [`group_pmp_sqlite_async_vfs`](group-pmp-test/host/group-pmp-test-runner.cpp#L1861) | 同一函数 |
| 服务选择 | [`sqlite_selected_io_submit` / `sqlite_selected_io_submit_batch`](group-pmp-test/host/group-pmp-test-runner.cpp#L1318) 选择 `sqlite_no_extent_io_service()` | 同一选择层转入 `sqlite_async_io_service()` |
| Host 执行 | `SqliteNoExtentIoService` 分派至 `SqliteAsyncIoService`，由 [`worker_loop`](group-pmp-test/host/group-pmp-test-runner.cpp#L899) 调用 [`process`](group-pmp-test/host/group-pmp-test-runner.cpp#L725) | `SqliteExtentIoService::Impl::submitBatch` [接收请求](group-pmp-test/host/sqlite-extent-io.cpp#L1440)，由常驻 [`pipeline_loop`](group-pmp-test/host/sqlite-extent-io.cpp#L5258) 推进 I/O 与完成发布 |
| 飞地恢复 | 提交时挂接 completion，等待当前提交批次完成后恢复 | 数据提交准入后恢复；未完成时再通过 WAIT 等待 |

Sync 的 Host 后端也有服务线程；“Sync”描述的是调用 Worker 被阻塞到 I/O 完成的语义，**不是要求整个 Host 事件分派线程一直睡眠**。两个模式的具体 Host 存储执行路径也不完全相同，不能仅凭 Sync/Async 名字宣称它们只有一个阻塞开关的差异。

### 4.2 飞地侧 OCALL 调用点及返回语义

这些调用位于 `keystone_enclave_store.c`，由使用该存储适配层的 Worker 发出。

| 调用点 | 用途 | 飞地侧成功返回的含义 |
| --- | --- | --- |
| [`submit_request`，第 620 行](group-pmp-test/sqlite-bench-master/keystone_enclave_store.c#L620) | 单请求，包含读写和控制操作 | Async 读写的 `SUBMIT_ONLY` 表示 Host 已接受；Sync 读写会延迟恢复到完成。`BLOCK_ON_COMPLETE` 控制操作也等待完成 |
| [`submit_request_batch`，第 1211 行](group-pmp-test/sqlite-bench-master/keystone_enclave_store.c#L1211) | 一个 ring/buffer 批次的 doorbell | Async：准入 ACK；Sync：同一入口，但恢复延迟到该批次所有子请求完成 |
| [`submit_read_pair`，第 1250 行](group-pmp-test/sqlite-bench-master/keystone_enclave_store.c#L1250) | 配对读取的两个 ring，一次 doorbell | 非 Sync 的配对读取路径；返回两份准入 ACK，不代表两个 buffer 均已可消费 |
| [`wait_buffer`，第 475 行](group-pmp-test/sqlite-bench-master/keystone_enclave_store.c#L475) | 等待单请求完成 | 若尚未完成，延迟恢复到完成；返回后仍校验共享完成记录 |
| [`wait_batch_selected`，第 904 行](group-pmp-test/sqlite-bench-master/keystone_enclave_store.c#L904) | WAIT / WAIT_ANY | WAIT 等待指定 buffer 批次；WAIT_ANY 等待两个候选中的一个完成，**不是两个都完成** |
| [`prepare_intent_window`，第 742 行](group-pmp-test/sqlite-bench-master/keystone_enclave_store.c#L742) | 可选的意图规划控制消息 | 规划结果 ACK，不是数据 I/O 完成；常规比较路径[清除 intent lookahead 标志](group-pmp-test/host/group-pmp-test-runner.cpp#L1287) |

批量请求的描述符由 **Worker 应用代码**[写入 descriptor table](group-pmp-test/sqlite-bench-master/keystone_enclave_store.c#L1102)，再[以 release 语义发布 `ring->producer`](group-pmp-test/sqlite-bench-master/keystone_enclave_store.c#L1142)。Runtime 转交 OCALL doorbell，不应被描述为生成所有请求描述符的模块。

Async 的 `ring_ack_valid` 校验 `accepted == count`、`consumer == producer`、generation 和批次身份，见[第 1145 行](group-pmp-test/sqlite-bench-master/keystone_enclave_store.c#L1145)。这里 `consumer` 表示描述符已经被 Host 接收，**不表示密文 I/O 已完成、buffer 可复用或明文已经可信**。

### 4.3 Sync 在哪里等，Async 在哪里不等

**Sync 单次提交的等待条件：**

1. Host 建立 `SqliteAsyncCompletion(count)`，`count` 是本次提交的子请求数，见[批量提交处理](group-pmp-test/host/group-pmp-test-runner.cpp#L2268)。
2. Sync 设置 `defer_current_ocall = true`，见[第 2287 行](group-pmp-test/host/group-pmp-test-runner.cpp#L2287)；单请求分支对应[第 2067 行](group-pmp-test/host/group-pmp-test-runner.cpp#L2067)。
3. Host 分派器通过 [`completion->arm(...)`](group-pmp-test/host/group-pmp-test-runner.cpp#L2935)挂接恢复回调，然后继续处理其他事件，而不是拿着全局 edge-dispatch 锁等待磁盘。
4. 子请求完成后递减 `remaining`；只有降到零才发布 done 并触发回调，见 [`markCompleteMany`](group-pmp-test/host/sqlite-extent-io.cpp#L1124) 和 [`invoke`](group-pmp-test/host/sqlite-extent-io.cpp#L1146)。回调通过 [`flush_completed_group_ocalls`](group-pmp-test/host/group-pmp-test-runner.cpp#L2745)恢复对应飞地。

因此，SQLite Sync 提交 OCALL 返回时，对应的 Host I/O 已结束，但也可能携带 I/O 错误；Worker 必须继续检查完成状态、结果长度等。读取后的解密、认证或可信计算仍在飞地中进行，**不能把“Host I/O 完成”等同于整个 SQLite 业务完成**。

**Async 的数据提交不设置上述完成延迟**，准入后便恢复 Worker。Worker 可以处理另一个 buffer；需要消费结果时再检查完成状态，必要时发起 WAIT。Host 的 [WAIT 分支](group-pmp-test/host/group-pmp-test-runner.cpp#L1917)只在目标未完成时挂接完成对象。

**已完成的本地回收不再发起 OCALL。** `wait_batch_selected` 在[第 865 行](group-pmp-test/sqlite-bench-master/keystone_enclave_store.c#L865)先检查完成状态；若已经完成，走本地回收分支。WAIT_ANY 也会在返回后选择已经完成的那个 ring，而非等待另一个一起完成。

### 4.4 SQLite 是否有“所有 Worker 整波完成”的 Host 屏障

没有签名 Sync 中 `sent == received` 那种逐波准入屏障。这里主要有三种不同范围：

- **一次提交/buffer 批次的完成等待**：上述 `SqliteAsyncCompletion(count)`；不代表其他 Worker 的所有请求都已完成。
- **Worker 自己的收尾**：[`wait_all`](group-pmp-test/sqlite-bench-master/keystone_enclave_store.c#L643)等待其未完成 buffer/ring，不能解释为 Host 全局屏障。
- **整个测试结束**：Host 等到 Master 和本次全部 Worker 退出，再结束窗口，并调用 `sqlite_selected_io_snapshot(true)` 排空统计尾部，见[第 7981 行](group-pmp-test/host/group-pmp-test-runner.cpp#L7981)。这不是每批数据提交的等待位置。

源码中虽然定义了 [`SqliteAsyncCompletion::wait()`](group-pmp-test/host/sqlite-extent-io.cpp#L1174)，上述组 OCALL 的生产分派路径实际使用的是 `arm` 完成回调，不能仅凭存在 `wait()` 就把它标为 Sync 的 Host 阻塞点。

### 4.5 非 I/O 控制消息与无 OCALL 的路径

- mixed Master 的 [`control_ocall()`](group-pmp-test/eapp/group-pmp-mixed-master.c#L36)使用 ID 1，在[预热交接](group-pmp-test/eapp/group-pmp-mixed-master.c#L420)和[末尾控制交接](group-pmp-test/eapp/group-pmp-mixed-master.c#L546)调用，Host 是 `group_pmp_ocall_ack`。这是控制握手，不是 ID 2 的 I/O 请求，也不能仅据 ACK 判断全部业务完成。
- Master/Worker 间的 TSR 权限交接和任务状态变化使用槽系统调用，由 Runtime/SBI/SM 处理，不是 Host OCALL。
- Host I/O 线程或 reactor 写入完成记录、递减 completion、通知驱动恢复飞地，是 **Host 发起的完成路径**，不需要 Worker 再发一次“完成 OCALL”。
- Async Worker 若已观察到自己的 buffer 完成，可以直接检查并消费该结果，不需要额外 WAIT OCALL。

## 5. 阅读结论

| 路径 | 是否使用 OCALL | 返回应如何解释 | 整波/批次等待位置 |
| --- | --- | --- | --- |
| 签名 Sync：Master ↔ Host | 是，ID 1 | 邮箱交换完成；新请求尚需 Master 返回后准入 | Host `sign_admission_budget` 的 `sent == received` 门槛，加事件循环 |
| 签名 Async：Master ↔ Host | 是，同一个 ID 1 调用点 | 同上；不能把准入 ACK 当成签名结果 | 没有逐波屏障，按 credits 接续；末尾收齐全部结果 |
| 签名 Worker 主槽/预备槽计算 | 否 | SM 槽命令与实际签名计算，不是 Host OCALL | 槽状态与任务依赖 |
| SQLite Sync 数据提交 | 是，ID 2 | 对应 Host I/O 批次已结束；仍需检查错误和完成可信处理 | completion 的 `remaining == 0` 后回调恢复 |
| SQLite Async 数据提交 | 是，同一个 ID 2 处理函数 | 已准入，不保证 I/O 或业务完成 | 提交时不等；消费时检查或 WAIT |
| SQLite WAIT / WAIT_ANY | 仅尚未完成且需等待时使用 | 指定批次 / 任一候选已完成，仍需验证状态 | Host completion 回调 |
| SQLite 已完成 buffer 的本地回收 | 否 | Worker 检查并消费已发布结果 | 无新增 OCALL 等待 |

本说明仅记录调用协议和等待位置，不以 ACK、Host 完成通知或共享内存状态替代飞地内的数据校验，也不据此声称 Async 在所有负载下必然更快或更节能。
