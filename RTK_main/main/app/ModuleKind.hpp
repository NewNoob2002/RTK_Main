#pragma once

#include <cstdint>

namespace app {

/** 模块编号（注册清单使用）；枚举顺序即 ID，勿插入或重排。 */
enum class ModuleKind : uint8_t {
    kBtLink,
    kRtcm,
    kStorage,
    kSystem,
    kSystemMode,
    kDebug,
    kGnss,
    kWeb,
    kPower,
    kOled,
    kNet,
    kIndicator,
    kN2k,
};

} // namespace app
