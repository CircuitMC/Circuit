// SPDX-License-Identifier: AGPL-3.0-only
// The fixture tool keeps using the oracle for reference recordings.
#include "../../app/fixtures.hpp"
#include "../../tests/oracle/oracle_engine.hpp"

int main(int argc, char** argv) {
    return circuit::app::fixtures(argc, argv, circuit::oracle::oracle_engine_factory());
}
