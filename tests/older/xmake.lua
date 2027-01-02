-- Random worlds under the rule sets before v15 (tools/older_rules.py, which
-- adds this folder to a copy of a released source, too).
target("older_play")
    set_kind("binary")
    set_default(false)
    add_files("*.cpp")
    add_deps("circuit_server", "circuit_oracle")
target_end()
