// ExternalSpeak 产品信息（SN/PN/硬件版本）校验、DBG1 0x57/0x58 编解码、写一次语义与 0xB1 HELLO 70 B 扩展主机测试。
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "DevProtoAlarmV2.h"
#include "DevProtoFrame.h"
#include "Ident.h"

typedef struct {
    bool fields_ok;
    bool prov_ok;
    int fields_calls;
    int prov_calls;
    ident_data_t saved;
    int seq[4];
    int seq_len;
} fake_backend_t;

static bool fake_write_fields(void *raw_ctx, const ident_data_t *req)
{
    fake_backend_t *ctx = (fake_backend_t *)raw_ctx;
    ctx->fields_calls++;
    ctx->seq[ctx->seq_len++] = 1;
    if (!ctx->fields_ok) {
        return false;
    }
    ctx->saved = *req;
    return true;
}

static bool fake_write_prov(void *raw_ctx)
{
    fake_backend_t *ctx = (fake_backend_t *)raw_ctx;
    ctx->prov_calls++;
    ctx->seq[ctx->seq_len++] = 2;
    return ctx->prov_ok;
}

static void test_validation(void)
{
    assert(ident_valid_sn("A"));
    assert(ident_valid_sn("0123456789abcdef")); // 16 B
    assert(!ident_valid_sn(""));
    assert(!ident_valid_sn("0123456789abcdefg")); // 17 B
    assert(!ident_valid_sn("SPK-01"));
    assert(!ident_valid_sn("SPK.01"));
    assert(!ident_valid_sn("SPK 01"));
    assert(!ident_valid_sn(NULL));

    assert(ident_valid_pn("A"));
    assert(ident_valid_pn("P2-SPK.01-RevA12")); // 16 B
    assert(!ident_valid_pn(""));
    assert(!ident_valid_pn("P2-SPK.01-RevA123")); // 17 B
    assert(!ident_valid_pn("P2_SPK"));
    assert(!ident_valid_pn("P2 SPK"));

    assert(ident_valid_hw("1"));
    assert(ident_valid_hw("V1.0.2.3.4.5.6.7")); // 16 B
    assert(!ident_valid_hw(""));
    assert(!ident_valid_hw("V1.0.2.3.4.5.6.78")); // 17 B
    assert(!ident_valid_hw("V1-0"));
}

static void test_payload_codec(void)
{
    uint8_t buf[IDENT_MAX_PAYLOAD_LEN];

    // 未配置但分区可用
    ident_data_t unprov = {.available = true, .provisioned = false};
    assert(ident_encode_payload(&unprov, buf, sizeof(buf)) == 7U);
    assert(buf[0] == 0x83U && buf[1] == 0U && buf[2] == 0U && buf[3] == 0U && buf[4] == 0U &&
           buf[5] == 0U && buf[6] == 0U);

    // 分区缺失（不可配置）
    ident_data_t unavail = {.available = false, .provisioned = false};
    assert(ident_encode_payload(&unavail, buf, sizeof(buf)) == 7U);
    assert(buf[0] == 0x83U && buf[1] == IDENT_FLAG_UNAVAILABLE);

    // 满长 16/16/16 编码与解码往返（flags 字节忽略）
    ident_data_t full = {
        .available = true,
        .provisioned = true,
        .sn = "0123456789ABCDEF",
        .hw = "V1.2.3.4.5.6.7.8",
        .pn = "P2-BUZ.1234-ABCD",
    };
    const size_t n = ident_encode_payload(&full, buf, sizeof(buf));
    assert(n == IDENT_MAX_PAYLOAD_LEN);
    assert(buf[0] == 0x83U && buf[1] == IDENT_FLAG_PROVISIONED);
    assert(buf[2] == 16U && buf[3] == 16U && buf[4] == 0U && buf[5] == 0U);
    assert(memcmp(buf + 6, full.sn, 16U) == 0);
    assert(memcmp(buf + 22, full.hw, 16U) == 0);
    assert(buf[38] == 16U);
    assert(memcmp(buf + 39, full.pn, 16U) == 0);

    // 构造 SET 请求（flags 置 0xFF 验证被忽略）
    buf[1] = 0xFFU;
    ident_data_t decoded = {0};
    bool is_fmt = false;
    assert(ident_decode_request(buf, n, &decoded, &is_fmt));
    assert(strcmp(decoded.sn, full.sn) == 0);
    assert(strcmp(decoded.hw, full.hw) == 0);
    assert(strcmp(decoded.pn, full.pn) == 0);

    // 格式错误：短包、坏 format、非零 reserved、尾随字节
    assert(!ident_decode_request(buf, 6U, &decoded, &is_fmt) && is_fmt);
    buf[0] = 0x03U;
    assert(!ident_decode_request(buf, n, &decoded, &is_fmt) && is_fmt);
    buf[0] = 0x83U;
    buf[4] = 1U;
    assert(!ident_decode_request(buf, n, &decoded, &is_fmt) && is_fmt);
    buf[4] = 0U;
    assert(!ident_decode_request(buf, n - 1U, &decoded, &is_fmt) && is_fmt);

    // 校验错误：SN 含 '-'
    uint8_t bad[16] = {0x83U, 0U, 3U, 2U, 0U, 0U, 'A', '-', 'B', 'V', '1', 2U, 'P', '1'};
    assert(!ident_decode_request(bad, 14U, &decoded, &is_fmt) && !is_fmt);

    // 缓冲不足
    assert(ident_encode_payload(&full, buf, n - 1U) == 0U);
}

