#include "modules/web/WebPins.hpp"

#include <array>

#include "demux/TextWriter.hpp"
#include "web_proto/JsonParser.hpp"

namespace app::web_cfg {

board::pins::Status parsePinArgs(std::string_view args, board::pins::Items &items,
                                 bool &confirm) noexcept
{
    struct Fields {
        web::JsonMember pins{};
        web::JsonMember confirm{};
    } fields;
    const auto collect = [](void *ctx, const web::JsonMember &member) noexcept {
        auto &out = *static_cast<Fields *>(ctx);
        if (member.keyEscaped) {
            return false;
        }
        if (member.key == "pins" && out.pins.key.empty()) {
            out.pins = member;
            return true;
        }
        if (member.key == "confirm" && out.confirm.key.empty()) {
            out.confirm = member;
            return true;
        }
        return false;
    };
    if (web::scanFlatObject(args, {.rejectDuplicateKeys = false}, {}, collect, &fields) !=
            web::JsonParseStatus::kOk ||
        fields.pins.type != web::JsonType::kString ||
        fields.confirm.type != web::JsonType::kNumber ||
        (fields.confirm.value != "0" && fields.confirm.value != "1")) {
        return {board::pins::Error::kBadValue};
    }
    confirm = fields.confirm.value == "1";
    auto text = fields.pins.value;
    std::array<char, board::pins::kMaxText> scratch{};
    if (fields.pins.valueEscaped && !web::decodeJsonString(fields.pins.value, scratch, text)) {
        return {board::pins::Error::kBadValue};
    }
    return board::pins::parse(text, items);
}

size_t buildPinsFrame(uint16_t id, const board::pins::View &view, std::span<char> out) noexcept
{
    using namespace board::pins;
    // 字段名、状态名是固定文本，值只有布尔或整数，可直接写入帧缓冲。
    demux::text_writer::TextWriter writer{out};
    writer.literal(R"({"t":"factory.pins","id":)")
        .decimal(id)
        .literal(R"(,"state":")")
        .literal(stateName(view.record.state))
        .literal(R"(","applied":)")
        .literal(view.applied ? "true" : "false")
        .literal(R"(,"items":[)");
    bool first = true;
    for (size_t i = 0U; view.defaults != nullptr && i < kMaxItems; ++i) {
        if (!supported(*view.defaults, i)) {
            continue;
        }
        writer.literal(first ? R"({"f":)" : R"(,{"f":)").decimal(i + 1U).literal(R"(,"d":)");
        first = false;
        const int pin = gpio(*view.defaults, i);
        if (pin < 0) {
            writer.literal("-1");
        } else {
            writer.decimal(static_cast<size_t>(pin));
        }
        const auto saved = view.record.items[i];
        if (saved != kAbsent) {
            writer.literal(R"(,"v":)").decimal(saved - 1U);
        }
        writer.literal("}");
    }
    const size_t length = writer.literal("]}").finish();
    return length < out.size() ? length : 0U;
}

size_t buildPinsAck(uint16_t id, board::pins::Status status, std::span<char> out) noexcept
{
    using namespace board::pins;
    demux::text_writer::TextWriter writer{out};
    const bool success = status.error == Error::kNone;
    writer.literal(R"({"t":"ack","id":)")
        .decimal(id)
        .literal(R"(,"ok":)")
        .literal(success ? "true" : "false");
    if (!success) {
        writer.literal(R"(,"err":")").literal(errorName(status.error)).literal("\"");
    }
    if (status.function != 0U) {
        writer.literal(R"(,"f":)").decimal(status.function);
    }
    if (status.gpio >= 0) {
        writer.literal(R"(,"gpio":)").decimal(static_cast<size_t>(status.gpio));
    }
    const size_t length = writer.literal("}").finish();
    return length < out.size() ? length : 0U;
}

} // namespace app::web_cfg
