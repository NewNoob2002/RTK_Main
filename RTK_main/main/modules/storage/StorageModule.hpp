// 存储模块（kLink 执行器）：SN 与报警器白名单的 NVS 读写、去抖重试、目录键表加载与 `config` 查看命令。
// 由 kLink 执行器任务调用；NVS 读写可阻塞，非 ISR 安全。
#pragma once
#include <span>
#include "settings/CfgKeys.hpp"

#include "app/BootConfig.hpp"
#include "data/AppData.hpp"
#include "fw/StoreKey.hpp"
#include "cli/Console.hpp"
#include "modules/net/MqttCfg.hpp"
#include "NvsStore.h"
#include "NvsStoreHwRev.h"
#include "PhoneCompatService.hpp"

namespace app {
struct AppContext;
struct ModuleTestAccess;
struct StoreGroup;

/** 存储模块（kLink 执行器）：SN 与白名单的 NVS 持久化与重试。 */
class StorageModule final {
public:
    // 关门后排在已受理的设置命令之后，供电源模块确认 kLink 队列进度。
    static constexpr uint8_t kSaveFence = 253U;
    static constexpr uint8_t kEraseUserForWeb = 252U;
    static constexpr uint8_t kEraseUser = 1U;
    static constexpr uint8_t kEraseFactory = 2U;
    using CfgHook = void (*)(uint32_t, settings::CfgGroup, settings::Caller) noexcept;
    /** @brief 绑定变更监听，回调仅投递事件，不阻塞。 @param hook: kIo 或 kLink 调用的线程安全监听。 @note 启动前绑定。 */
    void bindCfgHook(CfgHook hook) noexcept
    {
        cfg_hook_ = hook;
    }
    /** @brief 读取跨重启配置序号。 @retval 当前序号。 @note 任意任务。 */
    [[nodiscard]] uint32_t cfgRev() const noexcept
    {
        return cfg_rev_.load();
    }
    /** @brief 已提交的白名单变更记账。 @param group: 组。 @param src: 调用方。 @note kIo 或 kLink，NVS 可阻塞。 */
    void cfgChanged(settings::CfgGroup group, settings::Caller src) noexcept;
    /** @brief 一次提交同时影响两个组时记一次 cfg_rev，并分别生成两条事件。 @param first: 第一组。 @param second: 第二组。 @param src: 调用方。 @note kIo 或 kLink，NVS 可阻塞。 */
    void cfgChanged(settings::CfgGroup first, settings::CfgGroup second,
                    settings::Caller src) noexcept;
    /** @brief 查询当前在途 MQTT cfg.set 携带的 if_rev。 @param caller: 调用方。 @param[out] expected: 期望 cfg_rev。 @retval true 需要复检 if_rev。 @note 仅 kLink。 */
    [[nodiscard]] bool cfgExpectedRev(settings::Caller caller, uint32_t &expected) const noexcept
    {
        if (caller == settings::Caller::kMqtt && cfg_active_ != nullptr &&
            cfg_active_->request.hasIfRev) {
            expected = cfg_active_->request.ifRev;
            return true;
        }
        return false;
    }
    /** @brief 投递一条 MQTT cfg.set 到 kLink 交接槽。 @param work: 保持到 done 的作业。 @retval 已占用唯一交接槽。 @note 仅 kNet，不阻塞。 */
    [[nodiscard]] bool postCfgWork(mqtt::CfgWork &work) noexcept;
    /** @brief 投递承载组候选提交/回滚作业。 @param work: 保持到 done 的作业。 @retval 已占用唯一交接槽。 @note 仅 kNet，不阻塞。 */
    [[nodiscard]] bool postBearerWork(mqtt::BearerWork &work) noexcept;
    /** @brief 窥视待发布的 dev.cfg 事件。 @param[out] out: 队首事件。 @retval 队列非空。 @note 仅 kNet。 */
    [[nodiscard]] bool peekCfgEvent(mqtt::CfgEvent &out) noexcept;
    /** @brief 确认已发布的 dev.cfg 事件。 @param seq: 事件序号。 @note 仅 kNet。 */
    void ackCfgEvent(uint32_t seq) noexcept;
    /** @brief 保存并发布配对策略。 @param cfg: 待保存策略。 @retval true 提交成功。 @note DEV 控制台任务，可阻塞，非 ISR。 */
    [[nodiscard]] bool savePairPolicy(store::PairPolicy cfg) noexcept;
    /** @brief 保存并发布断网配置。 @param cfg: 待保存值。 @retval true 提交成功。 @note 仅 kLink，NVS 可阻塞，非 ISR。 */
    [[nodiscard]] bool saveNetLost(store::NetLostConfig cfg) noexcept;
    /** @brief 当前生效的喇叭参数：显式设置取 P2 值，否则取喇叭回读值（无回读时为协议默认）。
     * @retval 生效参数。 @note 只读数据中心快照，线程安全。 */
    [[nodiscard]] spk_params_t effectiveSpeaker() noexcept;
    /** @brief 保存喇叭参数（同时标记为 P2 显式设置）。 @param cfg: 提示设置。 @retval true 已提交。 @note 仅 kLink，可阻塞。 */
    [[nodiscard]] bool saveSpeaker(const spk_params_t &cfg) noexcept;
    constexpr StorageModule() noexcept = default;
    /**
     * @brief 记录所属上下文，不初始化硬件或 RTOS
     * @param context: 所属应用上下文，生命周期须覆盖模块
     * @note 仅对象构造时调用，不分配、不阻塞；非 ISR。
     */
    constexpr explicit StorageModule(AppContext &context) noexcept : context_(&context) {}
    /**
     * @brief 绑定模块所属上下文
     * @param context: 所属应用上下文，生命周期须覆盖模块
     * @note 仅消费者启动前单线程调用；不分配、不阻塞，非 ISR。
     */
    void bindContext(AppContext &context) noexcept
    {
        context_ = &context;
    }
    ~StorageModule() = default;
    StorageModule(const StorageModule &) = delete;
    StorageModule &operator=(const StorageModule &) = delete;
    StorageModule(StorageModule &&) = delete;
    StorageModule &operator=(StorageModule &&) = delete;
    /**
     * @brief  初始化 NVS 并加载 SN、白名单与各模块键表
     * @retval fw::Result::kOk 总是（加载失败使用缺省值）
     * @note   启动前单线程，非 ISR；同步读 NVS，幂等。
     */
    [[nodiscard]] fw::Result init() noexcept;
    /** @brief 启动围栏子模块的 kLink 执行入口。 @retval 启动结果。 @note 仅 kLink。 */
    [[nodiscard]] fw::Result start() noexcept;
    /**
     * @brief  处理挂起的白名单保存（去抖与失败重试）
     * @param  nowMs: 当前时间（ms）
     * @retval false 总是（重试由时钟驱动，不需要立即再轮询）
     * @note   仅 kLink，非 ISR；可同步写 NVS；失败记 W/E 级日志。
     */
    [[nodiscard]] bool poll(uint32_t nowMs) noexcept;
    /**
     * @brief 仅 kLink，非 ISR；同步保存 SN，结果写入 result。
     * @param cmd: 待处理指令
     * @param[out] result: 执行结果输出
     * @note 仅所属模块执行器任务调用，非 ISR；涉及存储时可同步等待 NVS。
     */
    void onCommand(const fw::Command &cmd, fw::CommandResult &result) noexcept;
    /**
     * @brief 仅 kLink，非 ISR、非阻塞；登记白名单变化并重启去抖。
     * @param list: 新白名单，超容量部分忽略
     * @param nowMs: 当前单调时间（毫秒）
     * @note 仅 kLink，不阻塞，非 ISR；重新开始去抖且保留失败退避。
     */
    void markWhitelistDirty(std::span<const core::BtAddr> list, uint32_t nowMs) noexcept;
    /**
     * @brief 仅 kLink，非 ISR；跳过去抖同步写 NVS，返回后端错误。
     * @param nowMs: 当前单调时间（毫秒）
     * @retval 最近一次白名单写入的底层 esp_err_t；无待写时保持旧结果
     * @note 仅 kLink；跳过去抖同步调用 poll，可等待 NVS，非 ISR。
     */
    [[nodiscard]] esp_err_t flushWhitelist(uint32_t nowMs) noexcept;

