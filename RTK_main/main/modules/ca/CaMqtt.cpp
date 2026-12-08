// CA3 端口；共用 CA 上传缓冲，仅末页和 Flash 写入启动短生命周期工作任务。
// 堆档位：第 3 档。证书配置工作任务的栈和 TCB 由 Idle 回收。
#include "modules/net/MqttCa.hpp"

#if defined(ESP_PLATFORM)
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "modules/ca/CaDiag.hpp"
#endif

namespace app::mqtt {
namespace {
struct Upload {
    ca::Hash hash{};
    ca::Target target{};
    uint32_t progressAt{};
    uint16_t size{};
    uint8_t next{};
};

constinit Upload s_upload{}; // kNet 独占分片顺序。

/** @brief 过期或撤销未封存的 CA3 上传。 @param now: 单调毫秒。 @param disconnected: 收包会话已失效。 */
void expire(uint32_t now, bool disconnected) noexcept
{
    if (s_upload.next != 0U && (disconnected || static_cast<int32_t>(now - s_upload.progressAt) >=
                                                    static_cast<int32_t>(kCaTimeoutMs))) {
        ca::cancel(ca::Owner::kRemote);
        s_upload = {};
    }
}

/** @brief 执行证书作业并交还交换区。 @param work: 调用方保留的作业。 */
void execute(CaWork &work) noexcept
{
    switch (work.request.command) {
    case CaCommand::kSet: {
        ca::Info imported;
        work.result = ca::finish(ca::time(), {}, &work.request.hash, imported);
        break;
    }
    case CaCommand::kReset:
        work.result = ca::erase(work.request.target);
        break;
    case CaCommand::kApply:
    case CaCommand::kDiscard:
        work.result = ca::settleCandidate(work.request.command == CaCommand::kApply);
        break;
    default:
        work.result = ca::Result::kTransaction;
        break;
    }
    work.done.store(true, std::memory_order_release);
}

#if defined(ESP_PLATFORM)
// BT 模式实测 4096 B 栈在 core 0 抢占叠加 X.509 解析/NVS 写路径仅余 136 B，加栈 +1024 B 至 5120 B，
// 保证 ≥512 B 余量并留安全裕度；任务为短生命周期，完成后自删除由 Idle 回收栈与 TCB。
constexpr uint32_t kWorkerStackBytes = 5120U;

/** @brief 在非实时任务执行校验或写入。 @param arg: 借用的作业。 */
void worker(void *arg) noexcept
{
    execute(*static_cast<CaWork *>(arg));
#if defined(RTK_CA_DIAG)
    ca::diag::noteStack(ca::diag::s_samples.mqttWorkerStackFree);
#endif
    vTaskDelete(nullptr);
}
#endif

/** @brief 启动完整写作业。 @param work: 借用的作业。 @return 启动成功。 */
bool start(CaWork &work) noexcept
{
    work.done.store(false, std::memory_order_relaxed);
#if defined(ESP_PLATFORM)
    return xTaskCreatePinnedToCore(&worker, "ca_mqtt", kWorkerStackBytes, &work,
                                   tskIDLE_PRIORITY + 1U, nullptr, 0) == pdPASS;
#else
    execute(work);
    return true;
#endif
}

/** @brief 顺序接收一片 PEM，末页封存缓冲交给证书任务。 @param work: MQTT 请求及结果。 @return 工作任务在途。 */
bool append(CaWork &work) noexcept
{
    const auto &req = work.request;
    expire(req.received, false);
    if (s_upload.next == 0U) {
        if (req.page != 0U) {
            work.result = ca::Result::kTransaction;
            return false;
        }
        if (req.target == ca::Target::kMqtt) {
            const auto active = ca::mqttCa();
            if (active.size == 0U || !ca::usable(active.state)) {
                work.result = ca::Result::kNotFound;
                return false;
            }
        }
        work.result = ca::begin(ca::Owner::kRemote, req.target, req.size, req.received);
        if (work.result != ca::Result::kOk) {
            return false;
        }
        s_upload = {req.hash, req.target, req.received, req.size, 0U};
    } else if (req.hash != s_upload.hash || req.target != s_upload.target ||
               req.size != s_upload.size || req.page != s_upload.next) {
        expire(req.received, true);
        work.result = ca::Result::kTransaction;
        return false;
    }

    const size_t offset = req.page * kCaPageBytes;
    work.result = ca::append(ca::Owner::kRemote, offset, req.data, req.received);
    if (work.result != ca::Result::kOk) {
        ca::cancel(ca::Owner::kRemote);
        s_upload = {};
        return false;
    }
    if (offset + req.data.size() < req.size) {
        ++s_upload.next;
        s_upload.progressAt = req.received;
        return false;
    }
    s_upload = {};
    work.result = ca::seal(ca::Owner::kRemote, req.received);
    if (work.result == ca::Result::kOk && start(work)) {
        return true;
    }
    ca::cancel(ca::Owner::kRemote, true);
    work.result = ca::Result::kStorage;
    return false;
}

/** @brief 处理 CA3 读取、追加或持久化请求。 @param work: 请求及结果。 @return 工作任务在途。 */
bool request(CaWork &work) noexcept
{
    switch (work.request.command) {
    case CaCommand::kGet:
        work.result = ca::info(work.request.target, ca::time(), *work.query);
        return false;
    case CaCommand::kSet:
        return append(work);
    case CaCommand::kReset:
    case CaCommand::kApply:
    case CaCommand::kDiscard:
        if (start(work)) {
            return true;
        }
        if (work.request.command == CaCommand::kDiscard) {
            ca::dropCandidate();
        }
        work.result = ca::Result::kStorage;
        return false;
    default:
        work.result = ca::Result::kTransaction;
        return false;
    }
}
} // namespace

CaPort caPort() noexcept
{
    return {&request, &expire, &ca::candidate, &ca::candidatePem};
}
} // namespace app::mqtt
