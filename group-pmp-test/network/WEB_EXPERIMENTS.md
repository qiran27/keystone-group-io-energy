# 设备消息认证与 JSON 序列化实验

版本：web-short-requests-v1-20261212。签名协议升级为 3，必须同时重编译、部署
Host runner、签名 Master 与 Worker；更新开发板 network/ 和 Ubuntu deploy-client/。
SM、Runtime、驱动、内核、调度模型、SQLite 均未修改。旧实验数据保留原版本含义。

## 实际业务

`--workload hmac`：HTTP POST `/v1/transit/verify/bench-hmac`。
每请求原始消息 256 B，另带 32 B HMAC-SHA256 标签；客户端在服务开始前生成全部标签。
Worker 对可信快照重算 HMAC，完整比较标签后返回 valid。预置密钥
`keystone-web-hmac-public-test-key-v1` 是公开互操作测试密钥，不能用于生产认证。
参考 Vault 的 HMAC 校验单请求操作，不声称完整 Vault 兼容：
https://developer.hashicorp.com/vault/api-docs/secret/transit

`--workload json --input-bytes 0`：HTTP GET `/json?round_id=...&id=...`。
每次由 Worker 用 cJSON 1.7.19 新建对象并实际序列化，返回
`{"message":"Hello, World!"}`。Host 原样传递 Worker 生成的字节，不预缓存固定响应。
HTTP 响应头 X-Request-Id/X-Worker-Id 携带关联信息，JSON 正文不添加 ID。
采用有界 EPM 私有分配区，不依赖动态扩大 enclave 堆。负载参考：
https://github.com/TechEmpower/FrameworkBenchmarks/wiki/Project-Information-Framework-Tests-Overview
这是 Keystone 适配测试，并非官方框架排名结果。

两种业务都走 HTTP -> Host -> Master UTM -> TSR -> Worker -> Master -> Host -> HTTP。
Sync 是逐 Worker 同步接续、K0；Async 为主槽与预备槽接续、K1。
不通过 Host 代做 HMAC 或 JSON。原 ECDSA 签名负载仍用 `--workload sign`（默认）。

## 时延、能耗与占位模型

这两种新负载按任务书：主 SLO 从映射到 Host 的计划到达起算，终点为 Host 收到结果。
整机能耗积分至最后一个 Host 结果，包括排空。客户端另报完整 HTTP 端到端分位数。
原签名网络负载仍沿用客户端收到响应作为终点，不追溯修改。
逐请求 `.csv` 保留接收、提交、Master 接收/派发、Worker 起止与汇聚时间；
`-network-receipts.csv` 另外记录 Host 收到网络输入的 raw 时间、Host/客户端相对完成时间。
`-network-progress.csv` 保留计划、实际网络收到、准入、Host/客户端完成数。
算法组另有 200 ms 决策轨迹；功率必须来自外部功率计，不使用占位功率生成实验能耗。

新负载的模型文件格式为 web-http-interpolation-curves-v1，独立标记 hmac/json，
拒绝误用签名曲线或跨负载使用。`placeholder` 只用于联调：采用明确的假设容量、
功率及时延生成示意曲线，测量样本数严格为 0。必须显式设置
`--allow-placeholder-model 1`；Host/客户端记录 model_placeholder，Host 标记
energy_comparison_eligible=0，预测方法 5/6 表示示意点/示意插值，而非实测。
占位模型运行可能违约，也可能不节能，不能当作完成了标定或正式论文结论。
用真实数据生成 `measured` 模型后，不带占位开关即可沿用同一选频逻辑。

## 四种入口

统一脚本：
`sh ./run-web-energy-tests.sh ROOT hmac|json STAGE TOKEN_FILE [重复=3] [到达率列表] [模型=placeholder]`

| STAGE | 内容 | 默认每种负载轮数 |
|---|---|---:|
| smoke | Sync 与 Async 各 30 请求；HMAC 第1笔坏标签、第2笔坏消息，其余正确；JSON 全部核对结果 | 2 |
| interpolation | Async 四档频率，100..2000/s 步长100各3轮；另四档4000/s容量探测，以及 Sync 750MHz容量探测各3轮 | 255 |
| paired | 三个到达率、固定750MHz、Sync/Async各3轮，第二次重复反转顺序 | 18 |
| compare | 三个到达率，Sync+ondemand、Async+ondemand、Async+算法各3轮，轮换策略顺序 | 27 |

