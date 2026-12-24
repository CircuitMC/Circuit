// SPDX-License-Identifier: AGPL-3.0-only
#include "settlement_data.hpp"
#include "structure_city.hpp"
#include "banner_data.hpp"
#include "structure_json.hpp"
#include "structure_resource.hpp"
#include <circuit/gameplay/campfire.hpp>
#include <circuit/gameplay/world_types.hpp>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using namespace template_nbt;
using structure_json::bad;
using gameplay::BlockEntity;
using gameplay::BlockState;
using gameplay::BlockType;

} // namespace

std::shared_ptr<const BlockEntity> template_furniture(const VersionBundle& version, const Material& state,
                                            const Tag* data, bool socket) {
    const auto kind = state.object;
    if (kind.empty()) {
        if (data && !socket) bad("unexpected furniture data");
        return {};
    }
    const auto block = BlockState::decode(state.states.front());
    if (!block) bad("invalid furniture state");
    if (!socket) {
        const auto* type = data ? data->find("id") : nullptr;
        if (!type || type->type() != TagType::string || type->text() != "minecraft:" + std::string(kind))
            bad("missing or mismatched furniture type");
    } else if (kind != "campfire") bad("unsupported furniture from connector");
    if (kind == "bed" || kind == "sign" || kind == "furnace" || kind == "blast_furnace" ||
        kind == "smoker" || kind == "brewing_stand") return settlement_interior(version,*data,*block);
    if (kind == "chest" || kind == "trapped_chest" || kind == "barrel" || kind == "dispenser" || kind == "mob_spawner")
        return trial_object(version,state,*data);
    auto result = std::make_shared<BlockEntity>();
    result->kind = block->type();
    if (kind == "comparator") {
        const auto* output = data->find("OutputSignal");
        if (!block->is(BlockType::comparator) || !fields(*data,{"id","OutputSignal"}) ||
            !output || output->type() != TagType::int_) bad("invalid template comparator");
        result->signal = static_cast<std::int32_t>(output->integer());
    } else if (kind == "sculk_sensor") {
        if (!block->is(BlockType::other) || !fields(*data,{"id"})) bad("unsupported template sensor");
        result->sensor = gameplay::vibration::SensorRecord{gameplay::vibration::Sensor{}};
        if (!result->valid_sensor()) bad("invalid template sensor");
    } else if (kind == "bell" || kind == "banner" || kind == "skull") {
        if (!block->is(BlockType::other) || (kind == "banner" ?
            !banners::valid(*data, version.protocol) : !fields(*data, {"id"})))
            bad("unsupported bell, skull or banner data");
        protocol::Writer bytes;
        protocol::nbt::write_network(bytes,*data);
        result->saved = Blob(bytes.take());
    } else if (kind == "ender_chest") {
        if (!block->is(BlockType::ender_chest) || !fields(*data,{"id"})) bad("invalid ender chest");
    } else if (kind == "lectern") {
        if (!block->is(BlockType::lectern) || !fields(*data,{"id"})) bad("unsupported settlement lectern");
    } else if (kind == "campfire") {
        result->slots.resize(4);
        result->campfire.emplace();
        if (!gameplay::is_campfire(*block) || !result->valid_campfire()) bad("unsupported campfire host");
        if (!socket) {
            if (!fields(*data,{"id","Items","CookingTimes","CookingTotalTimes"}))
                bad("unsupported campfire data");
            if (const auto* items = data->find("Items");
                items && (!list_of(items,TagType::compound) || !items->items().empty())) bad("active campfire");
            for (const auto* field : {"CookingTimes", "CookingTotalTimes"}) {
                if (const auto* value = data->find(field);
                    value && (value->type() != TagType::int_array || value->array().size() != 4 ||
                              std::ranges::any_of(value->array(), [](auto time) { return time != 0; })))
                    bad("active campfire clock");
            }
        }
    } else bad("unsupported settlement block entity " + std::string(kind));
    return result;
}