static void test_write_once_and_atomicity(void)
{
    const ident_backend_t backend = {
        .write_fields = fake_write_fields,
        .write_prov = fake_write_prov,
    };
    const ident_data_t req = {
        .available = true,
        .sn = "SPK202601",
        .pn = "P2-SPK-01",
        .hw = "V1.0",
    };

    // 分区缺失：拒绝写入且不调用后端
    ident_data_t unavail = {.available = false};
    fake_backend_t ctx = {.fields_ok = true, .prov_ok = true};
    assert(ident_apply_write(&unavail, &req, &backend, &ctx) == IDENT_APPLY_UNAVAILABLE);
    assert(ctx.fields_calls == 0 && ctx.prov_calls == 0);

    // 字段写入失败：不置 prov，状态保持未配置
    ident_data_t cur = {.available = true, .provisioned = false};
    ctx = (fake_backend_t){.fields_ok = false, .prov_ok = true};
    assert(ident_apply_write(&cur, &req, &backend, &ctx) == IDENT_APPLY_STORAGE_ERROR);
    assert(ctx.fields_calls == 1 && ctx.prov_calls == 0 && !cur.provisioned);

    // prov 写入失败：状态仍保持未配置（不出现已置 prov 字段不全）
    ctx = (fake_backend_t){.fields_ok = true, .prov_ok = false};
    assert(ident_apply_write(&cur, &req, &backend, &ctx) == IDENT_APPLY_STORAGE_ERROR);
    assert(ctx.fields_calls == 1 && ctx.prov_calls == 1 && !cur.provisioned);

    // 正常首次写入：先写字段再置 prov
    ctx = (fake_backend_t){.fields_ok = true, .prov_ok = true};
    assert(ident_apply_write(&cur, &req, &backend, &ctx) == IDENT_APPLY_WRITTEN);
    assert(cur.provisioned && ctx.seq_len == 2 && ctx.seq[0] == 1 && ctx.seq[1] == 2);
    assert(strcmp(cur.sn, req.sn) == 0 && strcmp(cur.pn, req.pn) == 0 &&
           strcmp(cur.hw, req.hw) == 0);

    // 同值幂等：不重写 NVS
    ctx = (fake_backend_t){.fields_ok = true, .prov_ok = true};
    assert(ident_apply_write(&cur, &req, &backend, &ctx) == IDENT_APPLY_MATCH);
    assert(ctx.fields_calls == 0 && ctx.prov_calls == 0);

    // 冲突拒绝：原值不变
    ident_data_t diff = req;
    strcpy(diff.pn, "P2-SPK-02");
    assert(ident_apply_write(&cur, &diff, &backend, &ctx) == IDENT_APPLY_CONFLICT);
    assert(strcmp(cur.pn, "P2-SPK-01") == 0 && ctx.fields_calls == 0);

    // 非法输入
    ident_data_t bad = req;
    strcpy(bad.hw, "V1-0");
    ident_data_t fresh = {.available = true};
    assert(ident_apply_write(&fresh, &bad, &backend, &ctx) == IDENT_APPLY_INVALID);
    assert(!fresh.provisioned);
}

