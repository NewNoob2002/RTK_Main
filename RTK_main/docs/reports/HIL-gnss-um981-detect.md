# HIL — UM981 型号识别修复（`fix/gnss-um981-model-detect`）

日期：2026-12-21　授权：用户 2026-12-21 当面授权（门禁通过后提交并上板验证 UM981）

## 被测对象

| 项 | 值 |
| --- | --- |
| 产品 / 硬件 | P2 v1.41，SN `1825L0001`，4G 模组在位 |
| GNSS | UM981，`VERSION` 应答型号字段 `UM981-02`，固件 `R4.10Build12860`（2024/02/23） |
| 串口 | `/dev/ttyACM0`（`usb-1a86_USB_Single_Serial_5857010879-if00`），控制台 2 Mbaud |
| 修复前固件 | 板上原 production 镜像（`main` 系列，未记录提交号） |
| 修复后固件 | `ccb5a76d`，`production` 档（`builds/um981b-production`，`idf.py flash`，NVS 未擦） |

## 结果

| # | 项 | 结果 | 证据 |
| --- | --- | --- | --- |
| 1 | 修复前复现：UM981 被识别为 UM980 | PASS（复现） | `status` → `[gnss] state running model=UM980 baud=460800` |
| 2 | 修复后识别为 UM981 | PASS | 刷机后首次会话 `status` → `model=UM981 baud=460800 baud_fail=0` |
| 3 | UM981 输出计划下配置脚本完成 | PASS | `state running`，无配置 NACK/超时告警 |
| 4 | 启动稳定 | PASS | `[31.374] [STORE] boot stable, failure count cleared` |
| 5 | NTRIP RTCM 写入 UM981 | PASS | ~80 s 时 `pipe push=520 drop=0 written=54874 B`，`ntrip state streaming` |
| 6 | 惯导（`kIns`）能力与组合导航输出 | NOT_RUN | 只核对了型号；INS 报文与能力位未经上层观察 |
| 7 | 室外定位 / RTK Fixed | NOT_RUN | 台架天线在室内 |

## 说明

- production 档不开放 `gnss status`/`gnss out` 细项，型号以 `status` 的 `[gnss]` 段为准。
- 本次打开该适配器串口未复位板子（`exec rounds` 连续增长），与 2026-12-19 记录不同，后续以日志为准。