namespace {
void occupants(SettlementSource& source, const Tag& list, std::size_t& capacity) {
    if (!list_of(&list,TagType::compound) || list.items().size() > 64 ||
        list.items().size() > capacity / 64) bad("invalid settlement resident count");
    capacity -= list.items().size() * 64;
    for (const auto& entry : list.items()) {
        if (!fields(entry,{"pos","blockPos","nbt"})) bad("invalid settlement resident");
        const auto marker = coordinates(entry.find("blockPos"));
        const auto* point = entry.find("pos");
        const auto* body = entry.find("nbt");
        // Several built-in villagers and cats stand one block beside their
        // template. Official servers place them with the column of the marker.
        const auto edge = [](int at, int size) { return at >= -1 && at <= size; };
        if (!marker || !edge(marker->x,source.size.x) || !edge(marker->z,source.size.z) ||
            marker->y < 0 || marker->y >= source.size.y || !list_of(point,TagType::double_) ||
            point->items().size() != 3 || !body || body->type() != TagType::compound)
            bad("invalid settlement resident anchor");
        const auto& values = point->items();
        const Vec3 feet{values[0].real(),values[1].real(),values[2].real()};
        // The marker selects the owning template, not the final entity
        // column. An edge point may rotate across a chunk seam. Keep a
        // bounded neighbourhood and route the actor by its actual feet.
        if (!(feet.x >= marker->x - 1 && feet.x <= marker->x + 2 &&
              feet.z >= marker->z - 1 && feet.z <= marker->z + 2 &&
              feet.y >= marker->y && feet.y < marker->y + 1)) bad("settlement resident outside anchor");
        const auto* kind = body->find("id");
        const auto* look = body->find("Rotation");
        if (!kind || kind->type() != TagType::string || !valid_storage_id(kind->text()) ||
            (look && (!list_of(look,TagType::float_) || look->items().size() != 2 ||
                !std::isfinite(look->items().front().real()) || !std::isfinite(look->items().back().real()) ||
                std::abs(look->items().back().real()) > 90))) bad("invalid settlement resident type or bearing");
        source.residents.push_back({feet,*body,*marker,look ? static_cast<float>(look->items().front().real()) : 0.f});
    }
}

std::shared_ptr<const SettlementSource> decode(const VersionBundle& version, const Tag& root,
                                                 std::size_t& capacity,Hall* hall = nullptr) {
    if (!fields(root,{"DataVersion","size","palette","blocks","entities","author"}))
        bad("unsupported settlement template fields");
    const auto* data = root.find("DataVersion");
    const auto size = coordinates(root.find("size"));
    if (!data || data->type() != TagType::int_ || data->integer() != version.data_version ||
        !size || size->x < 1 || size->x > 48 || size->y < 1 || size->y > 48 || size->z < 1 || size->z > 48)
        bad("invalid settlement version or bounds");
    if (const auto* author = root.find("author"); author && author->type() != TagType::string)
        bad("invalid settlement author");
    auto output = std::make_shared<SettlementSource>();
    output->size = *size;
    if (const auto* list = root.find("entities")) occupants(*output,*list,capacity);
    const auto* palette = root.find("palette");
    const auto* blocks = root.find("blocks");
    if (!list_of(palette,TagType::compound) || palette->items().size() > 4096 ||
        !list_of(blocks,TagType::compound) || blocks->items().size() > std::min<std::size_t>(32768,capacity))
        bad("invalid or oversized settlement layout");
    capacity -= blocks->items().size();
    std::vector<Material> materials;
    for (const auto& entry : palette->items()) {
        const auto* name=entry.find("Name");
        if (hall && name && name->type()==TagType::string && name->text()=="minecraft:structure_block") {
            const auto* properties=entry.find("Properties");
            const auto* mode=properties ? properties->find("mode") : nullptr;
            if (!fields(entry,{"Name","Properties"}) || !mode || !fields(*properties,{"mode"}) ||
                mode->type()!=TagType::string || mode->text()!="data") bad("invalid hall data marker");
            materials.push_back({Material::Type::save_marker});
        } else materials.push_back(settlement_material(version,entry));
    }
    std::vector<bool> seen(size->x * size->y * size->z);
    for (const auto& cell : blocks->items()) {
        const auto offset = coordinates(cell.find("pos"));
        const auto* index = cell.find("state");
        if (!fields(cell,{"pos","state","nbt"}) || !offset || !inside(*offset,*size) ||
            !index || index->type() != TagType::int_ || index->integer() < 0 ||
            std::cmp_greater_equal(index->integer(),materials.size())) bad("invalid settlement cell");
        const auto key = (offset->y * size->z + offset->z) * size->x + offset->x;
        if (seen[key]) bad("duplicate settlement cell");
        seen[key] = true;
        auto state = materials[static_cast<std::size_t>(index->integer())];
        const auto* fields = cell.find("nbt");
        if (hall && state.type==Material::Type::save_marker) {
            const auto* name=fields ? fields->find("id") : nullptr;
            const auto* mode=fields ? fields->find("mode") : nullptr;
            const auto* value=fields ? fields->find("metadata") : nullptr;
            if (!name || name->type()!=TagType::string || name->text()!="minecraft:structure_block" ||
                !mode || mode->type()!=TagType::string || mode->text()!="DATA" || !value ||
                value->type()!=TagType::string || value->text().empty() || value->text().size()>128 ||
                hall->markers.size()>=256) bad("invalid hall marker");
            hall->markers.push_back({*offset,value->text()});
            continue;
        }
        const bool socket = state.type == Material::Type::connector;
        if (socket) {
            if (!fields || output->sockets.size() >= 256) bad("missing or excessive settlement sockets");
            auto& join = output->sockets.emplace_back();
            join.offset = *offset;
            join.facing = state.front;
            join.top = state.top;
            const auto result = settlement_socket(*fields,join);
            if (!result) bad("malformed settlement socket");
            state = settlement_final(version,*result);
        }
        if (state.type == Material::Type::skip && (!fields || socket)) continue;
        if (state.type != Material::Type::block) bad("unsupported settlement marker");
        auto box = template_furniture(version,state,fields,socket);
        output->cells.push_back({*offset,state,std::move(box),socket});
    }
    if (output->cells.empty() && output->sockets.empty() && output->residents.empty())
        bad("empty settlement template");
    return output;
}
} // namespace

