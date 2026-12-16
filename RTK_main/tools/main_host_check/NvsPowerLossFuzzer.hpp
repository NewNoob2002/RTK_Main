// 主机测试通用 NVS 断电切点遍历器（NvsPowerLossFuzzer）：
// 从同一初始快照出发，自动遍历 k = 0..N 的每一个 NVS 写入/擦除/提交边界，
// 模拟供电突然中断后冷启动，校验持久化不变量。仅单线程主机测试使用。
#pragma once

#include <cstdio>
#include <cstdlib>

namespace test_fuzzer {

/** @brief 校验条件；在 Release/NDDEBUG 下同样生效并打印位置。 */
inline void require(bool cond, const char *msg) noexcept
{
    if (!cond) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): 主机测试失败诊断。
        std::fprintf(stderr, "NvsPowerLossFuzzer failure: %s\n", msg);
        std::abort();
    }
}

/**
 * @brief 自动遍历某事务的所有 NVS 变更切点（k = 0..N），支持武装前准备步骤。
 * @tparam Backend 需提供 snapshot()、restore()、arm(unsigned)、disarm()、tripped() 方法。
 * @tparam Setup   可执行对象：void()，恢复快照后、武装断电前重建内存/暂存前置态。
 * @tparam RunTxn  可执行对象：void(unsigned cut)，在已武装断电切点下执行事务。
 * @tparam Verify  可执行对象：void(unsigned cut, bool tripped)，断电解除后模拟冷启动并断言不变量。
 * @param backend 模拟 NVS 后端适配器。
 * @param maxCuts 防止死循环的最大切点上界。
 * @param setup   每轮切点前的前置恢复回调。
 * @param runTxn  待测持久化事务。
 * @param verify  冷启动恢复与不变量断言。
 * @retval 事务自然完成时的总变更切点数 N（保证 N > 0）。
 */
template <typename Backend, typename Setup, typename RunTxn, typename Verify>
unsigned traversePowerLossCuts(Backend &&backend, unsigned maxCuts, Setup &&setup, RunTxn &&runTxn,
                               Verify &&verify)
{
    backend.snapshot();
    for (unsigned cut = 0U; cut <= maxCuts; ++cut) {
        backend.restore();
        setup();
        backend.arm(cut);
        runTxn(cut);
        const bool tripped = backend.tripped();
        backend.disarm();
        verify(cut, tripped);
        if (!tripped) {
            require(cut > 0U, "transaction performed zero NVS mutations");
            return cut;
        }
    }
    require(false, "exceeded maxCuts without completing transaction");
    return 0U;
}

/** @brief 无前置准备步骤时的便捷重载。 */
template <typename Backend, typename RunTxn, typename Verify>
unsigned traversePowerLossCuts(Backend &&backend, unsigned maxCuts, RunTxn &&runTxn,
                               Verify &&verify)
{
    return traversePowerLossCuts(backend, maxCuts, []() noexcept {}, runTxn, verify);
}

} // namespace test_fuzzer