    /**
     * @brief 查询是否仍有待落盘的白名单或手机去抖 Blob
     * @retval true 至少一项延迟写尚未完成
     * @retval false 全部延迟写已落盘
     * @note 仅 kLink 调用，不阻塞，非 ISR。
     */
    [[nodiscard]] bool hasPendingWrites() const noexcept;

    /**
     * @brief 让现有待写项在下次正常轮询立即尝试一次
     * @note 仅 kLink 在关机保存阶段进入时调用，非 ISR。
     */
    void expeditePendingWrites() noexcept;

    /** @brief 恢复正常去抖，保留已建立的失败退避。 @note 仅 kLink，非 ISR。 */
    void finishPowerSave() noexcept
    {
        powerSave_ = false;
    }

    /**
     * @brief 格式化尚未落盘的项名列表供关机超时告警日志输出
     * @param[out] out: 输出字符缓冲（以 NUL 结尾）
     * @note 仅 kLink 调用，不阻塞、不分配堆，非 ISR。
     */
    void formatPendingSummary(std::span<char> out) const noexcept;

    /**
     * @brief 逐个加载键表（blob 与标量分派给上面的单键函数）
     * @param keys: 键表
     * @retval 本组已恢复、缺省与加载失败的键数；失败键各记一条 W。
     * @note 仅 storage 任务启动期调用；非 ISR，不分配堆。
     */
    [[nodiscard]] StoreLoadCounts loadKeys(std::span<const fw::StoreKey> keys) noexcept;
    /**
     * @brief 逐个保存键表（blob 与标量分派给上面的单键函数）
     * @param keys: 键表
     * @retval kOk: 全部成功；其他: 最后一个失败键的类型（既有语义）
     * @note 仅 storage 任务调用；非 ISR，不分配堆。
     */
    [[nodiscard]] fw::Result saveKeys(std::span<const fw::StoreKey> keys) noexcept;

