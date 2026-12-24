# ADR-0026 本地电子围栏：统一存储、多写入方（蓝牙 / MQTT / 网页）与 MQTT 全模式运行

维护控制台的运行期权限门控不改变 MQTT 围栏协议，详见 ADR-0031。

- 状态：**已实施**（F1–F4 与 S0–S3 已全部合入 `main`：`95993ff`、`51a9e49`、`27a7852`、`1a412fd`、`420bf5a`、`7e5cc5e`；2026-12-02 起草）
- 日期：2026-12-02
- 范围：围栏存储与版本、写入方接口、改动记录、围栏判定接入报警、蓝牙 0x60/0x61、MQTT `fence.*`、Web 围栏页、MQTT 在 Wi-Fi 模式运行
- 需求：`docs/requirements/P2-nextgen-customer.md` REQ-004/005/009/010；协议草案 `docs/protocol/mqtt_fence_protocol.md` v0.2 §4–§5（2026-12-01 起仅为内部草案）

## 背景

以下为 2026-12-02 主线（`4db70bf`）的事实：

- **围栏未实现。** 蓝牙 0x60/0x61/0x62 在 `components/link_core/services/PhoneCompatService.cpp:875-894` 是占位应答；0x43 `handleFence` 回失败（`components/link_core/services/AlarmService.cpp:202`）。`core::AlarmSource::setFence()` 已在冻结头中预留，但没有调用方。`StorageModule::kSaveFence` 是空操作。
- **存储位置已规划。** ADR-0022 把 128 KB 的 `spiffs` 分区作为 cfg NVS 使用，命名空间 `fence` 已在冻结头 `components/nvs_store/include/NvsStore.h:23` 中预留。
- **蓝牙帧上限。** 帧载荷上限是 256 B（`components/device_proto/include/proto/Frame.hpp:21`），40 点的记录是 664 B。2026-11-25 用户已批准随 WP-FENCE 把上限提到 1024 B，蓝牙侧不分片。
- **MQTT 只在蓝牙模式运行。** 门控在 `main/modules/net/NetModule.cpp:1102`（`radioMode == RadioMode::kBluetooth`），来自 N3a 任务卡第 53 行“Wi-Fi 配网模式下与 NTRIP 一致：不建链”。但 NTRIP 实际**没有**模式门控（`NetModule::pollNtrip` 只看 `enabled/devOff/shutdown`），在 Wi-Fi 模式下照常经 4G 拉流。两者不一致。
- **网页已能配置 MQTT。** `mqtt.enable/host/port/tls/pass/interval` 已可配置（`main/web/app/src/schema/settings.ts:77-82`），但页面看不到 MQTT 状态。
- **Web 资源预算。** gzip 63,115 B，硬上限 65,536 B（`main/web/app/scripts/build-post.mjs:59`）。WS 单帧 ≤ 1024 B，收发两个方向都适用（`docs/web/ws-protocol.md` 第 10 行）。
- **MQTT 下行上限。** N3a 的下行上限是 200 B，`fence.put` 一条 40 点记录 base64 后约 0.9 KB。

## 用户决定（2026-12-02）

1. **Wi-Fi 模式定位**：Wi-Fi 模式也是工作模式，不只是配网，可以经蜂窝拉 NTRIP 差分。唯一区别是蓝牙关闭（ADR-0017 启动互斥），所以手簿链路不可用。
2. **冲突规则**：
   - 正常流程是：本地（网页或蓝牙）修改并保存，服务器之后拉到最新版本并显示。
   - 本地和服务器“同时修改”一般不会发生；如果发生，**以本地修改为准**。

3. **Web 体积**（第二轮）：先精简，精简后仍超出再提高上限。
4. **时间戳**：没有 GNSS 时间时，可以用连接网页的电脑的本地时间。
5. **报警档案编辑**：网页、App、服务器三方都预留接口；先实现网页和服务器，App 以后按需求添加；实施阶段由 Architect 规划（见“分阶段”）。

## 决策

### 1. 一个围栏存储，所有写入方共用

新增纯 C++、可在主机上测试的 `FenceStore`，放在 `main/modules/fence/` 下，供 `FenceModule` 持有。它是唯一的数据所有者。

