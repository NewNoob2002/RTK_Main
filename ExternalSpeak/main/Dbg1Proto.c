// ExternalSpeak DBG1 协议子集编解码与流式分帧实现。
// 无动态内存分配，供固件控制任务与主机单元测试共用。
#include "Dbg1Proto.h"

#include <string.h>

static const uint8_t s_magic[4] = {'D', 'B', 'G', '1'};

static uint16_t read_u16_le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void write_u16_le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void write_u32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

uint32_t dbg1_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFUL;
    for (size_t i = 0U; i < len; ++i) {
        crc ^= (uint32_t)data[i];
        for (unsigned bit = 0U; bit < 8U; ++bit) {
            const uint32_t mask = (uint32_t)(-(int32_t)(crc & 1UL));
            crc = (crc >> 1) ^ (0xEDB88320UL & mask);
        }
    }
    return ~crc;
}

void dbg1_parser_init(dbg1_parser_t *parser)
{
    if (parser != NULL) {
        parser->len = 0U;
        parser->expected = 0U;
    }
}

static void flush_bypass_one(dbg1_parser_t *parser, dbg1_bypass_cb_t on_bypass, void *ctx)
{
    if (parser->len == 0U) {
        return;
    }
    if (on_bypass != NULL) {
        on_bypass(parser->buf[0], ctx);
    }
    --parser->len;
    if (parser->len > 0U) {
        memmove(parser->buf, parser->buf + 1, parser->len);
    }
    parser->expected = 0U;
}

static bool header_valid(const uint8_t *buf, size_t *out_expected)
{
    if (buf[4] != DBG1_VERSION_MAJOR || buf[5] != DBG1_VERSION_MINOR) {
        return false;
    }
    if (read_u16_le(buf + 14) != 0U) {
        return false;
    }
    const uint16_t payload_len = read_u16_le(buf + 12);
    if (payload_len > DBG1_MAX_PAYLOAD) {
        return false;
    }
    *out_expected = DBG1_HEADER_SIZE + (size_t)payload_len + DBG1_CRC_SIZE;
    return true;
}

static void resync_buffer(dbg1_parser_t *parser, dbg1_bypass_cb_t on_bypass, void *ctx)
{
    while (parser->len > 0U) {
        const size_t prefix = parser->len < 4U ? parser->len : 4U;
        if (memcmp(parser->buf, s_magic, prefix) != 0) {
            flush_bypass_one(parser, on_bypass, ctx);
            continue;
        }
        if (parser->len < DBG1_HEADER_SIZE) {
            parser->expected = 0U;
            return;
        }
        size_t expected = 0U;
        if (!header_valid(parser->buf, &expected)) {
            flush_bypass_one(parser, on_bypass, ctx);
            continue;
        }
        parser->expected = expected;
        return;
    }
}

void dbg1_parser_feed(dbg1_parser_t *parser, const uint8_t *data, size_t len,
                      dbg1_frame_cb_t on_frame, dbg1_bypass_cb_t on_bypass, void *ctx)
{
    if (parser == NULL || data == NULL) {
        return;
    }
    for (size_t i = 0U; i < len; ++i) {
        const uint8_t byte = data[i];
        if (parser->len == 0U && byte != s_magic[0]) {
            if (on_bypass != NULL) {
                on_bypass(byte, ctx);
            }
            continue;
        }
        if (parser->len >= sizeof(parser->buf)) {
            flush_bypass_one(parser, on_bypass, ctx);
            resync_buffer(parser, on_bypass, ctx);
        }
        parser->buf[parser->len++] = byte;

        if (parser->len <= 4U) {
            if (byte != s_magic[parser->len - 1U]) {
                flush_bypass_one(parser, on_bypass, ctx);
                resync_buffer(parser, on_bypass, ctx);
            }
            continue;
        }
        if (parser->len == DBG1_HEADER_SIZE) {
            size_t expected = 0U;
            if (!header_valid(parser->buf, &expected)) {
                flush_bypass_one(parser, on_bypass, ctx);
                resync_buffer(parser, on_bypass, ctx);
                continue;
            }
            parser->expected = expected;
        }
        while (parser->expected != 0U && parser->len >= parser->expected) {
            const size_t consumed = parser->expected;
            const size_t crc_off = consumed - DBG1_CRC_SIZE;
            const uint32_t expected_crc = read_u32_le(parser->buf + crc_off);
            if (dbg1_crc32(parser->buf, crc_off) == expected_crc) {
                dbg1_frame_t frame;
                frame.command = parser->buf[6];
                frame.flags = parser->buf[7];
                frame.sequence = read_u32_le(parser->buf + 8);
                frame.length = read_u16_le(parser->buf + 12);
                if (frame.length > 0U) {
                    memcpy(frame.payload, parser->buf + DBG1_HEADER_SIZE, frame.length);
                }
                const size_t remain = parser->len - consumed;
                if (remain > 0U) {
                    memmove(parser->buf, parser->buf + consumed, remain);
                }
                parser->len = remain;
                parser->expected = 0U;
                if (on_frame != NULL) {
                    on_frame(&frame, ctx);
                }
                if (parser->len > 0U) {
                    resync_buffer(parser, on_bypass, ctx);
                }
            } else {
                flush_bypass_one(parser, on_bypass, ctx);
                resync_buffer(parser, on_bypass, ctx);
            }
        }
    }
}