    /** @brief 读取当前天线高。 @retval 小端字节。 @note 仅 kLink。 */
    [[nodiscard]] core::AntennaHeight phoneHeight() const noexcept
    {
        return phone_height_;
    }

    /** @brief 登记已校验天线高。 @param height: 小端字节。 @param nowMs: 去抖起点。 @retval true 已登记。 @note 仅 kLink。 */
    [[nodiscard]] bool setPhoneHeight(const core::AntennaHeight &height, uint32_t nowMs) noexcept;

    /** @brief 读取当前 SN 与 PN（[0..15]SN [16..31]PN）。 @retval 32 B 组合字段。 @note 仅 kLink。 */
    [[nodiscard]] core::PhoneSnPn phoneSnPn() const noexcept;

    /** @brief 读取当前 JSON 服务器配置（0x32 Nav）。 @retval 42 B 配置块。 @note 仅 kLink。 */
    [[nodiscard]] core::PhoneJsonServerConfig phoneJsonServer() const noexcept
    {
        return phone_json_srv_;
    }

    /** @brief 登记 JSON 服务器配置（RAM+NVS 去抖）。 @param cfg: 42 B 配置块。 @param nowMs: 去抖起点。 @retval true 已登记。 @note 仅 kLink。 */
    [[nodiscard]] bool setPhoneJsonServer(const core::PhoneJsonServerConfig &cfg,
                                          uint32_t nowMs) noexcept;

    /** @brief 读取当前 0x32 v1 扩展配置（[0]=ver [1]=tls_enable [2]=ca_flags [3]=0）。 @retval 4 B 配置块。 @note 仅 kLink。 */
    [[nodiscard]] core::PhoneJsonServerExt phoneJsonServerExt() const noexcept
    {
        auto out = phone_json_ext_;
        if (out[0U] == 0U) {
            out[0U] = core::kPhoneJsonServerExtVersion;
        }
        return out;
    }

    /** @brief 登记 0x32 v1 扩展配置（RAM+NVS 去抖）。 @param ext: 4 B 扩展配置块。 @param nowMs: 去抖起点。 @retval true 已登记。 @note 仅 kLink。 */
    [[nodiscard]] bool setPhoneJsonServerExt(const core::PhoneJsonServerExt &ext,
                                             uint32_t nowMs) noexcept;

    /** @brief 从 NVS 恢复天线高。 @param in: 小端字节。 @retval 加载结果。 @note 仅启动。 */
    [[nodiscard]] static fw::Result loadPhoneHeight(void *, std::span<const uint8_t> in) noexcept;

    /** @brief 从 NVS 恢复 PPP。 @param in: 开关字节。 @retval 加载结果。 @note 仅启动。 */
    [[nodiscard]] static fw::Result loadPhonePpp(void *, std::span<const uint8_t> in) noexcept;

