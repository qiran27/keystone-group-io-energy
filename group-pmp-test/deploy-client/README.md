# Ubuntu x86 签名客户端

也支持 HMAC 消息认证与 JSON 序列化；客户端自动读取开发板声明的 workload。
Web 功能检查、插值采集、三策略联调分别按两种负载合计设置 --cases 4、510、54。
具体两端命令见项目 network/WEB_EXPERIMENTS.md（部署包附同名说明）。

本目录可独立部署，不需要项目源码或开发板的 RISC-V 程序。客户端为 Python
源程序，验签使用 Ubuntu 原生 cryptography；无需交叉编译。

- 客户端：192.168.0.233，Ubuntu x86_64。
- 开发板：192.168.0.236，HTTP 端口 8080。
- `run-sign-network-client.sh`：启动入口及架构检查。
- `network/client.py`、`network/common.py`：开放式发压、响应记录和独立验签。
- `network/vendor/`：随附 h11 HTTP 解析器及许可证。
- `SHA256SUMS`：部署文件校验清单。

## 安装依赖与核对

在本目录执行：

```sh
sudo apt-get update
sudo apt-get install -y python3 python3-cryptography
sha256sum -c SHA256SUMS
sh ./run-sign-network-client.sh --help
```

## 完整网络标定客户端

先运行下面的客户端，再在开发板运行对应的
`run-sign-network-calibration.sh ROOT 192.168.0.236 TOKEN_FILE 3 all`。
客户端等待各轮服务就绪，不需要逐轮手工启动。
等待时每约 30 秒打印状态。正式发压前逐条建立并确认 HTTP 长连接，避免低频开发板
受到启动时集中建连的冲击；连接准备不计入服务窗口。看到 START 后才进入本轮发压。

```sh
(
  set -eu
  umask 077
  printf '%s\n' 'isolated-sign-benchmark-20261211-change-me' > /tmp/sign-http.token
  sh ./run-sign-network-client.sh \
    --url http://192.168.0.236:8080 \
    --token-file /tmp/sign-http.token \
    --output "$HOME/sign-http-client-w3-n18000" \
    --cases 252 --connections 256 --trust-benchmark-key
)
```

两端 token 必须相同。252 轮对应三次重复的完整标定；如开发板只运行一轮重复，
应同时改为 `--cases 84`。输出目录应使用新目录，保留旧结果。

当前是隔离局域网明文 HTTP 基准，不是生产 HTTPS 服务。示例 token 不是生产凭证；
`--trust-benchmark-key` 仅显式信任首次返回的测试公钥，不证明开发板身份。
已知公钥可改用 `--public-key-hex`。请求由飞地真实签名；客户端在全部响应收齐后
独立验签。请保留客户端结果，与开发板日志和外部功率计数据一起分析。

## 更新

项目源目录执行 `sh ./package-sign-client.sh` 可重新生成本目录；
`rebuild-and-test.sh` 成功构建部署时也会更新本目录。不要直接修改生成的程序副本。
