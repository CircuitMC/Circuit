// SPDX-License-Identifier: AGPL-3.0-only
#include "exhibit_data.hpp"
#include "item_text.hpp"
#include "wire.hpp"
#include <circuit/gameplay/physics.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::server::exhibit_data {
namespace {
using namespace contracts;
using protocol::nbt::TagType;
bool integer(const Tag& part, auto& value) {
    if (part.type() < TagType::byte_ || part.type() > TagType::long_ ||
        !std::in_range<std::remove_reference_t<decltype(value)>>(part.integer())) return false;
    value = static_cast<std::remove_reference_t<decltype(value)>>(part.integer());
    return true;
}

bool number(const Tag& part, float& value) {
    if (part.type() < TagType::byte_ || part.type() > TagType::double_) return false;
    value = part.type() < TagType::float_ ? static_cast<float>(part.integer()) : static_cast<float>(part.real());
    return std::isfinite(value);
}

bool toggle(const Tag& part, std::uint8_t& flags, unsigned mask) {
    std::uint8_t enabled{};
    if (!integer(part,enabled) || enabled > 1) return false;
    flags = (flags & ~mask) | (enabled ? mask : 0);
    return true;
}

bool choice(const Tag& part, std::span<const std::string_view> choices, std::uint8_t& value) {
    if (part.type() != TagType::string) return false;
    const auto it = std::ranges::find(choices,part.text());
    if (it == choices.end()) return false;
    value = static_cast<std::uint8_t>(it-choices.begin());
    return true;
}

bool vector(const Tag& part, auto& dest) {
    if (part.type() != TagType::list || part.items().size() != dest.size()) return false;
    for (std::size_t i = 0; i < dest.size(); ++i)
        if (!number(part.items()[i],dest[i])) return false;
    return true;
}

Tag floats(const auto& source) {
    auto result = Tag::list(TagType::float_);
    for (const auto x : source) result.push(Tag::float_(x));
    return result;
}

bool quaternion(const Tag& input, std::array<float,4>& result) {
    if (input.type() == TagType::list) return vector(input,result);
    if (input.type() != TagType::compound || input.keys().size() != 2) return false;
    const auto* axis = input.find("axis");
    const auto* angle = input.find("angle");
    std::array<float,3> dir{};
    float radians{};
    if (!angle || !axis || !number(*angle,radians) || !vector(*axis,dir)) return false;
    const auto norm = std::hypot(dir[0],dir[1],dir[2]);
    if (norm == 0.f || !std::isfinite(norm)) return false;
    const auto factor = std::sin(radians*.5f)/norm;
    result = {dir[0]*factor,dir[1]*factor,dir[2]*factor,std::cos(radians*.5f)};
    return true;
}

bool transform(const Tag& input,DisplayTransform& v) {
    if (input.type() != TagType::compound) return false;
    for (std::size_t i = 0; i < input.keys().size(); ++i) {
        const auto& key = input.keys()[i];
        const auto& value = input.items()[i];
        if (key == "translation") {
            if (!vector(value,v.translation)) return false;
        } else if (key == "scale") {
            if (!vector(value,v.scale)) return false;
        } else if (key == "left_rotation") {
            if (!quaternion(value,v.left)) return false;
        } else if (key == "right_rotation") {
            if (!quaternion(value,v.right)) return false;
        } else return false;
    }
    return true;
}

bool block(const Tag& tag, const VersionBundle& bundle, std::uint32_t& state) {
    namespace reg = gameplay::registry;
    if (tag.type() != TagType::compound) return false;
    const auto* name = tag.find("Name");
    if (!name || name->type() != TagType::string) return false;
    const auto id = reg::find_block(bundle.schema.content_release,name->text());
    if (!id) return false;
    std::vector<reg::Property> values;
    if (const auto* p = tag.find("Properties")) {
        if (p->type() != TagType::compound || p->keys().size() > 64) return false;
        for (std::size_t i = 0; i < p->keys().size(); ++i) {
            if (p->items()[i].type() != TagType::string) return false;
            values.emplace_back(p->keys()[i],p->items()[i].text());
        }
    }
    const auto raw = reg::state_of(*id,values);
    if (!raw) return false;
    state = gameplay::physics::modeled_state_of(*raw).value_or(gameplay::BlockState::registered(*raw)).raw();
    return true;
}

bool contact(const Tag& input,ExhibitContact& entry) {
    if (input.type() != TagType::compound || input.keys().size() != 2) return false;
    const auto* time = input.find("timestamp");
    const auto* id = input.find("player");
    if (!time || !integer(*time,entry.timestamp) || !id || id->type() != TagType::int_array || id->array().size() != 4)
        return false;
    const auto part = [&](int i) {
        return (std::uint64_t{static_cast<std::uint32_t>(id->array()[i])} << 32) |
               static_cast<std::uint32_t>(id->array()[i+1]);
    };
    entry.player = {part(0),part(2)};
    return entry.player != PlayerKey{};
}

Tag action(const ExhibitContact& entry) {
    auto out = Tag::compound();
    const auto& p = entry.player;
    out.set("player",Tag::int_array({static_cast<std::int32_t>(p.hi>>32),static_cast<std::int32_t>(p.hi),
                                     static_cast<std::int32_t>(p.lo>>32),static_cast<std::int32_t>(p.lo)}));
    out.set("timestamp",Tag::long_(entry.timestamp));
    return out;
}

bool store(Exhibit& d,const Tag& tag) {
    protocol::Writer encoded;
    protocol::nbt::write_network(encoded,tag);
    auto value = StorageLiteral::read(encoded.bytes());
    if (!value) return false;
    d.attachment = std::move(*value);
    return true;
}

std::optional<Tag> read(const Exhibit& d) {
    if (d.attachment.bytes().empty()) return {};
    protocol::Reader reader{d.attachment.bytes()};
    const auto t = protocol::nbt::read_network(reader);
    if (!t) return {};
    return *t;
}
} // namespace