    /** @brief 从 NVS 恢复 0x06 截止角/星座配置。 @param in: 6 B 编码。 @retval 加载结果。 @note 仅启动。 */
    [[nodiscard]] static fw::Result loadPhoneSatCfg(void *, std::span<const uint8_t> in) noexcept;

    /** @brief 从 NVS 恢复 0x08 PN。 @param in: 16 B 定长字节。 @retval 加载结果。 @note 仅启动。 */
    [[nodiscard]] static fw::Result loadPhonePn(void *, std::span<const uint8_t> in) noexcept;

    /** @brief 从 NVS 恢复 0x12 NTRIP 配置。 @param in: 112 B 配置块。 @retval 加载结果。 @note 仅启动。 */

    /** @brief 解析合并的 HTTP 服务器配置。
     * @param obj: 未用。 @param in: NVS 原始记录。 @retval kOk 已加载；kInvalidArg 记录损坏。 */
    [[nodiscard]] static fw::Result loadPhoneHttp(void *obj, std::span<const uint8_t> in) noexcept;

    /**
     * @brief 从 NVS 恢复下次蓝牙启动开配对窗口标志（S2）
     * @param obj: 未使用，通过 appContext().storage 定位单例
     * @param in: 1 字节值（0 或 1）
     * @retval kOk 已恢复标志
     * @retval kInvalidArg 长度或取值非法
     * @note 仅启动期加载路径调用，不阻塞，非 ISR。
     */
    [[nodiscard]] static fw::Result loadBtPairNext(void *obj, std::span<const uint8_t> in) noexcept;

    /**
     * @brief 读取当前持久化 SN 文本（未写入 NVS 时为空视图）
     * @retval 当前已加载或保存的 SN 字符串视图
     * @note 仅 kLink 调用，不阻塞，非 ISR。
     */
    [[nodiscard]] std::string_view sn() const noexcept;

    /**
     * @brief 读取下次蓝牙启动是否自动开配对窗口的当前标志
     * @retval true 下次蓝牙启动将打开配对窗口
     * @retval false 未设置
     * @note 仅 kLink 调用，不阻塞，非 ISR。
     */
    [[nodiscard]] bool btPairNext() const noexcept
    {
        return bt_pair_next_;
    }

    /**
     * @brief 消费一次 bt.pair_next 标志：若置位则清除内存与 NVS 中的记录并返回 true
     * @retval true 本次消费了已置位的标志，调用方应开启配对窗口
     * @retval false 标志未置位
     * @note 仅启动期或 kLink 串行路径调用（供 BtLinkModule::init）；清 NVS 可阻塞，非 ISR。
     */
    [[nodiscard]] bool consumeBtPairNext() noexcept;

private:
    void loadCfgRev(bool ready) noexcept;
    void saveCfgRev() noexcept;
    void notifyCfg(uint32_t revision, settings::CfgGroup group, settings::Caller src) noexcept;
    void notifyCfgResult(uint32_t revision, settings::CfgGroup group, settings::Caller src,
                         bool applied, mqtt::CfgApplyReason reason) noexcept;
    void serveBearer() noexcept;
    void stageBearer(mqtt::CfgWork &work) noexcept;
    void recoverBearerCommit() noexcept;
    void clearBearerCommitMarker() noexcept;
    [[nodiscard]] bool clearStaleBearerCommit() noexcept;
    [[nodiscard]] bool rollForwardBearerCommit(uint8_t flags, uint32_t targetRev,
                                               bool hasTargetRev) noexcept;
    [[nodiscard]] bool persistBearerRecords(const mqtt::BearerCandidate &candidate,
                                            const ApnConfig &apnCandidate,
                                            const mqtt::Config &committedMqtt,
                                            bool &keepRecovery) noexcept;
    [[nodiscard]] bool completeBearer(mqtt::BearerWork &work) noexcept;
    [[nodiscard]] bool cfgIfRevMismatch(const fw::Command &cmd) const noexcept;
    [[nodiscard]] bool checkNtripMqttPreconditions(const fw::Command &cmd, const NtripPatch &patch,
                                                   const cellular::NtripConfig &previous,
                                                   fw::CommandResult &result) const noexcept;
    void submitCfgWork(mqtt::CfgWork &work) noexcept;
    void serveCfg() noexcept;
    void finishCfg(uint8_t code, bool staged = false, uint32_t generation = 0U) noexcept;
    std::atomic<bool> cfg_retry_{};
    uint32_t cfg_retry_ms_{};
    std::atomic<uint32_t> cfg_rev_{};
    CfgHook cfg_hook_{};
    mqtt::CfgWork *cfg_pending_{};
    mqtt::CfgWork *cfg_active_{};
    mqtt::BearerWork *bearer_pending_{};
    mqtt::BearerWork *bearer_active_{};
    uint32_t bearer_generation_{};
    bool bearer_commit_dirty_{};
    // seq == 0 即无效凭据，显式全零初值保 AppContext 落 .bss。
    settings::Ticket cfg_ticket_{.seq = 0U, .slot = 0U};
    std::array<mqtt::CfgEvent, mqtt::kCfgEventCapacity> cfg_events_{};
    uint32_t cfg_event_seq_{};
    uint8_t cfg_event_head_{};
    uint8_t cfg_event_count_{};
    uint8_t cfg_stage_{};
    [[nodiscard]] fw::Result applyAlarm(const fw::Command &cmd) noexcept;
    struct DebouncedState {
        bool known = false;
        bool pending = false;
        uint32_t changedMs = 0U;
        uint32_t attemptMs = 0U;
        uint32_t retryMs = 0U;
    };

