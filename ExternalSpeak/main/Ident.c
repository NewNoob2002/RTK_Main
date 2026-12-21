// 外置喇叭产测产品信息纯 C 校验、编解码与写一次状态机实现。
// 无平台依赖、无动态内存分配、无 goto。
#include "Ident.h"

#include <stdio.h>
#include <string.h>

static bool is_alnum_ascii(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static size_t bounded_len(const char *s, size_t max_len)
{
    size_t n = 0U;
    while (n < max_len && s[n] != '\0') {
        ++n;
    }
    return n;
}

static bool valid_field(const char *s, bool allow_dot, bool allow_dash)
{
    if (s == NULL) {
        return false;
    }
    const size_t len = bounded_len(s, IDENT_MAX_LEN + 1U);
    if (len == 0U || len > IDENT_MAX_LEN) {
        return false;
    }
    for (size_t i = 0U; i < len; ++i) {
        const char c = s[i];
        const bool ok = is_alnum_ascii(c) || (allow_dot && c == '.') || (allow_dash && c == '-');
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool ident_valid_sn(const char *s)
{
    return valid_field(s, false, false);
}

bool ident_valid_pn(const char *s)
{
    return valid_field(s, true, true);
}

bool ident_valid_hw(const char *s)
{
    return valid_field(s, true, false);
}

static uint16_t read_u16_le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

size_t ident_encode_payload(const ident_data_t *id, uint8_t *out, size_t cap)
{
    if (id == NULL || out == NULL) {
        return 0U;
    }
    uint8_t flags = 0U;
    size_t sn_len = 0U;
    size_t hw_len = 0U;
    size_t pn_len = 0U;
    if (!id->available) {
        flags |= IDENT_FLAG_UNAVAILABLE;
    } else if (id->provisioned) {
        if (!ident_valid_sn(id->sn) || !ident_valid_hw(id->hw) || !ident_valid_pn(id->pn)) {
            return 0U;
        }
        flags |= IDENT_FLAG_PROVISIONED;
        sn_len = strlen(id->sn);
        hw_len = strlen(id->hw);
        pn_len = strlen(id->pn);
    }
    const size_t need = IDENT_HEADER_LEN + sn_len + hw_len + 1U + pn_len;
    if (cap < need) {
        return 0U;
    }
    size_t pos = 0U;
    out[pos++] = IDENT_FORMAT_VERSION;
    out[pos++] = flags;
    out[pos++] = (uint8_t)sn_len;
    out[pos++] = (uint8_t)hw_len;
    out[pos++] = 0U; // reserved u16 LE
    out[pos++] = 0U;
    if (sn_len > 0U) {
        memcpy(out + pos, id->sn, sn_len);
        pos += sn_len;
    }
    if (hw_len > 0U) {
        memcpy(out + pos, id->hw, hw_len);
        pos += hw_len;
    }
    out[pos++] = (uint8_t)pn_len;
    if (pn_len > 0U) {
        memcpy(out + pos, id->pn, pn_len);
        pos += pn_len;
    }
    return pos;
}

bool ident_decode_request(const uint8_t *buf, size_t len, ident_data_t *out,
                          bool *out_is_format_err)
{
    if (out_is_format_err != NULL) {
        *out_is_format_err = true;
    }
    if (buf == NULL || out == NULL || len < IDENT_HEADER_LEN + 1U) {
        return false;
    }
    if (buf[0] != IDENT_FORMAT_VERSION || read_u16_le(buf + 4) != 0U) {
        return false;
    }
    const size_t sn_len = buf[2];
    const size_t hw_len = buf[3];
    if (sn_len > IDENT_MAX_LEN || hw_len > IDENT_MAX_LEN) {
        if (out_is_format_err != NULL) {
            *out_is_format_err = false;
        }
        return false;
    }
    const size_t pn_len_ofs = IDENT_HEADER_LEN + sn_len + hw_len;
    if (pn_len_ofs + 1U > len) {
        return false;
    }
    const size_t pn_len = buf[pn_len_ofs];
    if (pn_len > IDENT_MAX_LEN) {
        if (out_is_format_err != NULL) {
            *out_is_format_err = false;
        }
        return false;
    }
    if (len != pn_len_ofs + 1U + pn_len) {
        return false;
    }
    ident_data_t tmp = {0};
    tmp.available = true;
    tmp.provisioned = false;
    if (sn_len > 0U) {
        memcpy(tmp.sn, buf + IDENT_HEADER_LEN, sn_len);
    }
    if (hw_len > 0U) {
        memcpy(tmp.hw, buf + IDENT_HEADER_LEN + sn_len, hw_len);
    }
    if (pn_len > 0U) {
        memcpy(tmp.pn, buf + pn_len_ofs + 1U, pn_len);
    }
    if (!ident_valid_sn(tmp.sn) || !ident_valid_hw(tmp.hw) || !ident_valid_pn(tmp.pn)) {
        if (out_is_format_err != NULL) {
            *out_is_format_err = false;
        }
        return false;
    }
    *out = tmp;
    return true;
}

ident_apply_result_t ident_apply_write(ident_data_t *current, const ident_data_t *req,
                                       const ident_backend_t *backend, void *ctx)
{
    if (current == NULL || req == NULL || backend == NULL || backend->write_fields == NULL ||
        backend->write_prov == NULL) {
        return IDENT_APPLY_STORAGE_ERROR;
    }
    if (!current->available) {
        return IDENT_APPLY_UNAVAILABLE;
    }
    if (!ident_valid_sn(req->sn) || !ident_valid_hw(req->hw) || !ident_valid_pn(req->pn)) {
        return IDENT_APPLY_INVALID;
    }
    if (current->provisioned) {
        const bool same = strcmp(current->sn, req->sn) == 0 && strcmp(current->hw, req->hw) == 0 &&
                          strcmp(current->pn, req->pn) == 0;
        return same ? IDENT_APPLY_MATCH : IDENT_APPLY_CONFLICT;
    }
    if (!backend->write_fields(ctx, req)) {
        return IDENT_APPLY_STORAGE_ERROR;
    }
    if (!backend->write_prov(ctx)) {
        return IDENT_APPLY_STORAGE_ERROR;
    }
    current->provisioned = true;
    memcpy(current->sn, req->sn, sizeof(current->sn));
    memcpy(current->pn, req->pn, sizeof(current->pn));
    memcpy(current->hw, req->hw, sizeof(current->hw));
    return IDENT_APPLY_WRITTEN;
}

void ident_fill_hello_serial(const ident_data_t *id, const uint8_t mac[6], char serial[16])
{
    if (serial == NULL) {
        return;
    }
    memset(serial, 0, 16U);
    if (id != NULL && id->available && id->provisioned && ident_valid_sn(id->sn)) {
        memcpy(serial, id->sn, strlen(id->sn));
        return;
    }
    if (mac == NULL) {
        return;
    }
    char hex[13];
    (void)snprintf(hex, sizeof(hex), "%02X%02X%02X%02X%02X%02X", (unsigned)mac[0], (unsigned)mac[1],
                   (unsigned)mac[2], (unsigned)mac[3], (unsigned)mac[4], (unsigned)mac[5]);
    memcpy(serial, hex, 12U);
}

size_t ident_encode_hello_ext(const ident_data_t *id, uint8_t *out, size_t cap)
{
    if (out == NULL || cap < IDENT_HELLO_EXT_LEN) {
        return 0U;
    }
    memset(out, 0, IDENT_HELLO_EXT_LEN);
    out[0] = IDENT_HELLO_EXT_VER;
    if (id != NULL && id->available && id->provisioned) {
        out[1] = IDENT_FLAG_PROVISIONED;
        const size_t pn_len = bounded_len(id->pn, IDENT_MAX_LEN);
        const size_t hw_len = bounded_len(id->hw, IDENT_MAX_LEN);
        if (pn_len > 0U) {
            memcpy(out + 2, id->pn, pn_len);
        }
        if (hw_len > 0U) {
            memcpy(out + 18, id->hw, hw_len);
        }
    }
    return IDENT_HELLO_EXT_LEN;
}