std::shared_ptr<const Hall> load_hall(const VersionBundle& version,const data::DataPacks& packs,
                                      const std::string& id,std::size_t& cells) {
    const auto root=template_nbt::load(version,packs,id,template_nbt::read_root);
    if (!root) bad(id+" "+root.error());
    try {
        auto result=std::make_shared<Hall>();
        result->source=decode(version,*root,cells,result.get());
        if (!result->source->sockets.empty() || !result->source->residents.empty())
            bad("unsupported hall connections or template residents");
        return result;
    } catch (const std::invalid_argument& e) {
        throw std::invalid_argument(id+": "+e.what());
    }
}
std::shared_ptr<const SettlementSource> load_settlement(
    const contracts::VersionBundle& version, const data::DataPacks& packs, const std::string& id, std::size_t& cells) {
    // A pool of the ancient city names a stair wall that neither release
    // ships. A generated city passes over it, since nothing can connect to it.
    const auto* files = packs.resources("structure");
    if ((!files || !files->contains(id)) && data::StructureArchive::lacks(packs,version,id))
        return std::make_shared<const SettlementSource>();
    const auto root = template_nbt::load(version,packs,id,template_nbt::read_root);
    if (!root) bad(id + " " + root.error());
    try {
        return decode(version,*root,cells);
    } catch (const std::invalid_argument& e) {
        throw std::invalid_argument(id + ": " + e.what());
    }
}
} // namespace circuit::server::jigsaw