    /** @brief 更新去抖 Blob 的内存值并启动 500 ms 去抖计时。 @param dst: 模块内目标缓冲。 @param state: 去抖状态。 @param value: 新字节内容。 @param nowMs: 当前时钟。 @retval true 已登记。 */
    [[nodiscard]] bool setPhoneBlob(std::span<uint8_t> dst, DebouncedState &state,
                                    std::span<const uint8_t> value, uint32_t nowMs) noexcept;

    /** @brief 按去抖与退避窗口保存一个手机 Blob 键。 @param key: NVS 键定义。 @param data: 待写字节。 @param state: 去抖状态。 @param nowMs: 当前时钟。 @param label: 日志名称。 */
    void pollPhoneBlob(const fw::StoreKey &key, std::span<const uint8_t> data,
                       DebouncedState &state, uint32_t nowMs, const char *label) noexcept;

    /** @brief 推进全部手机 Blob 键的去抖写盘。 @param nowMs: 当前单调时钟。 @note 仅 kLink。 */
    void pollPhoneBlobs(uint32_t nowMs) noexcept;

    core::AntennaHeight phone_height_{};
    DebouncedState phone_height_state_{};
    core::PhonePn phone_pn_{};
    DebouncedState phone_pn_state_{};
    core::PhoneJsonServerConfig phone_json_srv_{};
    // 全零初值保 AppContext 落 .bss，未设置时由 phoneJsonServerExt() 补当前版本号。
    core::PhoneJsonServerExt phone_json_ext_{};
    DebouncedState phone_http_state_{};
    /** @brief 排他擦除已确认的分区。 @param cmd: 擦除范围。 @param result: 返回操作结果。 @note 仅 kLink，可阻塞。 */
    void eraseForReset(const fw::Command &cmd, fw::CommandResult &result) noexcept;
    friend struct ModuleTestAccess;
    /**
     * @brief  从 NVS 读白名单；缺失或损坏时使用空表并记 W 级日志
     */
    void loadWhitelist() noexcept;
    /**
     * @brief  从 NVS 读 SN；缺失时由 BT MAC 派生设备名
     */
    void loadSn() noexcept;
    /**
     * @brief 按持久化目录加载各模块键表
     * @note 仅启动任务；可等待 NVS，单类失败不阻止后续加载，非 ISR。
     */
    void loadKeyTables() noexcept;
    /** @brief 加载本组的后期键并合并早期统计。 @param group: 目录组。 @retval 启动加载计数。 */
    [[nodiscard]] StoreLoadCounts loadBootGroup(const StoreGroup &group) noexcept;
    /**
     * @brief 从连续六字节地址行恢复模块白名单
     * @param in: 输入字节视图
     * @retval kOk 已更新白名单
     * @retval kInvalidArg 长度不是六字节整数倍或超容量，旧值不变
     * @note 仅启动期或 kLink 串行调用，不阻塞，非 ISR。
     */
    [[nodiscard]] fw::Result whitelistLoad(std::span<const uint8_t> in) noexcept;
    /**
     * @brief 把模块白名单编码为连续地址行
     * @param[out] out: 输出缓冲或结果
     * @param[out] len: 始终写入所需字节数
     * @retval kOk 已写入 len 字节
     * @retval kNoSpace 输出不足，len 为所需长度
     * @note 仅 kLink 或启动前调用，不阻塞，非 ISR。
     */
    [[nodiscard]] fw::Result whitelistSave(std::span<uint8_t> out, size_t &len) const noexcept;
    /**
     * @brief 校验并恢复模块内的序列号
     * @param in: 输入字节视图
     * @retval kOk 已更新模块 SN
     * @retval kInvalidArg 空值、过长、含零字节或换行，旧值不变
     * @note 仅 kLink 或启动前串行调用，不阻塞，非 ISR。
     */
    [[nodiscard]] fw::Result snLoad(std::span<const uint8_t> in) noexcept;
    /**
     * @brief 把模块序列号编码为不带终止符的字节串
     * @param[out] out: 输出缓冲或结果
     * @param[out] len: 始终写入所需字节数
     * @retval kOk 已写入 len 字节
     * @retval kNoSpace 输出不足，len 为所需长度
     * @note 仅 kLink 或启动前调用，不阻塞，非 ISR。
     */
    [[nodiscard]] fw::Result snSave(std::span<uint8_t> out, size_t &len) const noexcept;
    /**
     * @brief  执行 SN 写入命令：校验后写 NVS，失败保留旧值
     * @param  cmd: 命令（载荷为 SN 文本）
     * @param[out] result: 执行结果
     */
    void saveSn(const fw::Command &cmd, fw::CommandResult &result) noexcept;

