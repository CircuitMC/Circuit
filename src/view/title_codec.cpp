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

Bytes Wire::clear_titles(bool reset_times) const {
    protocol::Writer fields;
    fields.boolean(reset_times);
    return packet(id_->clear_titles, fields);
}

} // namespace circuit::server
