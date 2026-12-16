// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/net/inbox.hpp"
#include "../support/check.hpp"
#include "../support/net_fakes.hpp"
#include <array>
#include <barrier>
#include <limits>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {
using namespace circuit;
using namespace circuit::net;
using test::require;

JoinRequest join(ConnId id) {
    JoinRequest request;
    request.peer = std::make_shared<test::MemoryPeer>(id, 772);
    return request;
}

void check_prefix(const InboundBatch& batch, std::uint64_t previous) {
    for (const auto& event : batch.events)
        require(event.arrival == ++previous, "no publication gaps or duplicates");
    require(batch.cutoff == previous, "cutoff is the last published event, including for an empty batch");
}
} // namespace

CIRCUIT_TEST("registry layout travels with the join even across slot reuse in one batch") {
    BoundedInbox inbox({.sessions = 3});
    const ConnId a{0, 1, 1}, b{0, 2, 1}, next{0, 1, 2};
    auto reduced = join(a);
    reduced.registry_layout = RegistryLayout::minimal;
    inbox.admit(std::move(reduced));
    inbox.admit(join(b));
    inbox.leave(a);
    inbox.admit(join(next));
    const auto batch = inbox.take_batch();
    check_prefix(batch, 0);
    require(batch.events.size() == 4, "three joins and one leave");
    const auto layout = [&](std::size_t i, ConnId id) {
        const auto& event = batch.events[i];
        require(event.from == id, "connection generation preserved");
        return std::get<JoinRequest>(event.payload).registry_layout;
    };
    require(layout(0, a) == RegistryLayout::minimal, "the original join retains its own table");
    require(layout(1, b) == RegistryLayout::standard, "other connections use the default table");
    require(std::holds_alternative<Leave>(batch.events[2].payload), "leave precedes reuse");
    require(layout(3, next) == RegistryLayout::standard, "a new connection starts with the default table");
}

CIRCUIT_TEST("bounded inbox detaches a complete cross-connection prefix and isolates retired generations") {
    BoundedInbox inbox({.sessions = 3});
    PlayHost& host = inbox;
    Inbox& consumer = inbox;
    const ConnId a{0, 1, 1}, b{0, 2, 1}, next{0, 1, 2};
    host.admit(join(a));
    host.admit(join(b));
    auto first = consumer.take_batch();
    require(first.cutoff == 2 && first.events.size() == 2 && first.events[0].from == a && first.events[1].from == b,
            "two admissions");
    check_prefix(first, 0);

    // Publish A#1 and B#2 while the consumer is between A and B.
    host.receive(a, {std::byte{1}});
    host.receive(b, {std::byte{2}});
    require(first.events.size() == 2 && inbox.pending() == 2, "neither new packet enters the detached prefix");
    host.admit(join(next)); // the old generation is still live
    host.leave(a);
    host.admit(join(next));
    host.admit(join(a));
    host.receive(a, {std::byte{3}});
    host.leave(a);
    host.receive(next, {std::byte{4}});

    auto second = consumer.take_batch();
    check_prefix(second, first.cutoff);
    const auto& events = second.events;
    require(events.size() == 5 && events[0].from == a && events[1].from == b &&
            std::get<Bytes>(events[0].payload) == Bytes{std::byte{1}} &&
            std::get<Bytes>(events[1].payload) == Bytes{std::byte{2}}, "A#1 before B#2, even after A leaves");
    require(events[2].from == a && std::holds_alternative<Leave>(events[2].payload) &&
            events[3].from == next && std::holds_alternative<JoinRequest>(events[3].payload) &&
            events[4].from == next && std::get<Bytes>(events[4].payload) == Bytes{std::byte{4}}, "slot reuse in one batch");
    host.receive(a, {std::byte{5}});
    host.leave(a);
    auto empty = consumer.take_batch();
    check_prefix(empty, second.cutoff);
    require(empty.events.empty() && empty.cutoff == second.cutoff, "no delayed input after retirement");
}