    /** @brief 发布 SN 快照。 @note 启动阶段或 kLink 调用，非 ISR。 */
    void publishSettingsSn() noexcept;
    /**
     * @brief  执行 Wi-Fi 配置模式下的白名单增删命令并同步写 NVS（S2）
     * @param  cmd: 命令（args[0..5] 为 6 字节 MAC）
     * @param  add: true 添加，false 删除
     * @param[out] result: 执行结果（kOk/kInvalidArg/kInvalidState/kNotFound/kNoSpace/kBusy/kIoError）
     * @note   仅 kLink 调用，同步写 NVS 可阻塞，非 ISR。
     */
    void editWhitelistCmd(const fw::Command &cmd, bool add, fw::CommandResult &result) noexcept;
    /**
     * @brief  执行 bt.pair_next 写入命令并同步写 NVS（S2）
     * @param  cmd: 命令（args[0] 为 0 或 1）
     * @param[out] result: 执行结果（kOk/kInvalidArg/kInvalidState/kBusy/kIoError）
     * @note   仅 kLink 调用，同步写 NVS 可阻塞，非 ISR。
     */
    void setPairNextCmd(const fw::Command &cmd, fw::CommandResult &result) noexcept;
    /**
     * @brief  执行 phone.height 写入命令并安排去抖落盘（SV3）
     * @param  cmd: 命令（args[0..7] 为 8 字节 IEEE 754 小端双精度）
     * @param[out] result: 执行结果（kOk/kInvalidArg/kInvalidState/kBusy）
     * @note   仅 kLink 调用，非阻塞，非 ISR。
     */
    void setHeightCmd(const fw::Command &cmd, fw::CommandResult &result) noexcept;
    /**
     * @brief  执行 phone.sn_pn 写入命令：同步保存 SN 并去抖保存 PN（SV3）
     * @param  cmd: 命令（args[0..15] 为 SN，args[16..31] 为 PN）
     * @param[out] result: 执行结果（kOk/kInvalidArg/kInvalidState/kBusy/kIoError）
     * @note   仅 kLink 调用，写 SN 可阻塞，非 ISR。
     */
    void setSnPnCmd(const fw::Command &cmd, fw::CommandResult &result) noexcept;
    /**
     * @brief 同步保存 PN 并发布，失败时保留原值
     * @param cmd: 参数为 13 位数字，空参数表示清除
     * @param[out] result: 写入结果，detail 为 NVS 错误码
     * @note 仅 kLink，可等待 NVS，非 ISR。
     */
    void setPnCmd(const fw::Command &cmd, fw::CommandResult &result) noexcept;
    /**
     * @brief 校验并同步写入硬件版本，空参数恢复板型默认
     * @param cmd: 0..12 字节可打印字符，不含空格
     * @param[out] result: 执行结果与 ESP-IDF 错误码
     * @note 仅存储任务调用，会阻塞写 NVS，非 ISR。
     */
    void setHwRevCmd(const fw::Command &cmd, fw::CommandResult &result) noexcept;
    /**
     * @brief  处理 net.enable/apn/user/pass 设置（ADR-0021 §2.7）
     * @param  cmd: kSetNetEnable/Apn/User/Pass 命令
     * @param[out] result: 成功仅在 NVS 已提交后返回 kOk
     * @note   仅 kLink，同步写 NVS 可阻塞，非 ISR；仅使能变更重启后生效。
     */
    void setNetCmd(const fw::Command &cmd, fw::CommandResult &result) noexcept;
    /** 启动期发布 net.* 只读视图（仅 kCellular 板型）。仅启动前单线程。 */
    void publishNetConfig() noexcept;
    /** @brief 从新记录恢复设置，缺失时尝试旧记录迁移。 @note 启动期单线程。 */
    void loadNtripConfig() noexcept;
    void loadMqttConfig() noexcept;
    [[nodiscard]] bool writeMqttRecord(const mqtt::Config &cfg) noexcept;
    [[nodiscard]] bool writeMqttCandidate(const mqtt::Config &cfg) noexcept;
    [[nodiscard]] bool loadMqttCandidate(mqtt::Config &out, bool *ioError = nullptr) noexcept;
    void clearMqttCandidate() noexcept;
    /** @brief 原子持久化组写中的字段。 @param cmd: 事务凭据。 @param[out] result: 保存结果。 @note kLink 单写。 */
    void setMqttGroupCmd(const fw::Command &cmd, fw::CommandResult &result) noexcept;
    void setNtripGroupCmd(const fw::Command &cmd, fw::CommandResult &result) noexcept;
    void dispatchSetting(const fw::Command &cmd, fw::CommandResult &result) noexcept;
    void publishApn(const ApnConfig &apn) noexcept;
    void renewEnableToken() noexcept;
    void pollNetEnable() noexcept;
    /** @brief 记录白名单写入结果并发布状态。 @param error: NVS 写入结果。 @param count: 写入条数。
     * @note 仅 kLink，poll 内调用。 */
    void recordWhitelistSave(esp_err_t error, size_t count) noexcept;
    [[nodiscard]] fw::Result commitApn(const ApnPatch &patch, settings::Caller src,
                                       bool navStandby = false) noexcept;
    [[nodiscard]] fw::Result applyApnGroup(const fw::Command &cmd) noexcept;
    /**
     * @brief  同步把当前内存白名单写入 NVS（供 S2 命令与去抖共享）
     * @retval ESP_OK 写入成功
     * @retval 其他 NVS 错误码
     * @note   调用方须持有 store::WriteGuard；仅 kLink，可阻塞，非 ISR。
     */
    [[nodiscard]] esp_err_t writeWhitelistNow() const noexcept;

