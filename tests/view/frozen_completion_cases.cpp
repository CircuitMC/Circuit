// SPDX-License-Identifier: AGPL-3.0-only
#include "advancement_trial.hpp"

namespace circuit::test::avatar {
CIRCUIT_TEST("a completion request in a frozen world is answered although a command waits for the tick") {
    const Probes probes(std::map<std::string, std::pair<std::string, std::string>>{});
    std::filesystem::create_directories(probes.root / "data/probe/function");
    std::ofstream(probes.root / "data/probe/function/wait.mcfunction") << "say waited\n";
    for (const char* version : {"java-1.21.4", "java-1.21.8"}) {
        auto t = Trial::open(version, probes);
        if (!t) continue;
        t->h->sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, t->h->out);
        (void)t->h->selected({t->h->packet("command_suggestions")});
        t->h->command("schedule function probe:wait 1t");
        t->h->input(t->h->play("command_suggestion").varint(7).string("/sched", 32500).take());
        t->h->sessions.process(t->h->network, t->h->out, *t->h->engine);
        t->h->out.flush();
        const auto sent = t->h->selected({t->h->packet("command_suggestions")});
        require(sent.size() == 1, std::format("{}: {} answers", version, sent.size()));
        auto answer = protocol::open_packet(sent.front())->fields;
        require(answer.varint().value() == 7, "the answer names the request");
    }
}
} // namespace circuit::test::avatar
