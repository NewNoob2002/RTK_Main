// 4G 联网模块跨模块共享类型（ADR-0021 / N1）：net.* 配置只读视图与控制台命令邮箱常量。
// 纯值类型，无 IDF/硬件依赖；不分配堆，线程安全由 DataCenter 槽的锁保证。
// 堆档位：禁止区；本文件不分配堆。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "cellular/LinkFsm.hpp"
#include "cellular/NtripTypes.hpp"

namespace app {

/**
 * net.* 设置的只读视图（kStorage 写、控制台/设置后端读）；密码不进入视图，只暴露是否已设置。
 * enable 表示当前运行期请求，enableToken 非零表示等待 PDP 激活后持久化。
 */
struct NetConfigView {
    bool enable = false;
    bool passSet = false;
    uint8_t auth = 0U;
    bool available = false; // 板型含 kCellular（否则 net.* 写被拒绝）
    std::array<char, cellular::LinkConfig::kFieldBytes> apn{};
    std::array<char, cellular::LinkConfig::kFieldBytes> user{};
    uint32_t enableToken = 0U;
    uint32_t enableRevision = 0U; // 区分重复开关请求和 APN 等其他更新。
};

/** NetModule 命令 verb（仅 DEV 控制台；net.* 配置由 StorageModule 持久化，不经 kNet）。 */
enum class NetVerb : uint8_t {
    kPowerOn = 0U,  // DEV：net power on（强制上电，仍受低电量/配网/已分配约束）
    kPowerOff = 1U, // DEV：net power off（优雅关机并保持关闭）
    kReset = 2U,    // DEV：net reset（手动 L3）
    kNtripConnect,
    kNtripDisconnect,
    kNtripTable,
};

/**
 * @brief 取得 NetVerb 的命令编号
 * @param value: 命令动词
 * @retval 与枚举底层值相同的 uint8_t
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr uint8_t verb(NetVerb value) noexcept
{
    return static_cast<uint8_t>(value);
}

/** net.apn/user/pass 文本最大字符数（不含结尾 0），与 settings::kNetTextMaxBytes 一致。 */
inline constexpr size_t kNetTextMaxChars = cellular::LinkConfig::kFieldBytes - 1U;

/** 控制台 AT 透传邮箱容量（命令/响应文本，含结尾 0）。 */
inline constexpr size_t kNetAtCmdBytes = 96U;
inline constexpr size_t kNetAtRspBytes = 192U;

inline constexpr uint8_t kAutoApnAuth = 0xFFU; // 旧记录沿用用户名选择认证。

/** APN 运行快照，含凭据。仅 StorageModule 写、kNet 读。 */
struct ApnConfig {
    std::array<char, cellular::LinkConfig::kFieldBytes> apn{};
    std::array<char, cellular::LinkConfig::kFieldBytes> user{};
    std::array<char, cellular::LinkConfig::kFieldBytes> pass{};
    bool configured = false;
    uint8_t auth = kAutoApnAuth;
};

/** APN 组写暂存，与 NTRIP 组写共用命令凭据。 */
struct ApnPatch {
    ApnConfig value{};
    uint32_t token = 0U;
    uint8_t mask = 0U;
    // 只有 Nav 组写同时携带 APN 和运行期开关。
    bool hasEnable = false;
    bool enable = false;
};

/** kStorage 单写的事务暂存，命令内只带凭据。 */
struct NtripPatch {
    cellular::NtripConfig value{};
    uint32_t token = 0U;
    uint8_t mask = 0U;
};

/** kNet 发布的源表结果，序号对应一次共享请求。 */
struct NtripTableResult {
    cellular::NtripMounts mounts{};
    uint32_t ticket = 0U;
};

/** kNet 单写的只读状态，不携带凭据。 */
struct NtripStatus {
    uint32_t bytes = 0U;
    uint32_t blocks = 0U;
    uint32_t lastDataMs = 0U;
    uint32_t lastGgaMs = 0U;
    cellular::NtripState state = cellular::NtripState::kIdle;
    cellular::NtripError error = cellular::NtripError::kNone;
    bool valid = false;
    bool ggaSent = false;
};

/** 显示用的上次蓝牙模式结果，存于 RTC 内存并跨软件重启保留。 */
struct LastNetResult {
    std::array<char, cellular::kIpBytes> ip{};
    uint32_t bytes = 0U;
    cellular::Phase phase = cellular::Phase::kOff;
    cellular::NtripState ntrip = cellular::NtripState::kIdle;
    bool valid = false;

    friend constexpr bool operator==(const LastNetResult &, const LastNetResult &) = default;
};

/** @brief 保存显示摘要。 @param result: kNet 生成的结果。 @note 蓝牙模式 kNet 单写。 */
void retainNetResult(const LastNetResult &result) noexcept;
/** @brief 读取软件重启保留的摘要。 @retval 无历史时返回空值。 @note 配网模式 kLink 读。 */
[[nodiscard]] LastNetResult lastNetResult() noexcept;

} // namespace app