static size_t encode_frame(uint8_t *out, size_t cap, uint8_t cmd, uint8_t flags, uint32_t seq,
                           const uint8_t *payload, size_t payload_len)
{
    if (out == NULL || payload_len > DBG1_MAX_PAYLOAD) {
        return 0U;
    }
    const size_t total = DBG1_HEADER_SIZE + payload_len + DBG1_CRC_SIZE;
    if (cap < total) {
        return 0U;
    }
    memcpy(out, s_magic, 4U);
    out[4] = DBG1_VERSION_MAJOR;
    out[5] = DBG1_VERSION_MINOR;
    out[6] = cmd;
    out[7] = flags;
    write_u32_le(out + 8, seq);
    write_u16_le(out + 12, (uint16_t)payload_len);
    write_u16_le(out + 14, 0U);
    if (payload_len > 0U && payload != NULL) {
        memcpy(out + DBG1_HEADER_SIZE, payload, payload_len);
    }
    const uint32_t crc = dbg1_crc32(out, DBG1_HEADER_SIZE + payload_len);
    write_u32_le(out + DBG1_HEADER_SIZE + payload_len, crc);
    return total;
}

size_t dbg1_encode_response(uint8_t *out, size_t cap, uint8_t cmd, uint32_t seq, uint16_t status,
                            const uint8_t *body, size_t body_len)
{
    uint8_t payload[DBG1_MAX_PAYLOAD];
    if (status != DBG1_STATUS_OK) {
        body_len = 0U;
    }
    if (2U + body_len > sizeof(payload)) {
        return 0U;
    }
    write_u16_le(payload, status);
    if (body_len > 0U && body != NULL) {
        memcpy(payload + 2, body, body_len);
    }
    const uint8_t flags =
        (status == DBG1_STATUS_OK) ? DBG1_FLAG_RESPONSE : DBG1_FLAG_ERROR_RESPONSE;
    return encode_frame(out, cap, cmd, flags, seq, payload, 2U + body_len);
}

size_t dbg1_encode_event(uint8_t *out, size_t cap, uint8_t cmd, uint32_t seq, const uint8_t *body,
                         size_t body_len)
{
    return encode_frame(out, cap, cmd, DBG1_FLAG_EVENT, seq, body, body_len);
}

size_t dbg1_encode_hello(uint8_t *out, size_t cap, uint32_t capabilities, const char *product_id)
{
    const size_t id_len = (product_id != NULL) ? strlen(product_id) : 0U;
    if (id_len > 32U) {
        return 0U;
    }
    const size_t need = (id_len > 0U) ? (11U + id_len) : 10U;
    if (out == NULL || cap < need) {
        return 0U;
    }
    out[0] = DBG1_VERSION_MAJOR;
    out[1] = DBG1_VERSION_MINOR;
    write_u16_le(out + 2, DBG1_MAX_PAYLOAD);
    write_u32_le(out + 4, capabilities);
    write_u16_le(out + 8, 1U); // telemetry_version
    if (id_len > 0U) {
        out[10] = (uint8_t)id_len;
        memcpy(out + 11, product_id, id_len);
    }
    return need;
}

static bool tlv_append(uint8_t *out, size_t cap, size_t *pos, uint8_t tag, const uint8_t *val,
                       size_t val_len)
{
    if (val_len > 255U || *pos + 2U + val_len > cap) {
        return false;
    }
    out[(*pos)++] = tag;
    out[(*pos)++] = (uint8_t)val_len;
    if (val_len > 0U) {
        memcpy(out + *pos, val, val_len);
        *pos += val_len;
    }
    return true;
}

