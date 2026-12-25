#pragma once

#include <cstdint>
#include <span>
#include <string_view>

#include "board/PinOverride.hpp"

namespace app::web_cfg {

/** @brief 解析 WebSocket 命令参数。 @param args: 单层 JSON 对象。 @param[out] items: 覆盖集合。 @param[out] confirm: 绑带脚确认。 @return 参数或引脚格式校验结果。 */
[[nodiscard]] board::pins::Status parsePinArgs(std::string_view args, board::pins::Items &items,
                                               bool &confirm) noexcept;
/** @brief 编码已保存覆盖和本次引脚套用状态。 @param id: 请求编号。 @param view: 覆盖与默认值。 @param[out] out: 帧缓冲。 @return 帧长，失败为零。 */
[[nodiscard]] size_t buildPinsFrame(uint16_t id, const board::pins::View &view,
                                    std::span<char> out) noexcept;
/** @brief 编码覆盖写入回执。 @param id: 请求编号。 @param status: 校验及写入结果。 @param[out] out: 帧缓冲。 @return 帧长，失败为零。 */
[[nodiscard]] size_t buildPinsAck(uint16_t id, board::pins::Status status,
                                  std::span<char> out) noexcept;

} // namespace app::web_cfg
