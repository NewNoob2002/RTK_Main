# N6：同一服务的 NVS 配置合并为单条记录

前置：N5（`hil/n5`）合入 main 之后再开始，从当时的 main 切 `hil/n6`。N5 会改 `gnss/out`，本卡以 N5 合入后的布局为准。

## 背景

`StorageModule::saveKeys`（`main/modules/storage/StoreKeys.cpp:431`）逐键写 NVS，中途失败不回滚。同一服务的配置拆成多个键时，一次修改可能只落盘一部分，重启后得到新旧混合的配置。N3d 已把 MQTT 合并到单条 `mqtt_v1`，本卡把其余同类情况一并处理。

测试阶段约束：升级前会擦除 spiffs 配置分区中除工厂配置外的全部配置，**不需要兼容读取旧键或旧格式**。记录长度或校验不符时按无效处理、回到默认值。文档注明“升级前需擦除配置分区（工厂配置除外）”。

## 范围

| # | 服务 | 现状 | 改为 | 优先级 |
|---|---|---|---|---|
| 1 | GNSS 基站模式 `gnss.base` | `gnss` 命名空间 10 个键：`mode` `base_type` `svy_s` `svy_acc_cm` `svy_to_s` `fix_lat` `fix_lon` `fix_h_mm` `rtcm_out` `msm`（`main/modules/gnss/GnssKeys.hpp`，保存分组见 `main/modules/gnss/GnssModuleMode.cpp` 约 397–420） | 单条 blob `gnss/base_v1`，一次写入 | 高 |
| 2 | GNSS 用户配置 `gnss.config` | 6 个键：`rate` `gsv` `out` `gga_gate` `gga_min_sats` `baud` | `rate` `gsv` `out` `gga_gate` `gga_min_sats` 合并为 `gnss/cfg_v1`；`baud` 是否保留单键由实现者判断（它与探测/切速路径 `GnssModuleMaintenance.cpp:86`、`:230` 和 `cache_baud` 耦合），在报告中说明理由 | 中 |
| 3 | 4G 拨号 | `net/en` 单键 + `net/apn_v2` 记录；旧格式 `apn_v1` 与 `apn`/`usr`/`pwd` 散键作读取后备（`main/modules/net/NetStore.cpp`） | 删除 `apn_v1` 与三个散键的定义和读取；`en` 并入新记录 `net/apn_v3`（或在 `apn_v2` 基础上改名升版，由实现者定） | 低 |
| 4 | NTRIP | `rtk/ntrip_v1` 记录；未找到时从 `rtk/ntrip_cfg`（0x12 原始 112 B，`StoreKeys.hpp` 的 `kPhoneNtripKey`）迁移（`main/modules/storage/StorageModule.cpp` 约 870–880） | 删除迁移分支和 `kPhoneNtripKey`；确认 0x12 协议读写不再依赖它 | 低 |

不在范围：围栏 `s0–s9`/`t0–t9`/`meta`/`pending`（A/B 双组掉电保护设计）；工厂分区 SN/PN/告警白名单；单项配置 `sat_cfg` `ant_height` `ppp_enable` `json_srv` `pair_next` `dbg/*` `boot/fails`；`LegacyMigration`（EEPROM → NVS，工厂相关，另议）。

## 实现约束

- 记录用固定布局结构体 + `static_assert(sizeof)`，与 `mqtt_v1`、`ntrip_v1` 一致；读取时逐字段校验范围（沿用现有各键的 `min`/`max`），任一字段非法则整条记录无效、用默认值。
- 一次用户操作只调用一次 `writeBlob`。写失败时不发布新配置快照、返回 `kIoError`，NVS 保持旧记录。
- 控制台 `config` 分组（`main/modules/storage/StoreCatalog.cpp:127-128` 的 `gnss.config`、`gnss.base`）：`config show` 仍要按字段显示可读值（含 `gnssBaseValueName` 枚举名）；`config set` 的字段名保持不变，内部改成读-改-写整条记录。如果现有 `fw::StoreKey` 绑定机制不适合，给出最小的扩展方案并在报告中说明。
- `nvs_store_erase_user`（`components/nvs_store/NvsStore.c:481`）的命名空间清单与新键一致。
- Web（`main/web/app/src/schema/settings.ts`、`pages/output.ts`）、蓝牙、MQTT 的对外协议与字段不变；只改存储层。
- 文档同步：ADR-0010 §2.10、ADR-0014 §2.5/§2.6 中的键表，`docs/protocol/phone_protocol.md` 若提到键名也一并更新。
- 冻结文件 `docs/frozen.sha256` 不得改动。

## 验证

- 主机测试 + ASan：每条新记录的往返、默认值、长度不符、字段越界、写失败不发布快照；`config show/set` 输出与原来一致（黄金对比）；删除旧兼容路径的测试。
- Web 测试；`idf.py build` 两种配置 0 告警；冻结检查。
- HIL（由我安排）：擦除配置分区后上电默认值；基站固定坐标/自测模式设置后断电重启保持；GNSS 速率/GSV/输出/GGA 门控保持；4G 开关与 APN 保持；NTRIP 配置保持；Web 与 App 读写正常。

## 交付

分支 `hil/n6`，报告 `docs/reports/N6-nvs-record-consolidation.md`：新记录布局与大小、`baud` 的取舍、`config` 命令兼容方案、测试结果、未运行的 HIL 场景，最后一行 `FINISHED`。