std::optional<Tag> text(const Exhibit& d) {
    if (d.attachment.bytes().empty()) return Tag::string("");
    auto raw = read(d);
    if (!raw || d.text_protocol != 769) return raw;
    const auto json = auth::Json::parse(raw->text());
    if (!json) return {};
    return item_metadata::display_text(*json, 769);
}

bool field(Exhibit& d, ExhibitType type, const contracts::VersionBundle& bundle, std::string_view key,
           const Tag& value, const StackReader& load) {
    if (key == "Invulnerable") return toggle(value,d.flags,Exhibit::invulnerable);
    if (key == "NoGravity") return toggle(value,d.flags,Exhibit::no_gravity);
    if (key == "Glowing") return toggle(value,d.flags,Exhibit::glowing);
    if (key == "Silent") return toggle(value,d.flags,Exhibit::silent);
    if (key == "OnGround") return toggle(value,d.flags,Exhibit::grounded);
    if (type == ExhibitType::marker) {
        if (key != "data" || value.type() != TagType::compound) return false;
        return value.items().empty() || store(d,value);
    }
    if (key == "width") return number(value,d.width);
    if (key == "height") return number(value,d.height);
    if (type == ExhibitType::interaction) {
        if (key == "response") return toggle(value,d.flags,Exhibit::response);
        if (key == "interaction") return contact(value,d.use);
        if (key == "attack") return contact(value,d.attack);
        return false;
    }
    auto& v = d.transform;
    if (key == "transformation") return transform(value,v);
    if (key == "billboard") return choice(value,billboards,v.billboard);
    if (key == "shadow_strength") return number(value,v.strength);
    if (key == "shadow_radius") return number(value,v.shadow);
    if (key == "view_range") return number(value,v.range);
    if (key == "glow_color_override") return integer(value,v.glow);
    if (key == "interpolation_duration") return integer(value,v.duration);
    if (key == "start_interpolation") return integer(value,v.start);
    if (key == "teleport_duration") {
        if (!integer(value,v.teleport)) return false;
        v.teleport = std::clamp(v.teleport,0,59);
        return true;
    }
    if (key == "brightness") {
        if (value.type() != TagType::compound) return false;
        const auto* sky = value.find("sky");
        const auto* light = value.find("block");
        return sky && light && integer(*sky,v.sky) && integer(*light,v.light) && v.sky <= 15 && v.light <= 15;
    }
    if (type == ExhibitType::block) return key == "block_state" && block(value,bundle,d.state);
    if (type == ExhibitType::item) {
        if (key == "item_display") return choice(value,displays,d.model);
        if (key != "item" || !load || value.type() != TagType::compound) return false;
        const auto item = load(value);
        if (!item) return false;
        d.item = *item;
        return true;
    }
    auto& c = d.caption;
    if (key == "line_width") return integer(value,c.length);
    if (key == "background") return integer(value,c.background);
    if (key == "shadow") return toggle(value,c.flags,1);
    if (key == "see_through") return toggle(value,c.flags,2);
    if (key == "default_background") return toggle(value,c.flags,4);
    if (key == "text_opacity") {
        std::int32_t opacity{};
        if (!integer(value,opacity) || opacity < -128 || opacity > 255) return false;
        c.opacity = static_cast<std::uint8_t>(opacity);
        return true;
    }
    if (key == "alignment") {
        std::uint8_t index{};
        if (!choice(value,alignments,index)) return false;
        c.flags = (c.flags & 7) | (index << 3);
        return true;
    }
    if (key != "text") return false;
    d.text_protocol = bundle.protocol;
    if (bundle.protocol == 769) {
        if (value.type() != TagType::string) return false;
        const auto json = auth::Json::parse(value.text());
        if (!json) return false;
        const auto normalized = item_metadata::display_text(*json, 769);
        if (normalized.type() == TagType::string)
            return store(d,Tag::string("\""+json_escape(normalized.text())+"\""));
    }
    return store(d,value);
}

