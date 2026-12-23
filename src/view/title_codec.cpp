// SPDX-License-Identifier: AGPL-3.0-only
#include "wire_ids.hpp"
#include <stdexcept>

namespace circuit::server {

Bytes Wire::title_text(TitlePart part, const protocol::nbt::Tag& text) const {
    std::int32_t id;
    switch (part) {
    case TitlePart::title: id = id_->title; break;
    case TitlePart::subtitle: id = id_->subtitle; break;
    case TitlePart::actionbar: id = id_->actionbar; break;
    default: throw std::invalid_argument("invalid title channel");
    }
    protocol::Writer fields;
    protocol::nbt::write_network(fields, text);
    return packet(id, fields);
}

Bytes Wire::title_times(std::int32_t fade_in, std::int32_t stay, std::int32_t fade_out) const {
    protocol::Writer fields;
    fields.i32(fade_in).i32(stay).i32(fade_out);
    return packet(id_->title_times, fields);
}

Bytes Wire::show_dialog(std::int32_t index) const {
    if (id_->show_dialog < 0 || index < 0 || index == INT32_MAX)
        throw std::invalid_argument("invalid dialog reference");
    protocol::Writer fields;
    fields.varint(index + 1);
    return packet(id_->show_dialog, fields);
}

Bytes Wire::show_dialog(const protocol::nbt::Tag& definition) const {
    if (id_->show_dialog < 0 || definition.type() != protocol::nbt::TagType::compound)
        throw std::invalid_argument("invalid inline dialog");
    protocol::Writer fields;
    fields.varint(0);
    protocol::nbt::write_network(fields, definition);
    return packet(id_->show_dialog, fields);
}

Bytes Wire::clear_dialog() const {
    if (id_->clear_dialog < 0) throw std::invalid_argument("unsupported dialog");
    return packet(id_->clear_dialog, protocol::Writer{});
}
Bytes Wire::clear_titles(bool reset_times) const {
    protocol::Writer fields;
    fields.boolean(reset_times);
    return packet(id_->clear_titles, fields);
}

} // namespace circuit::server