`CONFIG_RTK_FENCE_ENABLE=n` 时裁剪围栏模块及控制台命令。蓝牙、网页与保留 4G 时的 MQTT 回包规则见 [ADR-0032 §5](ADR-0032-product-provisioning.md#5-组件统一约定)。

- **容量**：10 槽 × ≤ 40 点。
- **记录格式**：沿用 `mqtt_fence_protocol.md` §4.1：24 B 头（与蓝牙 0x61 偏移 0–21 相同，22 = `fence_type`）+ 16 B × 点数。
- **槽元数据**（不进入 0x61 记录）：`ver`（u32）、`crc`（CRC-32/IEEE，覆盖整条记录）、最后写入方 `src`。
- **持久化**：cfg NVS 区的 `fence` 命名空间，每槽一个 blob `s0`…`s9`（≤ 664 B + 元数据），外加 `meta` blob（`set_ver` 与报警档案）。
  - NVS 的单键写入本身是原子的。写入顺序为“先写槽，再写 `meta`”；启动时用各槽 `ver` 校正 `meta`，防止掉电后不一致。
- **写操作只有三种**：`put`（整槽替换）、`patch`（改属性，不动坐标）、`del`。每次调用都带写入方标记 `Src {kBt, kMqtt, kWeb, kConsole}`，可选带版本前提 `ifVer`。
- **执行方式**：所有写入经同一任务的命令队列串行执行。存储内部不加锁，各写入方不能直接访问 NVS。
- **读操作**：读的是 RAM 快照（`list`、`get` 分页）。快照只在提交成功后替换。

### 2. 版本号由设备生成（修改协议草案）

草案 §4 原规定“`set_ver` 只由服务器分配”。这在本地修改时会让服务器的版本失效，所以改为：

- **槽 `ver`**：该槽每成功写一次 +1，由设备生成，持久化。
- **`set_ver`**：任一槽有变化就 +1，由设备生成，持久化。
- `fence.put/patch/del/sync.commit` 的应答返回新的 `ver`/`set_ver`；请求里不再携带 `ver`/`set_ver`。
- **通知服务器**：每次变化在 `p2/<SN>/evt` 发 `{"evt":"fence.changed","slot":n,"ver":v,"set_ver":s,"src":"web|bt|mqtt|console"}`；遥测带 `fence_set_ver`。服务器发现与自己记录的不一致时，用 `fence.list`/`fence.get` 拉取。这就是用户说的“服务器下次拉到最新版本”。

`mqtt_fence_protocol.md` 仍是内部草案（2026-12-01 决定），可以直接修改，不涉及对外兼容。

### 3. 冲突：本地为准

- 写操作全部串行，设备内不存在真正的“同时”。所谓冲突，是指服务器基于旧版本发出的修改，到达设备时本地已经改过了。
- **服务器写必须带前提**：
  - `put/patch/del` 必须带 `if_ver`；
  - `sync.begin` 必须带 `if_set_ver`；
  - 前提缺失，回 `code=1`。
  - 前提和当前不符，回 `code=9 VERSION_CONFLICT`，本地数据不变。服务器收到后应先拉最新再决定。这样本地修改不会被旧版本静默覆盖，就是“以本地为准”。
- **本地写不需要前提**（网页、蓝牙、控制台），总是生效。
  - 网页表单记录打开时的 `ver`。保存时如果发现 `ver` 已变（比如服务器刚改过），提示“已被 MQTT 修改”，让用户选择覆盖还是重新载入。这只用于提醒，设备不拒绝。
  - 蓝牙 0x61 沿用旧语义，不带版本。

### 4. 改动记录

- 在 RAM 中保留最近 16 条记录的环形缓冲区，有界，重启后清空。
- 每条记录：时间、时间来源、`src`、操作（`put/patch/del/sync/reject`）、槽号、新 `ver`、结果码。
- 被拒绝的远程写（`code=9`）也记录下来，用户能看到“服务器试图改、被本地版本挡住”。
- **时间来源**按优先级选取，记录里带来源标记 `ts_src`：
  1. GNSS UTC：有卫星即可解出，不需要定位；
  2. 服务器时间：MQTT 请求包装增加可选字段 `ts`（服务器发出时的 Unix 毫秒，服务器应已 NTP 校时）。设备收到合法 `ts` 时更新 offset，误差约为一次下行延迟（秒级以内）。现有包装（协议 v0.2 §3）和旧版 `warning` 下行都没有时间字段；`ts` 在 F4 定稿协议时加入，旧服务器不发也照常工作；
  3. 浏览器时间：网页连接时发送 `cmd time.sync {epoch_ms}`，设备保存 `offset = epoch − 开机毫秒数`；
  4. 4G 网络时间（NITZ，或 `AT+QNTP`）：预留来源，本 ADR 不实现；
  5. 开机毫秒数：以上都没有时使用。
  - 2～4 只用于记录和显示，不参与判定、报警，不写入接收机，重启后失效；高优先级来源出现后覆盖低优先级来源。
  - 服务器时间排在浏览器之前，因为服务器校时可信，而电脑时钟可能被手动改过。
  - 浏览器时间只在 Wi-Fi 模式有网页连接时才有；蓝牙模式靠 GNSS、服务器时间（以后可加 4G）。
  - 已有的记录不回填。
- 每槽的“最后写入方 + ver”随槽元数据持久化，重启后仍能看到最后一次是谁改的。
- 记录可在控制台 `fence log`、网页围栏页查看。

### 5. 判定与报警

- 以 GNSS 定位快照为输入：每个新定位判定一次，满足 ≤ 1 s 报警（REQ-004）。
- 用点在多边形内的算法，在以多边形首点为原点的局部平面坐标中计算，避免直接用经纬度带来的面积变形；全部用 double。
- 结果分两路：
  - 写入 `AlarmSource::setFence()`，供冻结的 0x40 状态和 `warn_status` 使用；
  - 驱动 `IndicatorEngine` 的 fence-enter/fence-exit 节奏，输出掩码 = 记录内的 led/beep/motor 位与报警档案取与（协议 §4.2）。
- 没有定位或定位无效时上报 `kStateNoFix`，不触发进出事件。
- 报警档案（按 `fence_type` 由客户自定义，2026-12-01 决定）存在 `meta` 中，默认值为 2026-11-26 默认表。
  - `FenceStore` 提供 `getProfile()` / `setProfile(src, table, ifRev)`，档案有独立的 `profile_rev`，同样记入改动记录（操作 `profile`）。冲突规则同 §3。
  - 编辑入口：
    - 网页（F3）：WS `cmd alarm.profile.get` / `alarm.profile.set`；
    - 服务器（F4）：MQTT `alarm.profile.get/set`，草案 §5 已有；
    - App：蓝牙消息号先在 `phone_protocol.md` 中预留，不实现。

### 6. 蓝牙

- 0x60（列表）和 0x61（单围栏读写）接入 `FenceStore`，`src=kBt`。
- 0x62（手动打点）不在第一阶段。
- 帧载荷上限 256→1024 B，按 2026-11-25 批准执行。需要同步：冻结头 `Frame.hpp`/`DevProtoFrame.h`、`docs/protocol/phone_protocol.md`、`docs/frozen.sha256`。报告中实测各帧缓冲增加的 DRAM。

### 7. 网页

- 在 Configure 分组下新增“围栏”页，hash 路由 `#/fence`，仅在 `caps.fence` 存在时显示。
- **第一版内容**：
  - 槽列表：名称、启用、类型、点数、`ver`、最后写入方；
  - 属性编辑（`patch`）：名称、启用、`warn_type`、`fence_type`、led/beep/motor；
  - 多边形 SVG 示意（无地图底图，离线）；
  - 删除；
  - 改动记录。
- **不在第一版**：网页编辑坐标。坐标通过蓝牙 App 或服务器下发；以后再做文件导入。
- **WS 扩展**（`docs/web/ws-protocol.md` 冻结，需 Architect 签字）：
  - `cmd fence.list` → 一帧；
  - `cmd fence.get {slot, page}` → 每页 ≤ 16 点，单帧 < 1024 B；
  - `cmd fence.patch` / `fence.del` → `ack` 携带新 `ver`；
  - `cmd fence.log` → 一帧；
  - `hello.caps.fence = {slots, maxPoints}`；
  - `status` 增加 `fence` 组：`set_ver`、当前所在围栏、报警状态。只在变化时发送，沿用现有分组语义。
- **体积**：
  - **现状**：页面 gzip 63,492 B，上限 65,536 B，余量约 2 KB。构成为 JS 55.4 KB、CSS 7.8 KB；`logo.png` 已不在页面中。中文词典约 3 KB gzip。
  - **增量**：本页加 MQTT 状态预计增加 3.5～5.5 KB。
  - **先精简**（只改构建，运行时零成本，2026-12-02 已试算）：
    - JS 改用 terser 压缩（`passes=3`）：−1.9 KB；
    - 整页改用 zopfli 生成 gzip（标准 gzip 格式，浏览器照常解压）：−2.8 KB。
    - zopfli 只在 npm `build:ui` 时运行：产出的 `index.html.gz` 随 `main/web/ui` 一起入库。`pack.py` 仍只用标准库，先把自己打包出的原文和该 gz 解压后的内容逐字节比较，一致才用它，不一致就回退到 gzip -9 并报警告。
    - 合计约 −4.7 KB，精简后约 58.8 KB。加上本页后约 62～64.5 KB，仍在 65,536 B 内。
  - **不采用的办法**：
    - Brotli：浏览器只在 HTTPS 下接受；
    - 中文词典拆成第二个资源：总 Flash 不变，还要多一条路由；
    - CSS 再压缩：lightningcss 试算只少 10 B。
  - **提高上限**：F3c 曾提至 72 KiB（73,728 B）；PR #5 WebUI MD3 改版后硬上限已调整为 **96 KiB（98,304 B）**（`tools/web_mock/pack.py`，现 `index.html.gz` 约 80.7 KiB）。
  - **设备 RAM**：页面直接从 Flash 发送（`httpd_resp_send` 指向嵌入的只读数据），不复制到 RAM；页面变大只占 Flash，并略增加首次加载时间。网页功能的 RAM 都是固定开销，与页面大小无关：
    - WS 帧缓冲 14,504 B，只在 Wi-Fi 模式下由 BootArena 分配；
    - httpd 任务栈 4 KB；
    - 3 个 socket 的 lwIP 缓冲。
    - 实测 Wi-Fi 模式 heap free / min 为 74,096 / 54,840 B（TXQ HIL），高于 40 KB 预算。
    - 围栏页对设备 RAM 的增量只来自 `fence.get` 分页回包，用现有帧缓冲，不新增。Flash 影响可忽略：固件余量 17%，约 342 KB。

### 7a. 网页显示 MQTT 状态

- `status` 增加 `mqtt` 组：`state`、`last_error`、`pub_ok/fail`、`rx_msgs`、最近一次 `warning`。
- Network 页 MQTT 卡片显示这些状态。
- 约增加 0.5 KB gzip，与第 7 节一起计入预算。

### 8. MQTT 在 Wi-Fi 模式运行

- 去掉 `NetModule.cpp:1102` 的 `radioMode == kBluetooth` 门控，与 NTRIP 一致。N3a 任务卡第 53 行的 Wi-Fi 模式部分作废，由本条替代。
- MQTT/TLS 在 EC600U 模组内运行，ESP32 侧只有现有的静态缓冲。仍需 HIL 实测：Wi-Fi 模式下 NTRIP + MQTT + 网页同时运行时，min heap ≥ 40 KB（ADR-0017 预算）。
- N3b 服务器报警随之在 Wi-Fi 模式也生效：`stepServerWarning` 的 `allowed` 条件去掉模式判断。
- **不在本 ADR**：经 Wi-Fi STA 跑 MQTT 或 NTRIP。P2 内存不足，按 ADR-0025 用户决定 1，等更大内存的板型。

## 分阶段

| 阶段 | 内容 | 任务卡 | 依赖 |
|---|---|---|---|
| F1 | `FenceStore` + 持久化 + 判定 + 报警接入 + 蓝牙 0x60/0x61 + 帧上限 1024 + 控制台 `fence` + 改动记录 | `docs/tasks/WP-FENCE.md`（已归档，`git log --all -- RTK_main/docs/tasks/WP-FENCE.md`） | 无 |
| F2 | MQTT 在 Wi-Fi 模式运行 + 网页 MQTT 状态（§7a、§8） | 另起小卡 | 可与 F1 并行 |
| F3 | 网页精简（terser + zopfli）→ 网页围栏页 + 档案编辑 + `time.sync` + WS 扩展（§4、§5、§7） | 另起卡（WV2-FENCE） | F1；ws-protocol 签字 |
| F4 | MQTT `fence.*` + `alarm.profile.get/set`、`evt fence.changed`、下行上限提高、协议草案定稿（N3c） | 另起卡 | F1；服务器同事评审 |
| 预留 | App 档案编辑（蓝牙消息号）、4G 网络时间 | 按需求另起 | — |

## 代价

| 项 | 估计 | 说明 |
|---|---|---|
| Flash | +12～20 KB | 存储、判定、蓝牙编解码、控制台；网页另计 |
| cfg NVS | ≈ 8 KB / 128 KB | 10 × (664 + 元数据) + `meta` |
| RAM | ≈ 7 KB 静态 | 10 槽快照 6.6 KB；改动记录 16 × 16 B；每槽多边形缓存可选 |
| 蓝牙帧缓冲 | 待测 | 每个帧缓冲 256→1024 B，F1 报告实测 |
| Web gzip | +3.5～5.5 KB | 先精简约 −4.7 KB，预计仍在 65,536 B 内 |

## 后果

- 三个写入方的语义一致：同一套操作、同一份版本号、同一份改动记录。服务器、网页、App 看到的都是设备上的同一份数据。
- 协议草案中 `set_ver`/`ver` 的归属改为设备生成，服务器端实现要按此适配（F4 评审）。
- 本地为准的规则只靠“远程写必须带前提”实现，不需要“脏标记”或锁定状态。

## 已结项（原待定）

1. WebUI gzip 硬上限已随 F3c 提至 72 KiB，并随 PR #5 MD3 改版进一步调整为 96 KiB（98,304 B）。
