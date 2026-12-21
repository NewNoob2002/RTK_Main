// DEV 控制台的 Flash coredump 查询、传输及清除。
// 线程：只在单一 console REPL 任务调用，可阻塞，非 ISR；分片缓冲由该任务独占。

#include "SystemCmdsPrivate.hpp"

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string_view>

#include "cli/Console.hpp"
#include "cli/Out.hpp"
#include "esp_core_dump.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "psa/crypto.h"

namespace app::detail {

namespace {

constexpr size_t kChunkBytes = 192U;
constexpr size_t kEncodedBytes = 256U;
constexpr size_t kShaBytes = 32U;
constexpr size_t kErrTextBytes = 12U; // "0x" + 8 位十六进制 + NUL，留一字节余量
// 非末行取完整 base64 编码组；额外一字节先容纳编码器 NUL，再用作换行。
constinit std::array<unsigned char, kChunkBytes> s_chunk{};
constinit std::array<unsigned char, kEncodedBytes + 1U> s_encoded{};
constinit std::array<char, kErrTextBytes> s_err_text{};

/**
 * @brief 返回 coredump 相关错误码的名字，未知码以十六进制显示
 * @param err: ESP-IDF 错误码
 * @return 名字或 "0x…" 文本；后者存放在 s_err_text，下次调用前有效
 * @note sdkconfig.defaults 关闭了 CONFIG_ESP_ERR_TO_NAME_LOOKUP，esp_err_to_name 对任何码（含 ESP_OK）都只返回
 *       "UNKNOWN ERROR"，HIL 无法区分校验结果，故在此列出本命令会遇到的码。仅 console REPL 任务调用。
 */
const char *errName(esp_err_t err) noexcept
{
    switch (err) {
    case ESP_OK:
        return "ESP_OK";
    case ESP_FAIL:
        return "ESP_FAIL";
    case ESP_ERR_NO_MEM:
        return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG:
        return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE:
        return "ESP_ERR_INVALID_STATE";
    case ESP_ERR_INVALID_SIZE:
        return "ESP_ERR_INVALID_SIZE";
    case ESP_ERR_NOT_FOUND:
        return "ESP_ERR_NOT_FOUND";
    case ESP_ERR_NOT_SUPPORTED:
        return "ESP_ERR_NOT_SUPPORTED";
    case ESP_ERR_INVALID_CRC:
        return "ESP_ERR_INVALID_CRC";
    default:
        (void)std::snprintf(s_err_text.data(), s_err_text.size(), "0x%" PRIx32,
                            static_cast<uint32_t>(err));
        return s_err_text.data();
    }
}

/**
 * @brief 打印校验通过的 ELF coredump 崩溃摘要
 * @retval 0 已输出摘要
 * @retval 非零 IDF 解析失败，已输出 ERR
 * @note 仅 console REPL 任务，可阻塞，非 ISR。
 */
int printSummary() noexcept
{
    esp_core_dump_summary_t summary{};
    const esp_err_t err = esp_core_dump_get_summary(&summary);
    if (err != ESP_OK) {
        return cli::fail("coredump summary: %s", errName(err));
    }
    // IDF 的任务名是固定 16 字节，按数组长度打印以覆盖未终止的名字。
    const std::span<const char> taskName{summary.exc_task};
    cli::outPrintf("task=%.*s PC=0x%08" PRIx32 "\n", static_cast<int>(taskName.size()),
                   taskName.data(), summary.exc_pc);
#if defined(CONFIG_IDF_TARGET_ARCH_XTENSA)
    cli::outPrintf("EXCCAUSE=0x%08" PRIx32 " EXCVADDR=0x%08" PRIx32 "\n", summary.ex_info.exc_cause,
                   summary.ex_info.exc_vaddr);

    const auto &backtrace = summary.exc_bt_info;
    const std::span<const uint32_t> pcs{backtrace.bt};
    const size_t depth = std::min<size_t>(backtrace.depth, pcs.size());
    cli::outPrintf("backtrace%s (%zu PCs, one per line):\n",
                   backtrace.corrupted ? " (partial)" : "", depth);
    for (const uint32_t pc : pcs.first(depth)) {
        cli::outPrintf("0x%08" PRIx32 "\n", pc);
    }
#endif
    return 0;
}

/**
 * @brief 显示 coredump 是否存在、原始镜像大小和 IDF 校验结果
 * @param argc: 参数个数，含 info 动词
 * @retval 0 查询成功（含空分区）
 * @retval 非零 参数、镜像或摘要错误，已输出 ERR
 * @note 仅 console REPL 任务，可读取 Flash 并阻塞，非 ISR。
 */
int cmdInfo(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: sys coredump info");
    }