bool save(Tag& out, const Exhibit& d, ExhibitType type, int protocol, const anvil::projectiles::Projection& fields) {
    if (!d.valid(type)) return false;
    if (d.flags & Exhibit::silent) out.set("Silent",Tag::boolean(true));
    if (d.flags & Exhibit::no_gravity) out.set("NoGravity",Tag::boolean(true));
    if (d.flags & Exhibit::glowing) out.set("Glowing",Tag::boolean(true));
    out.set("Invulnerable",Tag::boolean(d.flags & Exhibit::invulnerable));
    if (type == ExhibitType::marker) {
        if (auto data = read(d)) out.set("data",std::move(*data));
        else if (protocol == 769) out.set("data",Tag::compound());
        return true;
    }
    out.set("width",Tag::float_(d.width));
    out.set("height",Tag::float_(d.height));
    if (type == ExhibitType::interaction) {
        out.set("response",Tag::boolean(d.flags & Exhibit::response));
        if (d.attack.player != PlayerKey{}) out.set("attack",action(d.attack));
        if (d.use.player != PlayerKey{}) out.set("interaction",action(d.use));
        return true;
    }
    const auto& v = d.transform;
    auto t = Tag::compound();
    t.set("left_rotation",floats(v.left));
    t.set("right_rotation",floats(v.right));
    t.set("translation",floats(v.translation));
    t.set("scale",floats(v.scale));
    out.set("transformation",std::move(t));
    out.set("billboard",Tag::string(std::string(billboards[v.billboard])));
    out.set("shadow_radius",Tag::float_(v.shadow));
    out.set("shadow_strength",Tag::float_(v.strength));
    out.set("view_range",Tag::float_(v.range));
    out.set("glow_color_override",Tag::int_(v.glow));
    out.set("interpolation_duration",Tag::int_(v.duration));
    out.set("teleport_duration",Tag::int_(v.teleport));
    if (v.light < 16) {
        auto lighting = Tag::compound();
        lighting.set("block",Tag::int_(v.light));
        lighting.set("sky",Tag::int_(v.sky));
        out.set("brightness",std::move(lighting));
    }
    if (type == ExhibitType::block) {
        auto block_state = gameplay::BlockState::decode(d.state);
        if (!block_state || !fields.block) return false;
        auto encoded = fields.block(*block_state);
        if (!encoded) return false;
        out.set("block_state",std::move(*encoded));
    } else if (type == ExhibitType::item) {
        out.set("item_display",Tag::string(std::string(displays[d.model])));
        if (!d.item.empty()) {
            if (!fields.item) return false;
            auto item = fields.item(d.item);
            if (!item) return false;
            out.set("item",std::move(*item));
        }
    } else {
        const auto& c = d.caption;
        auto caption = read(d);
        if (!caption && !d.attachment.bytes().empty()) return false;
        out.set("text",caption ? std::move(*caption) : Tag::string(protocol == 769 ? "\"\"" : ""));
        out.set("line_width",Tag::int_(c.length));
        out.set("background",Tag::int_(c.background));
        out.set("shadow",Tag::boolean(c.flags&1));
        out.set("see_through",Tag::boolean(c.flags&2));
        out.set("default_background",Tag::boolean(c.flags&4));
        out.set("alignment",Tag::string(std::string(alignments[c.flags>>3])));
        out.set("text_opacity",Tag::byte(std::bit_cast<std::int8_t>(c.opacity)));
    }
    return true;
}
} // namespace circuit::server::exhibit_data
