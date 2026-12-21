// 外置喇叭产测产品信息（SN / PN / 硬件版本）纯 C 校验、编解码与写一次语义。
// 无平台依赖、无堆、无 goto；供固件与主机单元测试共用。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IDENT_MAX_LEN          16U
#define IDENT_FORMAT_VERSION   0x83U
#define IDENT_FLAG_PROVISIONED (1U << 0)
#define IDENT_FLAG_UNAVAILABLE (1U << 1)
#define IDENT_HEADER_LEN       6U
#define IDENT_MAX_PAYLOAD_LEN  (IDENT_HEADER_LEN + 1U + 3U * IDENT_MAX_LEN)

#define IDENT_HELLO_EXT_VER   1U
#define IDENT_HELLO_EXT_LEN   34U
#define IDENT_HELLO_BASE_LEN  36U
#define IDENT_HELLO_TOTAL_LEN (IDENT_HELLO_BASE_LEN + IDENT_HELLO_EXT_LEN)

/** @brief 外置喇叭产品信息内存快照 */
typedef struct {
    bool available;
    bool provisioned;
    char sn[IDENT_MAX_LEN + 1U];
    char pn[IDENT_MAX_LEN + 1U];
    char hw[IDENT_MAX_LEN + 1U];
} ident_data_t;

/** @brief 一次性写入结果 */
typedef enum {
    IDENT_APPLY_WRITTEN = 0,
    IDENT_APPLY_MATCH,
    IDENT_APPLY_CONFLICT,
    IDENT_APPLY_UNAVAILABLE,
    IDENT_APPLY_INVALID,
    IDENT_APPLY_STORAGE_ERROR,
} ident_apply_result_t;

/** @brief 持久化后端回调（先写三字段并提交，再写 prov=1 并提交） */
typedef struct {
    bool (*write_fields)(void *ctx, const ident_data_t *req);
    bool (*write_prov)(void *ctx);
} ident_backend_t;

/**
 * @brief 校验 SN（1–16 位 ASCII [0-9A-Za-z]）
 * @param s: NUL 结尾字符串
 * @retval true 合法
 */
bool ident_valid_sn(const char *s);

/**
 * @brief 校验 PN（1–16 位 ASCII [0-9A-Za-z.-]）
 * @param s: NUL 结尾字符串
 * @retval true 合法
 */
bool ident_valid_pn(const char *s);

/**
 * @brief 校验硬件版本（1–16 位 ASCII [0-9A-Za-z.]）
 * @param s: NUL 结尾字符串
 * @retval true 合法
 */
bool ident_valid_hw(const char *s);

/**
 * @brief 将产品信息编码为 DBG1 0x57/0x58（及遥测 TLV）格式 0x83 载荷
 * @param id: 当前产品信息快照
 * @param out: 输出缓冲区
 * @param cap: 输出缓冲区容量
 * @retval 写入字节数，失败返回 0
 */
size_t ident_encode_payload(const ident_data_t *id, uint8_t *out, size_t cap);

/**
 * @brief 解码 DBG1 0x58 SET 请求载荷（忽略 flags 字节）
 * @param buf: 输入字节
 * @param len: 输入长度
 * @param out: 输出结构体（available=true, provisioned=false）
 * @param out_is_format_err: 非空时区分结构错误（true -> BAD_FRAME）与校验错误（false -> OUT_OF_RANGE）
 * @retval true 解码并校验通过
 */
bool ident_decode_request(const uint8_t *buf, size_t len, ident_data_t *out,
                          bool *out_is_format_err);

/**
 * @brief 执行写一次语义（未配置写入并最后置 prov；同值幂等；不同值冲突拒绝）
 * @param current: 当前内存快照，成功写入后更新
 * @param req: 已解码请求
 * @param backend: 持久化回调
 * @param ctx: 回调上下文
 * @retval ident_apply_result_t 结果枚举
 */
ident_apply_result_t ident_apply_write(ident_data_t *current, const ident_data_t *req,
                                       const ident_backend_t *backend, void *ctx);

/**
 * @brief 填充 0xB1 HELLO 基础载荷中的 serial[16]（已配置用 SN，否则回退 MAC 十六进制）
 * @param id: 当前产品信息快照
 * @param mac: 6 字节本机蓝牙 MAC
 * @param serial: 16 字节定长输出缓冲（不足补 0）
 */
void ident_fill_hello_serial(const ident_data_t *id, const uint8_t mac[6], char serial[16]);

/**
 * @brief 编码 0xB1 HELLO 尾部 34 B 扩展（ext_ver/flags/pn[16]/hw[16]）
 * @param id: 当前产品信息快照
 * @param out: 输出缓冲区
 * @param cap: 容量，至少 IDENT_HELLO_EXT_LEN
 * @retval 写入字节数（34），失败返回 0
 */
size_t ident_encode_hello_ext(const ident_data_t *id, uint8_t *out, size_t cap);

#ifdef __cplusplus
}
#endif