static void test_hello_ext_70_bytes(void)
{
    const uint8_t mac[6] = {0xAA, 0xBB, 0xCC, 0x11, 0x22, 0x33};
    ident_data_t prov = {
        .available = true,
        .provisioned = true,
        .sn = "SPK0009",
        .pn = "P2-BUZ-1.0",
        .hw = "V1.0",
    };

    // 先验证基础 36 B 与原编码逐字节一致，再追加 34 B 扩展构成 70 B
    spk_hello_t base_only = {.version = 2, .device = 1, .caps = 0x0171, .tone_count = 4};
    memcpy(base_only.fw, "1.0.0", 5U);
    ident_fill_hello_serial(&prov, mac, base_only.serial);
    assert(memcmp(base_only.serial, "SPK0009\0\0\0\0\0\0\0\0\0", 16U) == 0);

    uint8_t base36[SPK_HELLO_LEN];
    uint8_t full70[IDENT_HELLO_TOTAL_LEN];
    assert(spk_encode_hello(&base_only, base36, sizeof(base36)) == SPK_HELLO_LEN);
    assert(spk_encode_hello(&base_only, full70, SPK_HELLO_LEN) == SPK_HELLO_LEN);
    assert(ident_encode_hello_ext(&prov, full70 + SPK_HELLO_LEN, IDENT_HELLO_EXT_LEN) ==
           IDENT_HELLO_EXT_LEN);
    assert(memcmp(full70, base36, SPK_HELLO_LEN) == 0);
    assert(full70[36] == 1U && full70[37] == 1U);
    assert(memcmp(full70 + 38, "P2-BUZ-1.0\0\0\0\0\0\0", 16U) == 0);
    assert(memcmp(full70 + 54, "V1.0\0\0\0\0\0\0\0\0\0\0\0\0", 16U) == 0);

    // 70 B 帧头/CRC 编码正常
    uint8_t wire[DEV_PROTO_HEADER_LEN + IDENT_HELLO_TOTAL_LEN + DEV_PROTO_CRC_LEN];
    assert(spk_frame(wire, sizeof(wire), SPK_HELLO, DEV_PROTO_SENDER_ALARM, DEV_PROTO_TYPE_PUSH,
                     full70, sizeof(full70)) == sizeof(wire));

    // 分区缺失：serial 回退 MAC 十六进制，扩展 flags=0，pn/hw 全 0
    ident_data_t unavail = {.available = false, .provisioned = true, .sn = "IGNORED"};
    char mac_serial[16];
    ident_fill_hello_serial(&unavail, mac, mac_serial);
    assert(memcmp(mac_serial, "AABBCC112233\0\0\0\0", 16U) == 0);
    uint8_t ext[IDENT_HELLO_EXT_LEN];
    assert(ident_encode_hello_ext(&unavail, ext, sizeof(ext)) == IDENT_HELLO_EXT_LEN);
    assert(ext[0] == 1U && ext[1] == 0U);
    for (size_t i = 2U; i < IDENT_HELLO_EXT_LEN; ++i) {
        assert(ext[i] == 0U);
    }
}

int main(void)
{
    test_validation();
    test_payload_codec();
    test_write_once_and_atomicity();
    test_hello_ext_70_bytes();
    printf("IdentTest PASS\n");
    return 0;
}