    size_t address = 0U;
    size_t size = 0U;
    const esp_err_t image = esp_core_dump_image_get(&address, &size);
    // IDF 校验会先减去尾部 SHA-256，损坏的过短长度会导致无符号下溢。
    if ((image == ESP_OK) && (size < sizeof(uint32_t) + kShaBytes)) {
        cli::outPrintf("present=yes size=%zu image_check=skipped (invalid size)\n", size);
        return cli::fail("coredump check: %s", errName(ESP_ERR_INVALID_SIZE));
    }
    const esp_err_t check = esp_core_dump_image_check();
    const char *present = "unknown";
    if (image == ESP_OK) {
        present = "yes";
    } else if (image == ESP_ERR_NOT_FOUND) {
        present = "no";
    }
    cli::outPrintf("present=%s size=%zu image_check=%s\n", present, size, errName(check));
    if ((image == ESP_ERR_NOT_FOUND) && (check == ESP_ERR_NOT_FOUND)) {
        return 0;
    }
    if ((image != ESP_OK) || (check != ESP_OK)) {
        return cli::fail("coredump image: %s", errName(image != ESP_OK ? image : check));
    }
    return printSummary();
}

/**
 * @brief 逐片发送 coredump，只在整行之间释放输出锁并让出 CPU
 * @param partition: coredump 分区
 * @param size: IDF 读出的有效镜像长度（含头部和 IDF 校验和）
 * @param hash: 已启动的传输 SHA-256 上下文
 * @retval 0 数据行发送完毕
 * @retval 非零 读取、编码或哈希失败，已输出 ERR
 * @note 仅 console REPL 任务，可阻塞，非 ISR。
 */
int streamDump(const esp_partition_t &partition, size_t size, psa_hash_operation_t &hash) noexcept
{
    cli::outPrintf("\n===COREDUMP BEGIN size=%zu===\n", size);
    for (size_t offset = 0U; offset < size;) {
        const size_t length = std::min(s_chunk.size(), size - offset);
        const esp_err_t read = esp_partition_read(&partition, offset, s_chunk.data(), length);
        if (read != ESP_OK) {
            return cli::fail("coredump read at %zu: %s", offset, errName(read));
        }
        const psa_status_t hashed = psa_hash_update(&hash, s_chunk.data(), length);
        if (hashed != PSA_SUCCESS) {
            return cli::fail("coredump sha256 update: %" PRId32, hashed);
        }
        size_t encoded = 0U;
        const int result = mbedtls_base64_encode(s_encoded.data(), s_encoded.size(), &encoded,
                                                 s_chunk.data(), length);
        if (result != 0) {
            return cli::fail("coredump base64: %d", result);
        }
        s_encoded[encoded] = '\n';
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): 按 char 读取编码器生成的 ASCII。
        cli::outWrite(reinterpret_cast<const char *>(s_encoded.data()), encoded + 1U);
        offset += length;
        vTaskDelay(pdMS_TO_TICKS(5U));
    }
    return 0;
}

/**
 * @brief 在结束标记中输出原始镜像的 SHA-256
 * @param digest: 完整镜像的传输摘要
 * @note 仅 console REPL 任务，输出可阻塞，非 ISR。
 */
