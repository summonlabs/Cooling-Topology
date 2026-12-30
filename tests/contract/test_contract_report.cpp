// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#include "contract/network.hpp"
#include "contract/run_program.hpp"

namespace {

using namespace ctctest;

CT_TEST(a_benchmark_runs_where_it_is_started_and_leaves_nothing) {
  const Scratch scratch;
  const Scratch outputs;
  const Finished finished =
      Program(outputs, PROGRAM_COOLING_TOPOLOGY_BENCHMARKS, {"1"}, Scratch::utf8(scratch.path())).finish();
  CT_CHECK_EQ(finished.code, 0);
  CT_CHECK(finished.out.find("durable_flush=true") != std::string::npos);
  CT_CHECK(scratch.names().empty());
}

}  // namespace
