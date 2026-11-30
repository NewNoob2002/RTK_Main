# N2b — Nav 蜂窝信息与 APN 热更新

工作树为 `feat/n2-ntrip`。功能基线为 `66c46cf`，门禁基线为 `60b2218`。目标为 P2 v1.41、ESP32 Xtensa、EC600U 和 ESP-IDF 6.1。

## 实现与兼容

- `PhoneCompatService`、`DeviceService` 和 `BtLinkModule` 接入 0x09 的 96 B 查询、APN 异步保存，以及 0x02 的 SIM 标记。CSQ 超出 0–31 时回 0。禁用蜂窝或无蜂窝能力的板型仍回读保存的 APN 和用户名，蜂窝状态字节置零。回包沿用旧字段宽度，配置注册表允许的 APN 最长 31 字节。
- 0x09 SET 接受 93–96 B，覆盖旧布局最后一个字段至完整长度。密码字段全零表示保留既有密码。查询密码字段清零。SET 忽略字节 92，`net.enable` 通过网页或控制台保存并在重启时应用。事务校验、入队或落盘失败回 `01 00`，落盘成功回 `01 01`。
- `settings::Service` 复用 0x12 的组写校验与执行器凭据。StorageModule 将 APN 三字段一次提交到 `net/apn_v1`，成功后才发布供 kNet 读取的快照和不含密码的公开视图。启动读取兼容 `net/apn`、`net/usr` 和 `net/pwd` 旧记录，首次成功写入采用新版记录。网页、控制台和 Nav 共用相同的落盘路径。
- `LinkFsm` 在线合并最近 1 s 的配置变更。SIM 可用时依次关闭占用的 socket、`QIDEACT`、`QICSGP`、`QIACT`，然后按现有机制重开 NTRIP 槽 0。命令由 tick 推进。SIM 未就绪时更新配置供下次激活使用。失败走现有 L2/L3 退避。
- 控制台 DEV 和 PRODUCTION 注册 `ntrip status` 并纳入 help。DEV 另有 `connect`、`disconnect` 和 `table`。NONE 档没有控制台。日志与控制台共用 phase、SIM、注册和 NTRIP 状态词。

## 待裁决

- 任务卡同时要求保持 `net.enable` 启动语义并称“默认开启”。`66c46cf` 的 `NetStore::loadEnable` 与 N1 报告均以 NVS 缺省为关闭。按最保守方案保留基线，已有开启记录继续生效。若要对出厂空白 NVS 默认开启，需要另行裁决。
- Nav 的 Authentication 字节位置与编码待 HIL 确认。当前沿用基线策略，用户名非空时用 PAP，用户名为空时用无认证。旧固件的 `QICSGP` 使用认证值 3。DEV 档以 Link DEBUG 文本日志分两段记录 SET 字节，偏移 72–87 掩码为零，其他字节保留，供比较 Authentication 的变动。查询保留字节为零。

## 资源

分别从 `66c46cf` 归档与 N2b 工作树，用相同 ESP32 默认配置和 ESP-IDF 6.1 工具链执行 `idf.py build size`。NetBlock 从各自 ELF 的 DWARF 类型读取。单位为 B。

| 项目 | 66c46cf | N2b | 增量 |
| --- | ---: | ---: | ---: |
| Flash Code | 1,201,964 | 1,205,556 | +3,592 |
| Flash Data | 284,284 | 284,492 | +208 |
| 镜像总大小 | 1,657,174 | 1,661,246 | +4,072 |
| 静态 DRAM | 100,339 | 100,611 | +272 |
| 4G 启用时的 NetBlock | 3,872 | 3,796 | −76 |
| IRAM | 116,139 | 116,139 | 0 |
| RTC SLOW | 96 | 96 | 0 |

4G 启用态的静态 DRAM 与启动分配合计增加 196 B，低于 512 B。运行期 APN 事务和重拨使用固定大小的配置、消息与 AT 缓冲。启动堆余量和 kNet 栈高水位待 HIL 回填。

## 验证

- `66c46cf` 回归 FAIL。0x09 短包得到成功应答，Nav 0x09/0x02 端到端回包与异步等待断言失败，在线 APN 更新未发起重拨或进入激活失败退避，`ntrip` 注册表静态断言失败。记录在 `builds/n2b-red-*.log`。
- 蜂窝主机测试 PASS。覆盖 SIM 未就绪、新配置 1 s 去抖合并、在线 socket 关闭和命令顺序、停用 URC、激活失败退避，以及重开后 NTRIP 恢复收流。
- `main_host_check` PASS。真实手机路由测试覆盖 0x09 的 96 B 布局、CSQ 99 映射、凭据截断或掩码、禁用状态，0x02 的 SIM 字节、0x09 成功与失败应答、NVS 原子写入及密码保留。控制台主机测试覆盖 DEV、PRODUCTION 和 NONE 档注册清单，日志测试捕获 `net: phase sim_check->register sim=ready reg=searching L0 csq=99`。

- 使用 `~/.espressif/python_env/idf6.1_py3.14_env`，先加载 `~/esp/esp-idf/export.sh`，运行 `tools/ci/run_gates.sh --prefix n2b --base 60b2218`。最终 **44 PASS / 1 FAIL**。G1 仅因下列两项追加导致哈希变化。普通主机测试、ASan/UBSan（含 LeakSanitizer）、目标构建、格式、clang-tidy、函数文档、运行期堆符号和 NONE 档 CLI 依赖全部通过。最终执行解除本地沙箱对 LeakSanitizer 的 ptrace 限制，G6 使用本机已缓存的 lizard。汇总在 `builds/n2b-gates-verified.log`，分项日志在 `builds/n2b-logs/`。

## 冻结追加清单

- `docs/protocol/phone_protocol.md` 追加 0x09 与 0x02 字节 5 的说明。
- `components/link_core/include/core/Reply.hpp` 在 `DeviceInfo` 追加 `simReady`。

## HIL 步骤

HIL 状态为 NOT_RUN。由验收方用 P2 v1.41、串口 `/dev/ttyACM1` 与 adb 上的 Nav App 执行。

1. 在蓝牙工作模式启动已开启 4G 的设备，打开 Nav 的 LTE 页。对照 `net status` 检查 SIM、CSQ、PDP、APN 和用户名。分别在 SIM 可用与不可用时核对 0x02 字节 5。
2. 在 DEV 档运行 `debug log link d`。用测试配置比较 Authentication 下拉选项对应的两段脱敏 0x09 SET 日志。
3. 在 Nav 修改 APN 并保存，保持当前蓝牙会话。观察 PDP 离开 Ready、重拨，再回到 Ready。确认 `ntrip status` 可用，串口 phase、SIM、注册和 NTRIP 状态使用单词。
4. 进入 Nav NTRIP 页，确认 App 发出 0x11。首次请求会触发异步拉表，可在缓存完成后刷新检查挂载点。选择 `Office` 并保存，确认进入 Streaming，RTCM 计数增加且数据送达 GNSS。
5. 在 Streaming 时再次保存 APN，核对重拨后自动恢复收流。记录首块 RTCM 时间、启动 free/min 和 kNet 栈高水位。