    /**
     * @brief 取得已绑定的应用上下文
     * @retval 模块所属上下文引用
     * @note 仅模块所属任务调用；须已 bindContext，非 ISR，不阻塞。
     */
    [[nodiscard]] AppContext &ctx() noexcept
    {
        return *context_;
    }

    uint32_t enable_seq_ = 0U;
    // init() 恢复 navProbeAllowed=true，显式零初值保 AppContext 落 .bss。
    NetConfigView net_view_{.navProbeAllowed = false}; // net.* 视图的 kLink 本地副本（单写者）

    static constexpr uint32_t kRetryInitialMs = 1000;
    AppContext *context_ = nullptr;
    bool initialized_ = false;
    bool pending_ = false;
    bool powerSave_ = false;
    bool attempted_ = false;
    uint32_t changed_ms_ = 0;
    uint32_t attempt_ms_ = 0;
    uint32_t retry_ms_ = 0U;
    StoreStatus status_{};
    // init() 恢复 policyFromConfig()，显式零初值保 AppContext 落 .bss。
    LinkStatus whitelist_{.policy = core::Policy::kConcurrent};
    std::array<char, NVS_STORE_SN_MAX + 1U> sn_{};
    bool bt_pair_next_ = false;
};
/**
 * @brief 取得配置命令表
 * @retval 固件生命周期有效的静态只读表视图
 * @note 启动任务登记时读取；不分配、不阻塞，非 ISR。
 */
[[nodiscard]] std::span<const cli::Cmd> configCmds() noexcept;
} // namespace app