static bool tlv_append_u32(uint8_t *out, size_t cap, size_t *pos, uint8_t tag, uint32_t value)
{
    uint8_t b[4];
    write_u32_le(b, value);
    return tlv_append(out, cap, pos, tag, b, sizeof(b));
}

size_t dbg1_encode_telemetry(uint8_t *out, size_t cap, const dbg1_telemetry_snapshot_t *snap)
{
    if (out == NULL || snap == NULL) {
        return 0U;
    }
    size_t pos = 0U;
    if (!tlv_append_u32(out, cap, &pos, DBG1_TAG_UPTIME_MS, snap->uptime_ms) ||
        !tlv_append_u32(out, cap, &pos, DBG1_TAG_LAST_RESET_CAUSE, snap->reset_cause)) {
        return 0U;
    }

    const uint8_t speaker[5] = {
        snap->mode, snap->tone, snap->test_tone, snap->volume, snap->audio_ready ? 1U : 0U,
    };
    if (!tlv_append(out, cap, &pos, DBG1_TAG_SPEAKER_STATE, speaker, sizeof(speaker))) {
        return 0U;
    }

    uint8_t power[10];
    write_u32_le(power + 0, (uint32_t)snap->on_mv);
    write_u32_le(power + 4, (uint32_t)snap->battery_mv);
    power[8] = snap->battery_pct;
    power[9] = (uint8_t)((snap->usb_present ? 1U : 0U) | (snap->charging ? 2U : 0U));
    if (!tlv_append(out, cap, &pos, DBG1_TAG_POWER_STATUS, power, sizeof(power))) {
        return 0U;
    }

    if (snap->has_bt_identity) {
        uint8_t ident[7U + DBG1_BT_NAME_MAX];
        size_t name_len = strlen(snap->local_name);
        if (name_len > DBG1_BT_NAME_MAX) {
            name_len = DBG1_BT_NAME_MAX;
        }
        memcpy(ident, snap->local_mac, 6U);
        ident[6] = (uint8_t)name_len;
        if (name_len > 0U) {
            memcpy(ident + 7, snap->local_name, name_len);
        }
        if (!tlv_append(out, cap, &pos, DBG1_TAG_BT_IDENTITY, ident, 7U + name_len)) {
            return 0U;
        }
    }

    uint8_t link[44];
    memset(link, 0, sizeof(link));
    link[0] = snap->spp_connected ? 1U : 0U;
    link[1] = snap->rc_state;
    link[2] = snap->has_target ? 1U : 0U;
    link[3] = snap->seen_status ? 1U : 0U;
    memcpy(link + 4, snap->target_mac, 6U);
    write_u32_le(link + 12, snap->attempts);
    write_u32_le(link + 16, snap->sdp_queries);
    write_u32_le(link + 20, snap->failures);
    write_u32_le(link + 24, snap->connects);
    write_u32_le(link + 28, snap->disconnects);
    write_u32_le(link + 32, snap->next_attempt_ms);
    write_u32_le(link + 36, snap->last_status_age_ms);
    write_u32_le(link + 40, snap->control_drops);
    if (!tlv_append(out, cap, &pos, DBG1_TAG_BT_LINK, link, sizeof(link))) {
        return 0U;
    }

    if (snap->firmware_version != NULL && snap->firmware_version[0] != '\0') {
        uint8_t ver[1U + 32U];
        size_t vlen = strlen(snap->firmware_version);
        if (vlen > 32U) {
            vlen = 32U;
        }
        ver[0] = (uint8_t)vlen;
        memcpy(ver + 1, snap->firmware_version, vlen);
        if (!tlv_append(out, cap, &pos, DBG1_TAG_FIRMWARE_VERSION, ver, 1U + vlen)) {
            return 0U;
        }
    }

    const uint8_t scan[2] = {snap->scanning ? 1U : 0U, snap->scan_count};
    if (!tlv_append(out, cap, &pos, DBG1_TAG_SCAN_STATE, scan, sizeof(scan))) {
        return 0U;
    }

    if (snap->has_product_identity) {
        uint8_t ident[IDENT_MAX_PAYLOAD_LEN];
        const size_t ident_len = ident_encode_payload(&snap->ident, ident, sizeof(ident));
        if (ident_len == 0U ||
            !tlv_append(out, cap, &pos, DBG1_TAG_PRODUCT_IDENTITY, ident, ident_len)) {
            return 0U;
        }
    }
    return pos;
}

typedef struct {
    uint16_t key;
    const char *name;
    uint32_t min_val;
    uint32_t max_val;
    uint32_t default_val;
    uint32_t current_val;
} config_entry_t;

