#pragma once

#include <cstddef>

/** @brief 填充确定性的测试随机字节。 @param buffer: 输出地址。 @param size: 输出字节数。 */
void esp_fill_random(void *buffer, size_t size);
