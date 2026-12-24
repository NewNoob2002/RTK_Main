// 编译失败负例：故意构造 GPIO16 重复占用，验证 static_assert 报错且诊断包含冲突信息。
#include "board/ResourceCheck.hpp"

namespace {

constexpr app::board::Profile kConflictProfile{
    .gnss = {.uart = 2, .rxGpio = 16, .txGpio = 17},
    .led = {.gpio = 16, .activeHigh = true},
};

constexpr app::board::resource::Limits kLimits{};

static_assert(
    app::board::resource::accepted<app::board::resource::check(kConflictProfile, kLimits)>());

} // namespace
