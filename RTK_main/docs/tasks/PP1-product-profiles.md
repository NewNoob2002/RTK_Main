# 任务卡 PP1 — 按产品拆分引脚表与资源冲突检查

状态：进行中（2026-12-24）
整合分支：`feat/product-profiles`；ADR-0032 实施拆分第 1 项

| 子任务 | 分支 | 实施 |
| --- | --- | --- |
| A 拆分引脚表 | `feat/pp1a-products` | agy Helium medium |
| B 资源冲突检查 | `feat/pp1b-resource-check` | agy Neon high |
| C 整合与验收 | `feat/product-profiles` | Claude |

## 目标

每个产品的配置放在独立文件；引脚或串口冲突在编译期报错。P2 与 E1 的行为和每个字段的值不变。

## 授权

- 上板、串口、OTA：否
- 外部账户与服务器、跨工程修改：否
- A、B 只在各自分支本地 commit，不推送、不开 PR。C 可推送并开 PR；合入须用户再确认
- 冻结文件、依赖表、预算阈值、白名单、版本号、第三方依赖：均未授权

## A 拆分引脚表

只改 `main/board/BoardProfile.cpp`、`tools/main_host_check/BoardProfileCheck.cpp`，新增 `main/board/products/P2V141.hpp` 与 `main/board/products/E1DevKit.hpp`。不改 `BoardProfile.hpp`，不改任何 CMakeLists。

1. **先加快照测试并提交**：在 `BoardProfileCheck.cpp` 增加 `checkSnapshot()`，以字面量写出 P2 与 E1 的**每一个**字段（含嵌套结构、`safeOutputs` 的顺序与内容、`features` 的数值）。用结构化绑定展开 `Profile` 及各嵌套结构，使以后增减字段时测试无法编译。对未拆分的代码运行应通过。
2. **再拆分并提交**：两个头文件在 `namespace app::board::products` 中各定义一个 `inline constexpr Profile`（`kP2V141`、`kE1DevKit`），连同其私有常量与硬件注释一并移过去。`BoardProfile.cpp` 只保留注册表 `kProfiles`（顺序仍为 P2、E1）、现有 `static_assert` 与函数。快照测试不得修改。

## B 资源冲突检查

只新增 `main/board/ResourceCheck.hpp`、`tools/main_host_check/BoardResourceCheck.cpp`、负例源文件，并在 `tools/main_host_check/CMakeLists.txt` 的 `board_profile_check` 段之后追加测试目标。不改 `BoardProfile.*`，不接入产品文件（由 C 接入）。

接口（`namespace app::board::resource`，纯头文件、全 `constexpr`、无 IDF 头、不分配堆）：

```cpp
enum class ChipPackage : uint8_t { kD0wd, kU4wdh, kD0wdr2V3 };
enum class Issue : uint8_t { kNone, kPinRange, kPinFlash, kPinPsram, kPinInputOnly,
                             kPinDuplicate, kUartRange, kUartDuplicate, kI2cMismatch };
struct Limits { ChipPackage package = ChipPackage::kD0wd; bool psram = false;
                int consoleUart = 0; int consoleTxGpio = 1; int consoleRxGpio = 3; };
struct Finding { Issue issue = Issue::kNone; int gpio = -1; int uart = -1; };
[[nodiscard]] constexpr Finding check(const Profile &profile, const Limits &limits) noexcept;
```

另提供编译期断言入口，用法形如 `static_assert(resource::accepted<resource::check(kProfile, kLimits)>())`。失败时编译器输出须包含 `Issue` 枚举名或数值以及 GPIO 或 UART 编号。

规则：

| 规则 | 说明 |
| --- | --- |
| 引脚存在 | 有效范围 0–39，且 20、24、28–31 不可用；`-1` 表示未使用，跳过 |
| Flash 引脚 | `kD0wd`、`kD0wdr2V3`：6–11；`kU4wdh`：6、7、8、11、16、17（**9、10 可用**） |
| PSRAM 引脚 | 仅 `limits.psram` 时检查。`kD0wd`：16、17；`kD0wdr2V3`：16；`kU4wdh` 不支持 PSRAM，`psram = true` 时报 `kPinPsram` |
| 只能输入 | 34–39 不得用于输出或双向：UART TX、各电源与使能脚、I2C、LED/马达/蜂鸣器、电源保持输出、`safeOutputs` |
| 引脚重复 | 不同用途不得占用同一引脚，控制台 TX/RX 计入 |
| UART | 编号 0–2；GNSS、4G、控制台不得重复 |
| I2C | 同一端口的设备必须使用相同 SDA/SCL；不同端口不得共用引脚 |

以下是**合法共用**，不得误报：

- 充电芯片与 OLED 在同一 I2C 端口共用 SDA/SCL。
- `safeOutputs` 中的引脚同时是 LED、马达、蜂鸣器、4G 使能、OLED 电源、GNSS 电源或电源保持输出。它只是这些输出的上电电平，不是第二个用途。但 `safeOutputs` 自身重复，或与输入、UART、I2C 引脚重合，仍须报错。

启动绑定脚（0、2、5、12、15）不报错。

测试：

- 正例：`profiles()` 中的 P2 与 E1 在 `kD0wd`、无 PSRAM 下均通过；一个使用 GPIO9/10 的示例在 `kU4wdh` 下通过。
- 负例：每种 `Issue` 至少一个，并核对返回的 GPIO 或 UART 编号；P2 引脚表在 `kU4wdh` 下必须报 `kPinFlash`；P2 在 `psram = true` 下必须报 `kPinPsram`。
- 编译失败用例：一个故意冲突的源文件通过 CTest 编译，断言编译失败且输出含冲突编号。

## 验证（A、B 共用）

只跑相关主机测试，不跑全量门禁：

```sh
cd RTK_main
cmake -S tools/main_host_check -B builds/<a|b>-host -G Ninja
cmake --build builds/<a|b>-host --target <目标> && ctest --test-dir builds/<a|b>-host -R 'board_' --output-on-failure
python3 -I tools/ci/arch_lint.py --base origin/main
```

提交前对改动文件运行 `clang-format`；注释用中文，公共声明按现有风格写 Doxygen。

## C 验收

- 产品文件接入编译期检查；P2 与 E1 快照测试通过。
- ELF 中 `kProfiles` 的字段与基线一致；全量门禁 0 failed。
- 同步 ADR-0015、ADR-0032 与实施报告。行为不变，HIL 不安排。
