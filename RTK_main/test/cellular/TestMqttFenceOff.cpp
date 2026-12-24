// 围栏裁剪后仍须回答带 ts 的 MQTT 请求。单线程主机测试，不连接 MQTT 服务。
#include <array>
#include <string_view>

#include "modules/net/MqttProto.hpp"
#include "unity.h"
#include "web_proto/Writer.hpp"

extern "C" void setUp() {}
extern "C" void tearDown() {}

namespace {

/** @brief 验证没有围栏端口时的能力协商、设备状态、远程告警与围栏错误应答。 */
void checkRequests()
{
    app::mqtt::Requests requests;
    web::JsonWriter writer;
    std::array<char, app::mqtt::kRxBytes> rx{};
    std::array<char, app::mqtt::kTxBytes> tx{};
    const auto call = [&](std::string_view json) {
        TEST_ASSERT_TRUE(requests.handle(json, rx, {}, {}, 10U, false) ==
                         app::mqtt::Dispatch::kReply);
        return requests.response(writer, tx, rx, "test");
    };
    const auto caps = call(R"({"v":1,"id":1,"op":"dev.caps","args":{},"ts":1796173200000})");
    TEST_ASSERT_TRUE(caps.find(R"("code":0)") != caps.npos);
    TEST_ASSERT_TRUE(caps.find(R"("slots":0,"max_points":0,"types":0)") != caps.npos);
    TEST_ASSERT_TRUE(caps.find(R"("op":"alarm.remote")") != caps.npos);
    TEST_ASSERT_TRUE(caps.find(R"("op":"fence.list")") == caps.npos);
    const auto status = call(R"({"v":1,"id":2,"op":"dev.status","args":{},"ts":1796173200000})");
    TEST_ASSERT_TRUE(status.find(R"("code":0)") != status.npos);
    const auto alarm =
        call(R"({"v":1,"id":3,"op":"alarm.remote","args":{"active":1},"ts":1796173200000})");
    TEST_ASSERT_TRUE(alarm.find(R"("code":0)") != alarm.npos);
    TEST_ASSERT_TRUE(requests.takeRemoteAlarm() == true);
    const auto fence = call(R"({"v":1,"id":4,"op":"fence.list","args":{},"ts":1796173200000})");
    TEST_ASSERT_TRUE(fence.find(R"("code":2)") != fence.npos);
}

} // namespace

/** @brief 运行围栏裁剪的 MQTT 回归。 @retval Unity 退出码。 */
int main()
{
    UNITY_BEGIN();
    RUN_TEST(checkRequests);
    return UNITY_END();
}
