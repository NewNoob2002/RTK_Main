#pragma once

#include <cstddef>

/** @brief 擦除测试缓冲区。 @param buffer: 待擦地址。 @param size: 字节数。 */
void mbedtls_platform_zeroize(void *buffer, size_t size);