void printDigest(std::span<const unsigned char, kShaBytes> digest) noexcept
{
    constexpr std::string_view kHex{"0123456789abcdef"};
    constexpr size_t kHexBase = 16U;
    std::array<char, kShaBytes * 2U + 1U> hex{};
    size_t position = 0U;
    for (const auto byte : digest) {
        hex[position++] = kHex[byte / kHexBase];
        hex[position++] = kHex[byte % kHexBase];
    }
    cli::outPrintf("===COREDUMP END sha256=%s===\n", hex.data());
}

/**
 * @brief 导出原始 Flash coredump 及完整传输的 SHA-256
 * @param argc: 参数个数，含 dump 动词
 * @retval 0 已输出带结束标记的导出
 * @retval 非零 参数、分区读取、编码或哈希失败，已输出 ERR
 * @note 仅 console REPL 任务，可阻塞，非 ISR。
 */
int cmdDump(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: sys coredump dump");
    }
    size_t address = 0U;
    size_t size = 0U;
    const esp_err_t err = esp_core_dump_image_get(&address, &size);
    if (err != ESP_OK) {
        return cli::fail("coredump image: %s", errName(err));
    }
    const auto *partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                     ESP_PARTITION_SUBTYPE_DATA_COREDUMP, nullptr);
    if ((partition == nullptr) || (partition->address != address) || (size > partition->size)) {
        return cli::fail("coredump partition mismatch");
    }

    auto hash = psa_hash_operation_init();
    const psa_status_t setup = psa_hash_setup(&hash, PSA_ALG_SHA_256);
    if (setup != PSA_SUCCESS) {
        return cli::fail("coredump sha256 setup: %" PRId32, setup);
    }
    int result = streamDump(*partition, size, hash);
    std::array<unsigned char, kShaBytes> digest{};
    if (result == 0) {
        size_t digestSize = 0U;
        const psa_status_t finish =
            psa_hash_finish(&hash, digest.data(), digest.size(), &digestSize);
        if (finish == PSA_SUCCESS && digestSize == digest.size()) {
            printDigest(digest);
            return 0;
        }
        result = cli::fail("coredump sha256 finish: %" PRId32 " size=%zu", finish, digestSize);
    }
    const psa_status_t aborted = psa_hash_abort(&hash);
    if (aborted != PSA_SUCCESS) {
        return cli::fail("coredump sha256 abort: %" PRId32, aborted);
    }
    return result;
}

/**
 * @brief 接到明确确认后擦除 Flash coredump
 * @param argc: 参数个数，含 erase 动词
 * @param argv: 参数数组，第二项必须是 yes
 * @retval 0 擦除成功
 * @retval 非零 缺确认或擦除失败，已输出 ERR
 * @note 仅 console REPL 任务，Flash 擦除可阻塞，非 ISR。
 */
int cmdErase(void * /*ctx*/, int argc, char **argv) noexcept
{
    constexpr size_t kEraseArgs = 2U;
    if (argc != static_cast<int>(kEraseArgs) || argv == nullptr) {
        return cli::fail("usage: sys coredump erase yes");
    }
    const std::span<char *const> args{argv, kEraseArgs};
    if (args[1] == nullptr || std::string_view{args[1]} != "yes") {
        return cli::fail("usage: sys coredump erase yes");
    }
    const esp_err_t err = esp_core_dump_image_erase();
    return err == ESP_OK ? 0 : cli::fail("coredump erase: %s", errName(err));
}

constexpr std::array kCoreDumpVerbs{
    cli::Verb{"info", nullptr, "show coredump size and crash summary (default)", cmdInfo},
    cli::Verb{"dump", nullptr, "export raw coredump as base64 with SHA-256", cmdDump},
    cli::Verb{"erase", "yes", "erase the coredump partition", cmdErase},
};

} // namespace

int cmdCoreDump(void *ctx, int argc, char **argv) noexcept
{
    return cli::dispatch(kCoreDumpVerbs, ctx, argc, argv, "info");
}

} // namespace app::detail