“异步插值测试”是固定档位曲线采集阶段，不是第四个在线调频策略。
每正式轮18000请求、burst10、P95<=100ms、3lane每lane一个Worker。
插值/容量标定沿用 N/Y/Y；原生对照 N/N/N，算法 N/Y/Y。保持频率以外的路径设置一致。
4000/s仅是容量探测的输入，不是认定的服务能力。未形成持续积压时须提高探测输入，
或如实报告容量下界，不能冻结虚假容量。默认100/600/1000只是初始联调负载，
正式低/临界/过载三点应根据新负载750MHz实测容量重新选择。

## 第一步：功能检查（两个负载合计4轮）

Ubuntu 192.168.0.233，在 deploy-client 目录先执行：

```sh
(
  set -eu
  umask 077
  printf '%s\n' 'isolated-sign-benchmark-20261211-change-me' > /tmp/sign-http.token
  sh ./run-sign-network-client.sh --url http://192.168.0.236:8080 \
    --token-file /tmp/sign-http.token --output "$HOME/web-smoke-client-v1" \
    --cases 4 --connections 256 --trust-benchmark-key
)
```

开发板 192.168.0.236，在 /deploy 执行：

```sh
(
  set -eu
  cd /deploy
  unset WEB_TEST_DRY_RUN SIGN_SERVICE_DRY_RUN CORE_ENERGY_DRY_RUN
  grep -aq web-short-requests-v1-20261212 ./group-pmp-test-runner
  umask 077
  printf '%s\n' 'isolated-sign-benchmark-20261211-change-me' > /tmp/sign-http.token
  sh ./run-web-energy-tests.sh /web-energy/v1-smoke/hmac hmac smoke /tmp/sign-http.token
  sh ./run-web-energy-tests.sh /web-energy/v1-smoke/json json smoke /tmp/sign-http.token
)
```

两组 HMAC 都必须对前两笔返回 false、其余 true；客户端自动检查，不满足即整轮失败。
该检查不作为能耗样本。JSON 也检查真实响应内容及唯一请求 ID。

## 第二步：真实插值与容量采集（合计510轮）

先在客户端用新输出目录启动同一客户端，`--cases 510`：

```sh
sh ./run-sign-network-client.sh --url http://192.168.0.236:8080 \
  --token-file /tmp/sign-http.token --output "$HOME/web-curves-client-v1" \
  --cases 510 --connections 256 --trust-benchmark-key
```

开发板另一个终端：

```sh
(
  set -eu
  unset WEB_TEST_DRY_RUN SIGN_SERVICE_DRY_RUN CORE_ENERGY_DRY_RUN
  for workload in hmac json; do
    sh ./run-web-energy-tests.sh \
      "/web-energy/v1-curves/$workload" "$workload" interpolation /tmp/sign-http.token 3
  done
)
```

只做初步1轮时，两端分别改为 `--cases 170` 和重复参数 `1`；不足三轮不能正式冻结模型。
校准器在本地离线使用 `tools/build-sign-network-model.py --workload hmac|json`；
仍需要客户端、开发板、独立对时的能耗CSV，字段同原网络标定。生成器排除功能检查、
占位模型及非Async轮，依据Host时延/服务窗口生成该负载独立实测曲线。
Sync750容量探测单独留作选择对比到达率，不并入Async模型。

## 第三步：三策略占位联调（合计54轮，非正式节能验证）

客户端：

```sh
sh ./run-sign-network-client.sh --url http://192.168.0.236:8080 \
  --token-file /tmp/sign-http.token --output "$HOME/web-placeholder-client-v1" \
  --cases 54 --connections 256 --trust-benchmark-key
```

开发板：

```sh
(
  set -eu
  unset WEB_TEST_DRY_RUN SIGN_SERVICE_DRY_RUN CORE_ENERGY_DRY_RUN
  for workload in hmac json; do
    sh ./run-web-energy-tests.sh \
      "/web-energy/v1-placeholder/$workload" "$workload" compare /tmp/sign-http.token \
      3 '100 600 1000' placeholder
  done
)
```

以后正式评价，把最后的 placeholder 替换为该负载实测模型的绝对路径；三点到达率
也替换为容量标定后选择的值。需同频对照时 stage 改 paired，两个负载客户端共36轮。
不要覆盖旧结果目录，保持相同网络、外设和功率计配置，保留失败和违约轮次。

## 局限与部署

HTTP仍是隔离局域网明文基准，不含TLS、远程证明或生产密钥配置。
在窗口内新增的内容/ID校验计入客户端开销；发压滞后单独报告。
客户端若先饱和，不能把计划速率当作板端容量。无实板结果前不宣称节能或时延改善。
本次保留旧 CSV 字段名 sign_start_tick/signature_raw_rs_hex 以兼容分析工具，
新业务语义由 workload/result_encoding 指明，不能把JSON字节或HMAC布尔结果称为签名。
