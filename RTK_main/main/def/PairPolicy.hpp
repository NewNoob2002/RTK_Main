// REQ-016 蓝牙配对授权配置，缺失或损坏时使用以下默认值。
#pragma once

namespace app::store {

struct PairPolicy {
    bool phone0x44Confirm = true;
    bool factoryBypass = true;
};

} // namespace app::store
