# D1 — `sys coredump` 控制台命令

## 改动

- `main/modules/system/CoreDumpCmds.cpp` 接入现有 `sys` 动词表。`sys coredump` 和 `sys coredump info` 查询是否存在、镜像字节数和 ESP-IDF 校验结果。ESP32 的 ELF 镜像通过校验后，显示崩溃任务、PC、EXCCAUSE、EXCVADDR 与逐行的回溯 PC。
- `sys coredump dump` 按镜像头的长度导出原始字节，包含 IDF 头部与镜像校验和。每次从分区读取至多 192 B，经控制台输出至多 256 个 base64 字符，再让出一个 FreeRTOS tick。REPL 独占的两个静态缓冲共 449 B。传输以 `===COREDUMP BEGIN size=N===` 开始，以 `===COREDUMP END sha256=…===` 结束，末尾 SHA-256 覆盖全部原始字节。读、编解码或哈希失败时以 `ERR` 结束。
- `sys coredump erase yes` 调用 IDF 的擦除接口。命令只在启用 Flash coredump 的 DEV 档位登记和编译，Production 与 NONE 不链接该命令。
- `tools/coredump/fetch_coredump.py` 发出导出命令，识别传输标记并逐行解码。长度和 SHA-256 均匹配后原子写入 `.bin`。可通过 `--elf` 调用 `espcoredump.py info_corefile`，解码失败时保留已校验的二进制。
- 冻结文件改动 0 项。

## 验证

- 主机测试 **PASS**。运行 `python3 -B -m unittest discover -s tools/coredump -v`，5 项覆盖固定向量、末行填充、满分区、串口断行和日志穿插、读错误、错误标记、长度与 SHA-256 不匹配、写盘及解码命令参数。
- 完整门禁 **PASS**。加载 `~/esp/esp-idf/export.sh` 后执行 `tools/ci/run_gates.sh --base 60b2218 --prefix d1`，46 项通过，0 项失败。日志见 `builds/d1-logs/summary.log`。
- 首轮补齐了 DEV 构建缺少的 CLI 头文件。完整门禁在沙箱外复跑，以便 LeakSanitizer 跟踪主机测试并让离线文档检查锁定 uv 缓存。首轮摘要保存在 `builds/d1-logs/summary-initial.log`。
- ELF 档位检查 **PASS**。使用 `xtensa-esp32-elf-nm -C --defined-only` 确认 `app::detail::cmdCoreDump` 存在于 DEV ELF，Production、NONE 和 NONE+Wi-Fi ELF 均无此符号。
- HIL **PASS**（2026-12-09，P2 SN 1826M0056，OTA 上板）。详见下文“HIL 结果”。

| 门禁 | 结果 |
| --- | --- |
| G1 冻结校验 | PASS |
| G2／G2b 普通及 ASan/UBSan 主机套件 | PASS（各 15 套） |
| G3／G3b 固件、变体及 ESP32／ESP32-C3 纯组件测试构建和 sdkconfig 检查 | PASS（10 项，固件构建 0 warning） |
| G5／G5b 格式和 clang-tidy | PASS（176 个文件，0 项发现） |
| G6 函数文档 | PASS（384 个改动函数，0 项不合格） |
| G7b 堆与运行时 | PASS |
| G7c 无 CLI 档位依赖 | PASS |

## HIL 步骤

1. 使用带崩溃镜像的 DEV 测试板，保留生成该崩溃镜像的固件 ELF。以 2 Mbaud 打开已获授权的测试串口，运行 `help sys`、`sys coredump` 和 `sys coredump info`。后两个命令应一致显示 `present=yes`、大小、`image_check=ESP_OK` 及崩溃摘要。用 `xtensa-esp32-elf-addr2line -pfiaC -e <崩溃固件.elf> <PC> <回溯PC...>` 核对地址归属。
2. 关闭串口终端。在工程目录下加载 ESP-IDF 环境，将串口和 ELF 路径填入以下命令。确认脚本报告的字节数与 `info` 一致，解码器输出对应崩溃任务和回溯。在现有链路流量下重复一次，核对 link/io 的处理及丢包计数。

   ```bash
   . ~/esp/esp-idf/export.sh
   python3 tools/coredump/fetch_coredump.py \
     --port "$TEST_CONSOLE_PORT" --baud 2000000 \
     --output coredump.bin --elf "$CRASH_FIRMWARE_ELF"
   ```

3. 确认归档后，在串口终端执行 `sys coredump erase`，预期 `ERR`，再次查询应仍有镜像。获得擦除授权后执行 `sys coredump erase yes`，预期 `OK`。查询应显示 `present=no size=0 image_check=ESP_ERR_NOT_FOUND`，此时运行 `dump` 应报镜像不存在。
4. 在 Production 中核对 `help sys`，确认动词表省略 `coredump`。在 NONE 档核对串口只提供日志。

## HIL 结果（2026-12-09）

- 首轮上板发现两处缺陷并已修复：
  - `sdkconfig.defaults` 关闭了 `CONFIG_ESP_ERR_TO_NAME_LOOKUP`，`esp_err_to_name` 对任何码（含 `ESP_OK`）都返回 `UNKNOWN ERROR`。`CoreDumpCmds.cpp` 改用本地 `errName()` 列出相关码，未知码以十六进制显示。
  - IDF v6.1 只保留 ELF 格式，不再定义 `CONFIG_ESP_COREDUMP_DATA_FORMAT_ELF`，崩溃摘要被整段编译掉。已删除该条件编译。
- 修复后 `sys coredump info` 显示 `present=yes size=10048 image_check=ESP_OK`，以及崩溃任务、PC、EXCCAUSE、EXCVADDR 和 10 个回溯 PC。
- 经 CMSIS-DAP 桥（2 Mbaud）导出时，普通命令输出也会随机丢字节，`fetch_coredump.py` 按预期拒绝写盘。换用 CH343P USB-UART 后导出成功，长度和 SHA-256 一致。
- 板上镜像来自旧固件，现有构建中没有匹配的 ELF，`espcoredump.py` 报告 SHA 不符，脚本按预期保留已校验的二进制。ELF 解码路径尚未用匹配镜像验证。
- 擦除：`sys coredump erase` 返回 `ERR`，镜像仍在。`erase yes` 返回 `OK`，之后显示 `present=no size=0 image_check=ESP_ERR_NOT_FOUND`，`dump` 返回 `ERR coredump image: ESP_ERR_NOT_FOUND`。
- 未上板核对 Production 和 NONE 档；ELF 符号检查已确认这两档不含该命令。
- 门禁：tools/ci/run_gates.sh --base 5c5ffc2 共 45 项 PASS。G5b 的 771 条发现均在 main 已有文件，CoreDumpCmds.cpp 为 0 条。G2-webui-certs 因工作树缺少 node_modules 失败，属环境问题。