size_t dbg1_encode_config_list(uint8_t *out, size_t cap, uint8_t start,
                               const dbg1_config_values_t *values)
{
    if (out == NULL || values == NULL || cap < 2U) {
        return 0U;
    }
    const config_entry_t entries[3] = {
        {DBG1_CONFIG_KEY_VOLUME, "audio.volume", 0U, 100U, values->default_volume, values->volume},
        {DBG1_CONFIG_KEY_PROMPT_ENABLE, "prompt.enable", 0U, 1U, values->default_prompt_enable,
         values->prompt_enable},
        {DBG1_CONFIG_KEY_PROMPT_VOLUME, "prompt.volume", 0U, 100U, values->default_prompt_volume,
         values->prompt_volume},
    };
    const uint8_t total = (uint8_t)(sizeof(entries) / sizeof(entries[0]));
    out[0] = total;
    out[1] = 0U;
    if (start >= total) {
        return 2U;
    }
    size_t pos = 2U;
    uint8_t count = 0U;
    for (uint8_t i = start; i < total; ++i) {
        const size_t name_len = strlen(entries[i].name);
        const size_t need = 22U + name_len;
        if (pos + need > cap) {
            break;
        }
        uint8_t *e = out + pos;
        write_u16_le(e + 0, entries[i].key);
        e[2] = 0U; // ValueI32
        e[3] = 7U; // readable | writable | persistent
        write_u32_le(e + 4, entries[i].min_val);
        write_u32_le(e + 8, entries[i].max_val);
        write_u32_le(e + 12, entries[i].default_val);
        write_u32_le(e + 16, entries[i].current_val);
        e[20] = 0U; // UnitNone
        e[21] = (uint8_t)name_len;
        memcpy(e + 22, entries[i].name, name_len);
        pos += need;
        ++count;
    }
    out[1] = count;
    return pos;
}

bool dbg1_config_validate(uint16_t key, int32_t value, uint16_t *out_status)
{
    uint16_t st = DBG1_STATUS_OK;
    bool ok = false;
    switch (key) {
    case DBG1_CONFIG_KEY_VOLUME:
    case DBG1_CONFIG_KEY_PROMPT_VOLUME:
        ok = value >= 0 && value <= 100;
        st = ok ? DBG1_STATUS_OK : DBG1_STATUS_OUT_OF_RANGE;
        break;
    case DBG1_CONFIG_KEY_PROMPT_ENABLE:
        ok = value >= 0 && value <= 1;
        st = ok ? DBG1_STATUS_OK : DBG1_STATUS_OUT_OF_RANGE;
        break;
    default:
        st = DBG1_STATUS_UNKNOWN_KEY;
        break;
    }
    if (out_status != NULL) {
        *out_status = st;
    }
    return ok;
}

static size_t bounded_strlen(const char *s, size_t max_len)
{
    size_t n = 0U;
    while (n < max_len && s[n] != '\0') {
        ++n;
    }
    return n;
}

size_t dbg1_encode_scan_results(uint8_t *out, size_t cap, bool scanning,
                                const dbg1_scan_entry_t *entries, uint8_t total, uint8_t start)
{
    if (out == NULL || cap < 3U) {
        return 0U;
    }
    out[0] = scanning ? 1U : 0U;
    out[1] = total;
    out[2] = 0U;
    if (start >= total || entries == NULL) {
        return 3U;
    }
    size_t pos = 3U;
    uint8_t count = 0U;
    for (uint8_t i = start; i < total; ++i) {
        size_t nlen = bounded_strlen(entries[i].name, DBG1_SCAN_NAME_MAX);
        const size_t entry_len = 8U + nlen;
        if (pos + entry_len > cap) {
            break;
        }
        memcpy(out + pos, entries[i].mac, 6U);
        out[pos + 6] = (uint8_t)entries[i].rssi;
        out[pos + 7] = (uint8_t)nlen;
        if (nlen > 0U) {
            memcpy(out + pos + 8, entries[i].name, nlen);
        }
        pos += entry_len;
        ++count;
    }
    out[2] = count;
    return pos;
}

bool dbg1_valid_mac(const uint8_t mac[6])
{
    if (mac == NULL) {
        return false;
    }
    static const uint8_t zero[6] = {0};
    static const uint8_t bcast[6] = {0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU};
    return memcmp(mac, zero, sizeof(zero)) != 0 && memcmp(mac, bcast, sizeof(bcast)) != 0;
}
