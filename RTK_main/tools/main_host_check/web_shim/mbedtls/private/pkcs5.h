#pragma once

#include <cstddef>
#include <cstdint>

enum mbedtls_md_type_t { MBEDTLS_MD_SHA256 };

/** @brief 用主机 OpenSSL 验证实际 PBKDF2 字节格式。
 * @param md: 散列算法。 @param password: 密码字节。 @param plen: 密码长度。
 * @param salt: 盐字节。 @param slen: 盐长度。 @param iterations: 迭代次数。
 * @param outlen: 派生长度。 @param output: 派生输出。 @retval 0 成功，-1 失败。 */
int mbedtls_pkcs5_pbkdf2_hmac_ext(mbedtls_md_type_t md, const unsigned char *password, size_t plen,
                                  const unsigned char *salt, size_t slen, unsigned iterations,
                                  uint32_t outlen, unsigned char *output);
