# 硬件在环（HIL）规程

HIL 一律需要任务卡或用户的明确授权（`AGENTS.md` §3）。各脚本用法见 `tools/hil/README.md`。

## 1. 开始前

- **板型**：在受影响的产品板上验收。P2 是正式产品，E1 只作测试板，E1 通过不代表 P2 通过。报告写明产品、硬件版本与 SN。
- **核对设备**：串口号会随插拔变化，连接前用 `ls -l /dev/serial/by-id/` 或控制台 `status` 核对 SN，不凭端口号认板。
- **串口独占**：先关闭 `idf.py monitor`、minicom 等占用串口的程序。
- **Python**：在 `. "$IDF_PATH"/export.sh` 后用 IDF 环境的 `python`（含 `pyserial`），不另装包。
- **凭证**：NTRIP、MQTT、平台账户只经环境变量传入，不写进命令行参数、脚本或报告。

## 2. 打开串口会复位板子：按日志判断，不按秒数

打开 USB 串口会触发板子复位。开机后有两个**相互独立**的窗口，窗口内再次复位或断电会产生副作用：

| 窗口 | 源码与配置 | 完成标志（日志） | 窗口内复位的后果 |
| --- | --- | --- | --- |
| 启动稳定 | `main/app/BootConfig.cpp`，`CONFIG_RTK_BOOT_STABLE_S`（默认 30 s，从进入运行态起算） | `boot stable, failure count cleared` | 启动失败计数加 1，累计后进入恢复：回退默认配置或切换 OTA 槽 |
| OTA 确认（仅待确认的新镜像） | `main/modules/ota/OtaRuntime.cpp`，`CONFIG_RTK_OTA_VALID_DELAY_S`（默认 30 s）且所有活跃执行器 `rounds` 有推进 | `<ota> confirmed running image` | 新镜像未确认，bootloader 回滚到旧槽 |

- 普通启动：看到 `boot stable` 后才断开、复位或开始下一轮。充电待机启动不计入启动守卫。
- OTA 后：看到 `<ota> confirmed running image` 才算升级完成。出现 `<ota> confirmation deferred: waiting for active executor progress` 是异常，记入报告，不能当作“只是慢”。
- 默认配置下一次串口会话至少保持约 36 s（30 s 窗口加启动耗时）只是经验值；改了上述 Kconfig 就以日志为准。

## 3. 记录

- 结果写入 `docs/reports/HIL-<卡号>.md`，格式见 `docs/dev/templates.md` 的报告模板。
- 每项标 `PASS / FAIL / NOT_RUN / BLOCKED`，写明固件提交、构建档位、板子 SN、操作步骤与关键日志。
- 日志落盘前对密码、令牌、账户名打码。
- 只有实现方结论、没有上板证据的项写 `NOT_RUN`，不得写成 PASS。
- 未覆盖项登记到 `docs/PROGRESS.md` §3“待补的硬件验证”。
