// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"

namespace circuit::test {
void add_advancement_cases(Suite&);
}

int main() {
    circuit::test::Suite suite("progress_tests");
    circuit::test::add_advancement_cases(suite);
    return suite.finish();
}
