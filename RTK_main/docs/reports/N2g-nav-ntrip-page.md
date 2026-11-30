# N2g Nav NTRIP 页密码与状态

实现基线为 `f66d7bc`，门禁基线按任务卡使用 `60b2218`。项目采用 ESP-IDF 6.1 和 C++20 子集。此项变更位于纯 C++ 手机报文编码层。

## 实现与契约

- `components/cellular/src/NtripTypes.cpp` 的 0x12 QUERY 应答仍为 112 字节，在偏移 76 回填 16 字节明文密码字段，短密码尾部补零。Nav 将查询负载原样用作 SET 时，既有解码和设置事务会保存这份密码。旧固件的读写布局可查 `P2_V3.1_IDF/main/user_src/user_bt_message.c` 第 317–349 行。
- 状态字节 108 按任务卡映射。`streaming` 回 1（open），其余状态回 0（opening）。旧固件的 `user_gsm_event.h` 还定义了 `RTK_already_close=2`。N2g 按任务卡明确指定的 Nav 兼容策略输出 0 或 1。
- 手机协议文档末尾追加当前契约，BACKLOG 末尾追加两项实现状态。逐字节核对两个文件均保留原文前缀。受冻结约束，公共头 `NtripTypes.hpp` 的原声明注释仍记载 N2 行为，现行语义见实现注释和 N2g 协议节。[手机协议](../protocol/phone_protocol.md#n2g-nav-ntrip-密码与状态0x12) · [BACKLOG](../tasks/BACKLOG-n2-hil-observations.md#n2g-处理状态)

## 回归验证

- `test/cellular/TestNtripTypes.cpp` 覆盖查询字段位置、短密码补零、编码解码往返和全部六种会话状态。定向运行 `ctest --test-dir builds/n2g-regression-cellular -R '^test_ntrip_types$' --output-on-failure`。修复前密码字段与 idle 状态断言 FAIL，修复后 PASS。
- `tools/main_host_check/MainHostCheck.cpp` 和同目录 `CMakeLists.txt` 注册 Nav 回写用例。测试经生产协议路由取 QUERY_RES，将负载原样发为 SET，等待 `01 01`，随后清空运行态并从主机 NVS shim 重载，核对含 16 字节密码的完整配置。定向运行 `ctest --test-dir builds/n2g-regression-main -R '^main_concurrent_phone_ntrip_query_writeback$' --output-on-failure`。修复前保存配置比对 FAIL，修复后 PASS。

## 门禁

在 `RTK_main` 执行 `tools/ci/run_gates.sh --base 60b2218 --prefix n2g`，**44 PASS / 1 FAIL**。使用本机 ESP-IDF 6.1 和 Python 3.14 环境，关闭组件管理器下载。沙箱内的最小探针因 ptrace 限制无法执行 LeakSanitizer，正式门禁获准在解除该限制的环境运行，保留全部 sanitizer。[门禁汇总](../../builds/n2g-gates.log)

| 检查 | 结果 |
| --- | --- |
| G1 冻结文件 | FAIL，仅 `docs/protocol/phone_protocol.md` 因任务卡授权的追加产生哈希差异。冻结清单由 Architect 验收后重算。 |
| G2/G2b 主机测试 | PASS，普通与 ASan/UBSan 全部通过，组合根每套 230 项，Nav 回写在 concurrent 和 preempt 两种策略下均通过。 |
| G3/G3b 目标构建 | PASS，七种 ESP32 固件配置及 ESP32、ESP32-C3 的纯组件测试应用均无告警。默认固件镜像为 1,669,344 B。 |
| G5/G5b 格式与静态检查 | PASS，clang-tidy 覆盖 173 个文件，发现 0 条。 |
| G6 函数文档 | PASS，检查 333 个改动函数，发现 0 条。 |
| G7b/G7c 运行时符号与 CLI 依赖 | PASS。 |
| HIL | NOT_RUN。按任务要求本次未上板或打开 `/dev/ttyUSB0`，SingularNav 的页面显示及保存操作待实机验收。 |

默认构建生成根 `sdkconfig` 后，单独执行 `python3 -I tools/ci/check_sdkconfig_fresh.py`，PASS，确认吸收 57 项 defaults。`git diff --check` PASS。

N2g-FINISHED
