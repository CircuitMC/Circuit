// SPDX-License-Identifier: AGPL-3.0-only
#include "wire_ids.hpp"
#include <stdexcept>

namespace circuit::server {
namespace {
using protocol::Writer;

void write_style(Writer& fields, Wire::BossColor color, Wire::BossOverlay overlay) {
    if (color < Wire::BossColor::pink || color > Wire::BossColor::white ||
        overlay < Wire::BossOverlay::progress || overlay > Wire::BossOverlay::notched_20)
        throw std::invalid_argument("invalid boss bar style");
    fields.varint(static_cast<int>(color)).varint(static_cast<int>(overlay));
}

void write_progress(Writer& fields, float progress) {
    if (!(progress >= 0 && progress <= 1)) throw std::invalid_argument("invalid boss bar progress");
    fields.f32(progress);
}

void write_flags(Writer& fields, Wire::BossFlags flags) {
    fields.u8((flags.darken_screen ? 1 : 0) | (flags.play_music ? 2 : 0) | (flags.create_fog ? 4 : 0));
}
} // namespace

Bytes Wire::boss_add(Uuid id, const protocol::nbt::Tag& name, float progress,
                     BossColor color, BossOverlay overlay, BossFlags flags) const {
    Writer fields;
    fields.uuid(id).varint(0);
    protocol::nbt::write_network(fields, name);
    write_progress(fields, progress);
    write_style(fields, color, overlay);
    write_flags(fields, flags);
    return packet(id_->boss_event, fields);
}

Bytes Wire::boss_remove(Uuid id) const {
    return packet(id_->boss_event, Writer().uuid(id).varint(1));
}

Bytes Wire::boss_progress(Uuid id, float progress) const {
    Writer fields;
    fields.uuid(id).varint(2);
    write_progress(fields, progress);
    return packet(id_->boss_event, fields);
}

Bytes Wire::boss_name(Uuid id, const protocol::nbt::Tag& name) const {
    Writer fields;
    fields.uuid(id).varint(3);
    protocol::nbt::write_network(fields, name);
    return packet(id_->boss_event, fields);
}

Bytes Wire::boss_style(Uuid id, BossColor color, BossOverlay overlay) const {
    Writer fields;
    fields.uuid(id).varint(4);
    write_style(fields, color, overlay);
    return packet(id_->boss_event, fields);
}

Bytes Wire::boss_flags(Uuid id, BossFlags flags) const {
    Writer fields;
    fields.uuid(id).varint(5);
    write_flags(fields, flags);
    return packet(id_->boss_event, fields);
}
} // namespace circuit::server
