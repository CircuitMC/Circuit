// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "command_error.hpp"
#include "command_feedback.hpp"
#include <charconv>
#include <cmath>
#include <expected>
#include <format>

namespace circuit::view {
namespace {
using namespace contracts;
using namespace command_feedback;
using Failure = std::unexpected<CommandError>;

// The error replies carry the bound and the value as numbers of the type.
template <class T> struct NumberKind;
template <> struct NumberKind<std::int32_t> { static constexpr std::string_view name = "int", range = "integer"; };
template <> struct NumberKind<float> { static constexpr std::string_view name = "float", range = "float"; };
template <> struct NumberKind<double> { static constexpr std::string_view name = "double", range = "double"; };

template <class T>
Tag out_of_range(bool low, T bound, T value, bool modern) {
    const auto key = std::format("argument.{}.{}", NumberKind<T>::range, low ? "low" : "big");
    if constexpr (std::same_as<T, std::int32_t>) return numeric_arguments(key, {bound, value}, modern);
    else {
        constexpr bool wide = std::same_as<T, double>;
        auto list = Tag::list(wide ? TagType::double_ : TagType::float_);
        for (const T n : {bound, value}) list.push(wide ? Tag::double_(n) : Tag::float_(static_cast<float>(n)));
        return translated(key, std::move(list));
    }
}

// Half up, unlike the default conversion, which takes a tie to the even digit.
std::string fixed(double value, int digits) {
    const double scale = digits == 1 ? 10 : 100;
    const double scaled = std::abs(value) * scale;
    if (scaled < 1e15 && scaled - std::floor(scaled) == .5) value = std::copysign((std::floor(scaled) + 1) / scale, value);
    return std::format("{:.{}f}", value, digits);
}

class Reader {
public:
    Reader(std::string_view text, bool modern) : text_(text), modern_(modern) {}
    [[nodiscard]] bool done() const { return cursor_ == text_.size(); }
    [[nodiscard]] std::size_t cursor() const { return cursor_; }
    [[nodiscard]] Failure fail(std::string key, std::optional<std::size_t> at = {}) const {
        return Failure(CommandError{translated(std::move(key)), at.value_or(cursor_)});
    }
    // One separator before a further argument.
    std::expected<void, CommandError> next() {
        if (done()) return fail("command.unknown.command");
        if (text_[cursor_] != ' ') return fail("command.expected.separator");
        if (cursor_ + 1 == text_.size()) return fail("command.unknown.argument");
        ++cursor_;
        return {};
    }
    std::expected<std::string_view, CommandError> literal() {
        if (auto ok = next(); !ok) return std::unexpected(ok.error());
        const auto rest = text_.substr(cursor_);
        return rest.substr(0, rest.find(' '));
    }
    void accept(std::string_view word) { cursor_ += word.size(); }
    std::expected<void, CommandError> finish() {
        if (done()) return {};
        if (text_[cursor_] != ' ') return fail("command.expected.separator");
        if (cursor_ + 1 < text_.size()) ++cursor_;
        return fail("command.unknown.argument");
    }
    template <class T>
    std::expected<T, CommandError> number(T low, std::optional<T> high = {}) {
        const auto rest = text_.substr(cursor_);
        const auto word = rest.substr(0, rest.find_first_not_of("0123456789.-"));
        const auto name = NumberKind<T>::name;
        if (word.empty()) return fail(std::format("parsing.{}.expected", name));
        T value{};
        const auto end = word.data() + word.size();
        if (const auto [stop, error] = std::from_chars(word.data(), end, value); error != std::errc{} || stop != end)
            return Failure(CommandError{translated(std::format("parsing.{}.invalid", name), strings({word})), cursor_});
        if (value < low) return Failure(CommandError{out_of_range(true, low, value, modern_), cursor_});
        if (high && value > *high) return Failure(CommandError{out_of_range(false, *high, value, modern_), cursor_});
        cursor_ += word.size();
        return value;
    }
    // Two horizontal coordinates, kept in single precision by the official
    // servers. A whole number means the middle of its block.
    std::expected<std::array<double, 2>, CommandError> column(Vec3 origin) {
        const auto start = cursor_;
        std::array<double, 2> result{};
        for (const int i : {0, 1}) {
            if (i && (done() || text_[cursor_] != ' ' || cursor_ + 1 == text_.size())) return fail("argument.pos2d.incomplete", start);
            cursor_ += i;
            if (text_[cursor_] == '^') return fail("argument.pos.mixed", start);
            const bool relative = text_[cursor_] == '~';
            cursor_ += relative;
            const auto from = cursor_;
            double value{};
            if (!relative || (!done() && text_[cursor_] != ' ')) {
                auto parsed = number<double>(-std::numeric_limits<double>::infinity());
                if (!parsed) return std::unexpected(parsed.error());
                value = *parsed;
            }
            const auto written = text_.substr(from, cursor_ - from);
            if (relative) value += i ? origin.z : origin.x;
            else if (!written.contains('.')) value += .5;
            result[i] = static_cast<float>(value) + 0.; // no negative zero in the record
        }
        return result;
    }

private:
    std::string_view text_;
    std::size_t cursor_{std::string_view("worldborder").size()};
    bool modern_;
};
} // namespace

// The border moves by the clock and not by ticks. The queue receives whole
// milliseconds, so the engine's border and this copy pass the same values.
void Sessions::pass_border_time() {
    const auto passed = std::chrono::floor<std::chrono::milliseconds>(now_ - border_since_);
    if (border_since_ == Clock::time_point{} || passed.count() < 0) {
        border_since_ = now_;
        return;
    }
    border_since_ += passed;
    if (!border_.moving()) return;
    border_.advance(passed.count());
    border_due_ += passed.count();
}

void Sessions::prepare_border() {
    pass_border_time();
    if (border_due_ && commands_.admit(WorldBorderChange{border_due_}, DimensionId::overworld)) border_due_ = 0;
}

bool Sessions::border_waits() {
    pass_border_time();
    return border_due_ != 0;
}

const WorldBorder& Sessions::present_border() {
    pass_border_time();
    return border_;
}

bool Sessions::inside_border(DimensionId level, BlockPos at) {
    if (bundle_.rules->id != portal_rules) return true;
    pass_border_time();
    return edges(border_, level).contains(at);
}

void Sessions::border_command(const Player& sender, std::string_view input, Vec3 origin, net::Outbox& out) {
    const bool modern = bundle_.protocol >= 770;
    const auto send = [&](const Tag& text) { out.send(sender.id, wire_.system_chat(text)); };
    const auto fail = [&](const CommandError& error) {
        const auto parts = diagnostic(input, error, modern);
        send(parts.message);
        if (parts.context) send(*parts.context);
    };
    const auto refuse = [&](std::string key, Tag arguments = {}) { fail({translated(std::move(key), std::move(arguments))}); };
    pass_border_time();
    auto next = border_;
    // The packet to everyone, then the reply, as the official servers send them.
    const auto commit = [&](std::optional<net::Bytes> packet, const Tag& reply) {
        const auto admission = commands_.admit(WorldBorderChange{0, next}, DimensionId::overworld);
        if (!admission) return send(protocol::nbt::colored_text("Circuit could not queue the world border change.", "red"));
        actions_.emplace(*admission, Action{sender.id});
        border_ = next;
        border_due_ = 0; // the new state already holds the time that passed
        if (packet) broadcast(*packet, out);
        send(reply);
    };
    const auto resize = [&](double size, std::int64_t milliseconds) {
        const auto now = border_.size();
        if (size == now) return refuse("commands.worldborder.set.failed.nochange");
        if (size < 1) return refuse("commands.worldborder.set.failed.small");
        if (size > WorldBorder::widest) {
            auto limit = Tag::list(TagType::double_);
            limit.push(Tag::double_(WorldBorder::widest));
            return refuse("commands.worldborder.set.failed.big", std::move(limit));
        }
        next.move(size, milliseconds);
        const auto diameter = fixed(size, 1);
        if (!next.moving()) return commit(wire_.border_size(size), translated("commands.worldborder.set.immediate", strings({diameter})));
        commit(wire_.border_lerp(now, size, milliseconds),
               translated(size > now ? "commands.worldborder.set.grow" : "commands.worldborder.set.shrink",
                          strings({diameter, std::to_string(milliseconds / 1000)})));
    };
    Reader r(input, modern);
    const auto word = r.literal();
    if (!word) return fail(word.error());
    if (*word == "get") {
        r.accept(*word);
        if (auto end = r.finish(); !end) return fail(end.error());
        return send(translated("commands.worldborder.get", strings({std::to_string(static_cast<std::int64_t>(std::floor(border_.size() + .5)))})));
    }
    if (*word == "set" || *word == "add") {
        r.accept(*word);
        if (auto ok = r.next(); !ok) return fail(ok.error());
        const auto distance = r.number<double>(-WorldBorder::widest, WorldBorder::widest);
        if (!distance) return fail(distance.error());
        const bool add = *word == "add";
        std::int64_t milliseconds{};
        if (!r.done()) {
            if (auto ok = r.next(); !ok) return fail(ok.error());
            const auto seconds = r.number<std::int32_t>(0);
            if (!seconds) return fail(seconds.error());
            if (auto end = r.finish(); !end) return fail(end.error());
            milliseconds = std::int64_t{*seconds} * 1000 + (add ? border_.left() : 0);
        }
        return resize(add ? border_.size() + *distance : *distance, milliseconds);
    }
    if (*word == "center") {
        r.accept(*word);
        if (auto ok = r.next(); !ok) return fail(ok.error());
        const auto at = r.column(origin);
        if (!at) return fail(at.error());
        if (auto end = r.finish(); !end) return fail(end.error());
        const auto [x, z] = *at;
        if (x == border_.x && z == border_.z) return refuse("commands.worldborder.center.failed");
        if (!(std::abs(x) <= WorldBorder::farthest && std::abs(z) <= WorldBorder::farthest)) {
            auto limit = Tag::list(TagType::double_);
            limit.push(Tag::double_(WorldBorder::farthest));
            return refuse("commands.worldborder.set.failed.far", std::move(limit));
        }
        next.x = x;
        next.z = z;
        return commit(wire_.border_center(x, z), translated("commands.worldborder.center.success", strings({fixed(x, 2), fixed(z, 2)})));
    }
    if (*word != "damage" && *word != "warning") return fail(CommandError{translated("command.unknown.argument"), r.cursor()});
    const bool damage = *word == "damage";
    r.accept(*word);
    const auto part = r.literal();
    if (!part) return fail(part.error());
    const bool first = *part == (damage ? "amount" : "distance");
    if (!first && *part != (damage ? "buffer" : "time")) return fail(CommandError{translated("command.unknown.argument"), r.cursor()});
    r.accept(*part);
    if (auto ok = r.next(); !ok) return fail(ok.error());
    const auto key = std::format("commands.worldborder.{}.{}.", *word, *part);
    if (damage) {
        const auto value = r.number<float>(0.f);
        if (!value) return fail(value.error());
        if (auto end = r.finish(); !end) return fail(end.error());
        auto& field = first ? next.damage : next.buffer;
        // The default 0.2 is no single-precision number: setting 0.2 changes it.
        if (field == *value) return refuse(key + "failed");
        field = *value + 0.;
        return commit({}, translated(key + "success", strings({fixed(*value, 2)})));
    }
    const auto value = r.number<std::int32_t>(0);
    if (!value) return fail(value.error());
    if (auto end = r.finish(); !end) return fail(end.error());
    auto& field = first ? next.warning_blocks : next.warning_seconds;
    if (field == *value) return refuse(key + "failed");
    field = *value;
    commit(first ? wire_.border_warning_distance(*value) : wire_.border_warning_delay(*value), numeric_arguments(key + "success", {*value}, modern));
}
} // namespace circuit::view
