// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/storage_command.hpp"
#include "../../src/server/functions.hpp"
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace {
using namespace circuit;
using test::require;

// Official system chat bodies in send order, including the packet id
// and overlay flag. No rendered text or reserialized object is compared.
struct Probe {
    explicit Probe(int protocol) : wire(protocol), modern(protocol == 772) {}
    server::Wire wire;
    bool modern;
    gameplay::CommandStore world;
    view::StorageView view;
    protocol::Writer packets;

    void run(std::string_view text) {
        const auto words = server::command_words(text);
        const auto answer = view::storage_command(text, words, modern, view, {});
        if (!answer) {
            require(answer.error().reason.type() == protocol::nbt::TagType::compound, text);
            const auto error = view::command_feedback::diagnostic(text, answer.error(), modern);
            packets.raw(wire.system_chat(error.message));
            if (error.context) packets.raw(wire.system_chat(*error.context));
            return;
        }
        if (answer->write) {
            require(view.apply(*answer->write, answer->live).has_value() && world.apply(*answer->write).has_value(), text);
        }
        packets.raw(wire.system_chat(answer->message));
    }
    void get(std::initializer_list<std::string_view> paths) {
        for (auto path : paths) run("data get storage audit:sample " + std::string(path));
    }
    void edit(std::string_view action, std::initializer_list<std::string_view> commands) {
        for (auto command : commands) {
            run("data " + std::string(action) + " storage audit:sample " + std::string(command));
            get({command.substr(0, command.find_first_of(" .["))});
        }
    }
    void modify(std::initializer_list<std::string_view> commands) { edit("modify", commands); }
    void remove(std::initializer_list<std::string_view> paths) { edit("remove", paths); }
    void reload() { require(view.restore(world.image()).has_value(), "reload the committed image"); }
    void check(std::string_view earlier, std::string_view later) {
        require(storage::sha256_hex(packets.bytes()) == (modern ? later : earlier), "official storage replies");
        packets = protocol::Writer{};
    }
};

CIRCUIT_TEST("storage queries distinguish default ids, missing paths, scale and unchanged mutations") {
    for (int protocol : {769, 772}) {
        Probe probe(protocol);
        probe.run("data string storage audit:sample label");
        probe.run("data get storage");
        probe.run("data get storage Bad:Key");
        probe.run("data get storage audit:sample");
        probe.run("data get storage sample");
        probe.get({
            "size", "x.y", "n 1.5"
        });
        probe.run("data merge storage audit:sample {n:5,msg:\"hello world\",mark:1b,list:[1,2,3],box:{name:\"alpha\"}}");
        probe.run("data get storage audit:sample");
        probe.get({
            "n", "n 1.5", "n -1.5", "mark", "msg", "msg 2", "box", "box.name", "list", "list[1]",
            "list[-1]", "list[]", "list[99]", "list[2] -1.1", "list[2].x"
        });
        probe.run("data merge storage audit:sample {n:5}");
        probe.run("data modify storage audit:sample n set value 5");
        probe.modify({
            "n set value 17", "copied set from storage audit:sample box.name",
            "slice set string storage audit:sample msg",
            "slice set string storage audit:sample msg 1",
            "slice set string storage audit:sample msg 1 4",
            "slice set string storage audit:sample msg -5",
            "slice set string storage audit:sample msg -9 -2",
            "slice set string storage audit:sample msg 5 5",
            "slice set string storage audit:sample msg 4 2",
            "slice set string storage audit:sample msg -16 2",
            "slice set string storage audit:sample msg 1 50",
            "slice set string storage audit:sample n", "slice set string storage audit:sample mark",
            "slice set string storage audit:sample box",
            "slice set string storage audit:sample list",
            "slice set string storage audit:sample nope"
        });
        probe.run("data modify storage audit:sample list append value 4");
        probe.run("data modify storage audit:sample list prepend value 0");
        probe.modify({"list insert 2 value 10"});
        probe.run("data remove storage audit:sample list[2]");
        probe.run("data remove storage audit:sample missing");
        probe.get({"list"});
        probe.run("data modify storage sample key set value \"other\"");
        probe.run("data get storage minecraft:sample key");
        probe.run("data get storage audit:other key");
        probe.check("46cc9765e1423248d7a9d76e5a60e34dceb8def2aac08a0facbb71df21e801f9",
                    "e1e145e3dbc880be3e9b2de1d3e38d5cabe5ad1a020357eb37a7b62f7644d259");
        probe.reload();
        probe.run("data get storage sample key");
        probe.run("data remove storage sample key");
        probe.run("data get storage minecraft:sample");
        probe.run("data remove storage sample key");
        probe.check("385f0b1fff704207cb95d37674f6665ea0cb8540453e83db1d6200e8af97a888",
                    "d0fbdc70b3d1b6028dfec060a79c3b4855fc497d3306faf876f37f07db90b45a");
    }
}

CIRCUIT_TEST("storage paths preserve branch order, numeric types, UTF-16 indices and failed writes") {
    for (int protocol : {769, 772}) {
        Probe probe(protocol);
        probe.run("data merge storage audit:sample {n:5,ok:true,empty:{},sub:{k:\"str\",left:1},arr:[1,2,3],grid:[{a:1},{a:2}],v:1.25f,u:-2.5d,small:-2s,big:8L}");
        probe.run("data get storage audit:sample");
        probe.get({
            "n", "ok", "empty", "sub", "sub.k", "arr", "grid", "grid[1]", "grid[].a", "v", "u",
            "small", "big", "v -2.5", "u 0.7", "big 3.3", "sub 1.4", "arr[] 2", "sub.nope.name",
            "sub.k.a", "arr[-4].a", "arr[0].a", "empty.a", "missing.sub"
        });
        probe.modify({
            "sub.extra.k set value 42", "sub merge value {x:-1s,k:\"tail\"}",
            "sub merge value {x:-1s,k:\"tail\"}", "n merge value {x:1}", "sub merge value 1",
            "child.k add value 1", "empty.k set from storage audit:sample grid[].a",
            "empty.k set from storage audit:none", "empty.k set from storage audit:sample nosuch",
            "empty.k set string storage audit:sample", "empty.k set from storage audit:sample sub",
            "arr insert -1 value 4", "arr insert -2 value 9", "arr insert 20 value 8",
            "arr insert -20 value 7", "arr append value 3b", "arr append value \"abc\"",
            "arr append from storage audit:sample arr[]", "n append value 1",
            "missing append value 8", "other[0] set value 7", "arr[-1] set value 42",
            "arr[999] set value -3", "arr[0] set value \"hello\"", "arr[] set value 7",
            "grid[].b set value \"hello\"", "grid[] merge value {x:5}",
            "grid[0].a set string storage audit:sample sub.k 0 2"
        });
        probe.remove({
            "grid[].a", "grid[0].x", "grid[]", "grid[]", "sub.nope.z", "sub.extra.k", "sub.keep",
            "arr[-1]", "arr[22]", "arr[]"
        });
        probe.run("data modify storage audit:sample chars set value \"ab雪😀x\"");
        probe.modify({
            "copy set string storage audit:sample chars 1 3",
            "copy set string storage audit:sample chars 3 5",
            "copy set string storage audit:sample chars -1",
            "copy set string storage audit:sample chars -3 -1",
            "copy set string storage audit:sample chars 6",
            "copy set string storage audit:sample chars 7",
            "copy set string storage audit:sample chars -7",
            "copy set string storage audit:sample chars -1 -3",
            "copy set string storage audit:sample chars -3 0",
            "copy set string storage audit:sample small",
            "copy set string storage audit:sample big", "copy set string storage audit:sample v",
            "copy set string storage audit:sample u"
        });
        probe.check("50bf902916c2f68c562a1f0dfcd67b4f90c1aea9d3240dd2f9984fdc3d8d2b6f",
                    "4dec1a132d559178afd53c61da8421fc7b9e751dadf93e5f81722b7252e55827");
    }
}

CIRCUIT_TEST("storage lists and typed arrays preserve version-specific matching and insertion across reloads") {
    for (int protocol : {769, 772}) {
        Probe probe(protocol);
        probe.run("data merge storage audit:sample {arr:[1,2,3],s:{x:1,left:2,k:true,extra:45},m:{left:1,k:42},v:[I;5,6,7],b:[B;3b,4b],z:[L;42L]}");
        probe.run("data get storage audit:sample");
        probe.get({
            "arr", "s", "m", "v", "b", "z", "v[1]", "b[-1]", "z[0]"
        });
        probe.modify({
            "arr append value \"mixed\"", "arr insert 0 value 6b", "arr append value {a:\"tag\"}",
            "arr append value [8,32]", "arr append value [I;1,2]",
            "hetero set value [1,2b,\"three\",{left:4}]", "v append value 3", "v prepend value 4b",
            "v insert -2 value 7.75d", "v[1] set value 8L", "b[0] set value 268",
            "b append value 2s", "z append value 2", "z append value \"x\"",
            "b append value 259.9d", "m.extra set value 5", "m.x set value 7",
            "direct set value {x:1,left:2,k:true,extra:45}",
            "copy set from storage audit:sample direct", "m2 set from storage audit:sample m",
            "m3 merge value {x:1,left:2,k:true,extra:45}",
            "row append value {x:1,left:2,k:true,extra:45}",
            "points set value [{slot:1b},{slot:2b}]", "points[{slot:1b}].k set value \"old\"",
            "points[{slot:3b}].k set value \"new\"", "empty set value []", "empty[] set value 9",
            "empty[] set value \"tag\"", "empty[] set value \"tag\"", "empty[] set value 3b",
            "absent[1].foo set value \"bar\"", "foo set string storage audit:sample arr[1]",
            "r8 set value {a:{b:{x:1,left:2,k:true,extra:45}}}"
        });
        probe.remove({
            "v[-2]", "b[1]", "z[0]", "z[0]", "v[999]", "points[{slot:2b}]"
        });
        probe.get({
            "arr[0]", "arr[1]", "arr[4]", "arr[5]", "arr[5].a", "arr[6][1]", "arr[7][1]",
            "points[].k", "points[{slot:1b}].k", "points[{slot:3b}].k"
        });
        probe.run("data get storage audit:sample");
        probe.check("86a402fb569311d51efe66ab100a0792422851aa224f1db218d2c1cd125ac362",
                    "d45ae7a8d636d6d4344ee5b7d88a293878e7c2390a9a0f30588cfff0b667d52c");
        const auto value = probe.world.get("audit:sample");
        require(storage::sha256_hex(value.bytes()) == (protocol == 772
                ? "2d881742f611cc43edfb039b974971c43e8914ca7d96ddbcdf852de23b5ab825"
                : "0f43de9f062695b74c2bc1656fee769b9546e27786ce5f5fe44326275140d366"),
                "exact saved compound with original tag widths, list wrappers and compound order");
        probe.reload();
        probe.run("data get storage audit:sample");
        probe.get({
            "arr", "arr[0]", "arr[4]", "arr[5]", "arr[5].a", "arr[6][1]", "arr[7][1]", "hetero",
            "direct", "copy", "m", "m2", "m3", "points", "row", "s", "v", "b", "z"
        });
        probe.check("d76a447b194850a099b9414025b832c891fd7685742a423eef4ecaca51e41ce1",
                    "718a26d8c0793ea70414ac9a15d2b14d71d9c6f5d8b42df32f1179043f440911");
    }
}

CIRCUIT_TEST("storage refuses malformed paths, split surrogate pairs and excessive wildcard expansion") {
    Probe probe(772);
    probe.run("data merge storage audit:sample {text:\"😀\",grid:[{},{},{},{},{},{},{},{}]}");
    const auto before = probe.world.image();
    std::string large;
    for (int i = 0; i < 600; ++i) large += "1,";
    large.back() = ']';
    const auto rejected = [&](std::string text) {
        auto response = view::storage_command(text, server::command_words(text), true, probe.view, {});
        require(!response && probe.world.image() == before, "refuse without admitting an assignment");
    };
    rejected("data modify storage audit:sample grid[].copy set value [" + large);
    rejected("data modify storage audit:sample copy set string storage audit:sample text 0 1");
    rejected("data modify storage audit:sample grid[ set value 3");
    rejected("data modify storage audit:sample grid[] set value [I;3.5]"); // [I;3b] is valid (snbt-1.21.8.txt)
    rejected("data merge storage audit:sample {nested:[1,2]");
    rejected("data remove storage audit:sample text more");
    rejected("data modify storage audit:sample text insert -1.5 value 2");
}

CIRCUIT_TEST("storage edits count changed leaves and destination lists against both operator traces") {
    // Each row starts with the same compound. The two counts are the
    // observed execute store results for 1.21.4 and 1.21.8. Compare
    // feedback separately, including failures that still leave a list.
    struct Case { std::string_view op; int earlier, later; };
    constexpr Case cases[]{
        {R"(merge storage probe:s {q:{name:"changed",add:1}})", 1, 1},
        {R"(merge storage probe:s {q:{name:"word",obj:{a:1}}})", 0, 0},
        {R"(remove storage probe:s q.name)", 1, 1},
        {R"(remove storage probe:s q.rows[].n)", 3, 3},
        {R"(remove storage probe:s q.rows[{n:2}])", 2, 2},
        {R"(remove storage probe:s q.xs[-2])", 1, 1},
        {R"(remove storage probe:s q.missing)", 0, 0},
        {R"(remove storage probe:s q.xs[])", 4, 4},
        {R"(remove storage probe:s q.aa[])", 3, 3},
        {R"(remove storage probe:s q.rows[].x[])", 3, 3},
        {R"(modify storage probe:s q.name set value "new")", 1, 1},
        {R"(modify storage probe:s q.name set value "word")", 0, 0},
        {R"(modify storage probe:s q.foo set value {})", 1, 1},
        {R"(modify storage probe:s q.list[1] set value 5)", 0, 0},
        {R"(modify storage probe:s q.xs[] set value 2)", 2, 2},
        {R"(modify storage probe:s q.xs[] set value 3)", 4, 4},
        {R"(modify storage probe:s q.xs[] set value "new")", 4, 4},
        {R"(modify storage probe:s q.aa[] set value 2)", 2, 2},
        {R"(modify storage probe:s q.rows[].n set value 2)", 1, 1},
        {R"(modify storage probe:s q.rows[{n:2}].n set value 7)", 2, 2},
        {R"(modify storage probe:s q.xs[1] set value "new")", 0, 1},
        {R"(modify storage probe:s q.xs[9] set value 3)", 0, 0},
        {R"(modify storage probe:s q.rows[] merge value {n:2})", 1, 1},
        {R"(modify storage probe:s q.rows[] merge value {z:1})", 3, 3},
        {R"(modify storage probe:s q.rows[].n merge value {z:1})", 0, 0},
        {R"(modify storage probe:s q.obj merge value {a:1})", 0, 0},
        {R"(modify storage probe:s q.obj merge from storage probe:s q.rows[])", 1, 1},
        {R"(modify storage probe:s q.xs insert -1 from storage probe:s q.xs[])", 1, 1},
        {R"(modify storage probe:s q.xs insert 12 value 1)", 0, 0},
        {R"(modify storage probe:s q.rows[].x prepend from storage probe:s q.xs[])", 3, 3},
        {R"(modify storage probe:s q.rows[].x append from storage probe:s q.xs[])", 3, 3},
        {R"(modify storage probe:s q.xs append from storage probe:s q.xs[])", 1, 1},
        {R"(modify storage probe:s q.xs append value "new")", 0, 1},
        {R"(modify storage probe:s q.name append value "new")", 0, 0},
        {R"(modify storage probe:s q.dst set from storage probe:s q.xs[])", 1, 1},
        {R"(modify storage probe:s q.dst set from storage probe:s gone)", 0, 0},
        {R"(modify storage probe:s q.dst set string storage probe:s q.name 1 -1)", 1, 1},
        {R"(modify storage probe:s q.dst set string storage probe:s q.name 1 12)", 0, 0},
        {R"(modify storage probe:s q.dst set string storage probe:s q.xs[])", 1, 1},
        {R"(modify storage probe:s q.xs[] set value 0.25d)", 4, 4},
        {R"(modify storage probe:s q.rows[{n:5}].n set value 5)", 0, 0},
        {R"(modify storage probe:s q.rows[{n:5}] set value {n:5})", 0, 0},
        {R"(modify storage probe:s q.list[] set value {})", 1, 1},
        {R"(modify storage probe:s q.list[] set value 1)", 1, 1},
        {R"(modify storage probe:s q.aa[] set value 2b)", 3, 3},
        {R"(modify storage probe:s q.aa[0] set value 1.0d)", 1, 1},
        {R"(modify storage probe:s q.aa[] set value -2.5d)", 3, 3},
        {R"(modify storage probe:s q.aa[] set value "X")", 0, 0},
        {R"(modify storage probe:s q.aa[-1] set value 3b)", 1, 1},
        {R"(modify storage probe:s q.rows[].x[] set value 3)", 2, 2},
        {R"(modify storage probe:s q.aa append from storage probe:s q.xs[])", 1, 1},
        {R"(modify storage probe:s q.new merge value {})", 0, 0},
        {R"(modify storage probe:s q.rows[].new merge value {})", 0, 0},
        {R"(modify storage probe:s q.list insert 0 value 8)", 1, 1},
        {R"(modify storage probe:s q.list insert 1 value 8)", 0, 0},
        {R"(modify storage probe:s q.dest set string storage probe:s q.rows[].n)", 1, 1},
        {R"(modify storage probe:s q.dest set string storage probe:s q.rows)", 0, 0},
    };
    constexpr auto initial = R"(data modify storage probe:s q set value )"
        R"({xs:[1,2,2,4],rows:[{n:1,x:[1]},{n:2,x:[2]},{n:2,x:[3]}],name:"word",obj:{a:1},aa:[I;1,2,3]})";
    for (int protocol : {769, 772}) {
        Probe probe(protocol);
        for (const auto& [op, earlier, later] : cases) {
            Probe item(protocol);
            item.run(initial);
            const auto text = std::string("data ") + std::string(op);
            const auto result = view::storage_command(text, server::command_words(text), item.modern, item.view, {});
            require((result ? result->modified : 0) == (item.modern ? later : earlier), op);
            if (result) probe.packets.raw(probe.wire.system_chat(result->message));
            else {
                const auto error = view::command_feedback::diagnostic(text, result.error(), item.modern);
                require(!error.context, op);
                probe.packets.raw(probe.wire.system_chat(error.message));
            }
        }
        probe.check("0e438732e332602e2d1d2a0011a9b76dc8406f22203a0fa3726bb86fb58bb59d",
                    "5497cb7ae288781f08dc1b34c1a06a1490e84b5bc139fead6b14959d26c7ab94");
    }
}
} // namespace