CIRCUIT_TEST("bounded inbox limits packet count, decoded bytes and unconsumed lifecycles") {
    const auto max = std::numeric_limits<std::size_t>::max();
    for (const auto limits : {InboxLimits{0, 1, 1}, {1, 0, 1}, {1, 1, 0}, {1, max, 1}, {max, 1, 1}, {2, 1, max}}) {
        bool rejected = false;
        try { BoundedInbox invalid(limits); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "invalid or overflowing limits rejected");
    }
    BoundedInbox inbox({.sessions = 1, .packets = 2, .bytes = 4});
    const ConnId a{0, 1, 1}, b{0, 2, 1};
    inbox.admit({});
    inbox.admit(join(a));
    inbox.admit(join(a));
    auto full = [&] {
        try { inbox.admit(join(b)); }
        catch (const std::length_error&) { return true; }
        return false;
    };
    require(full(), "session exhaustion is explicit");
    inbox.receive(b, Bytes(1));
    Bytes data(3);
    data.reserve(4096);
    inbox.receive(a, std::move(data));
    auto exceeds = [&](std::size_t size) {
        try { inbox.receive(a, Bytes(size)); }
        catch (const std::length_error&) { return true; }
        return false;
    };
    require(exceeds(2), "bytes would exceed the limit even with a free packet slot");
    inbox.receive(a, Bytes(1));
    require(inbox.pending() == 3, "join and exactly four bytes");
    auto first = inbox.take_batch();
    check_prefix(first, 0);
    require(std::get<Bytes>(first.events[1].payload).capacity() <= 4, "discard excess capacity");
    inbox.receive(a, Bytes(1));
    inbox.receive(a, Bytes(1));
    require(exceeds(1), "packet count exhausted with bytes remaining");
    inbox.leave(a);
    require(full(), "pending departure retains its quota");
    auto batch = inbox.take_batch();
    check_prefix(batch, 3);
    require(batch.events.size() == 3 && std::holds_alternative<Leave>(batch.events.back().payload),
            "closing always fits, a new lifecycle waits until retirement");
    inbox.admit(join(b));
    require(inbox.pending() == 1 && inbox.take_batch().cutoff == 7, "consumption frees the session quota");
}

CIRCUIT_TEST("bounded inbox orders concurrent publishers racing a consumer") {
    constexpr unsigned producers = 4, rounds = 128;
    BoundedInbox inbox({.sessions = producers, .packets = rounds, .bytes = rounds});
    std::barrier phase(producers + 1);
    std::array<std::jthread, producers> writers;
    for (unsigned i = 0; i < producers; ++i) {
        writers[i] = std::jthread([&, i] {
            const ConnId id{static_cast<std::uint16_t>(i), 1, 1};
            inbox.admit(join(id));
            for (unsigned n = 0; n < rounds; ++n) {
                phase.arrive_and_wait();
                inbox.receive(id, {static_cast<std::byte>(n)});
            }
            inbox.leave(id);
        });
    }
    std::vector<InboundBatch> batches;
    for (unsigned n = 0; n < rounds; ++n) {
        phase.arrive_and_wait();
        batches.push_back(inbox.take_batch());
    }
    for (auto& writer : writers) writer.join();
    batches.push_back(inbox.take_batch());

    std::uint64_t cutoff = 0;
    std::array<unsigned, producers> counts{};
    for (const auto& batch : batches) {
        check_prefix(batch, cutoff);
        cutoff = batch.cutoff;
        for (const auto& event : batch.events) {
            const auto n = counts.at(event.from.reactor)++;
            if (!n) require(std::holds_alternative<JoinRequest>(event.payload), "join precedes input");
            else if (n <= rounds)
                require(std::get<Bytes>(event.payload) == Bytes{static_cast<std::byte>(n - 1)}, "per-producer packet order");
            else require(std::holds_alternative<Leave>(event.payload), "leave follows all input");
        }
    }
    for (const auto n : counts) require(n == rounds + 2, "complete lifecycle from each publisher");
    require(inbox.take_batch().cutoff == cutoff, "empty take retains the previous cutoff");
}
