// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#include "contract/network.hpp"
#include "contract/run_program.hpp"

namespace {

using namespace ctctest;

CT_TEST(every_example_runs_and_runs_again) {
  const Scratch scratch;
  for (int round = 0; round < 2; ++round) {
    for (const std::string program :
         {PROGRAM_COOLING_TOPOLOGY_EXAMPLE_PLANT_REDUNDANCY, PROGRAM_COOLING_TOPOLOGY_EXAMPLE_PRIMARY_SECONDARY_CIRCUIT,
          PROGRAM_COOLING_TOPOLOGY_EXAMPLE_STALE_UPDATE, PROGRAM_COOLING_TOPOLOGY_EXAMPLE_DURABLE_STORE}) {
      CT_CHECK_EQ(Program(scratch, program, {}, Scratch::utf8(scratch.path())).finish().code, 0);
    }
  }
}

}  // namespace
