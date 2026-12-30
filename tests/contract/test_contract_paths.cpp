// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#include "contract/network.hpp"

namespace {

using namespace ct_test;
using namespace ctctest;

std::string routes(const std::vector<ct::CoolingPath>& paths) {
  std::string text;
  for (const ct::CoolingPath& path : paths) {
    text += "[" + text_of(path.nodes) + "]";
  }
  return text;
}

CT_TEST(a_short_route_does_not_hide_that_there_are_two) {
  // s-a-b-t is the shortest route and uses an edge of both others.
  const ct::Topology topology =
      build(loops({"a", "b", "c", "d", "e", "f", "s", "t"}, {{"s", "a"}, {"a", "b"}, {"b", "t"}, {"s", "c"},
                                                             {"c", "d"}, {"d", "b"}, {"a", "e"}, {"e", "f"},
                                                             {"f", "t"}}));
  const auto result = ct::independent_supply_paths(topology, nid("s"), nid("t"));
  CT_REQUIRE(result.has_value());
  CT_CHECK_EQ(result->path_count, std::size_t{2});
  CT_CHECK_EQ(routes(result->paths), std::string("[s c d b t][s a e f t]"));
  CT_CHECK(!result->truncated);
}

CT_TEST(a_limit_on_the_routes_is_reported_only_when_it_left_one_out) {
  const ct::Topology topology =
      build(loops({"a", "b", "s", "t"}, {{"s", "a"}, {"s", "b"}, {"a", "t"}, {"b", "t"}}));
  ct::QueryOptions options;
  options.max_paths = 1;
  CT_CHECK(ct::independent_supply_paths(topology, nid("s"), nid("t"), options)->truncated);
  CT_CHECK(ct::possible_supply_paths(topology, nid("s"), nid("t"), options)->truncated);
  options.max_paths = 2;
  CT_CHECK(!ct::independent_supply_paths(topology, nid("s"), nid("t"), options)->truncated);
  CT_CHECK(!ct::possible_supply_paths(topology, nid("s"), nid("t"), options)->truncated);
}

CT_TEST(a_branch_that_is_too_long_hides_no_shorter_path) {
  const ct::Topology topology = build(
      loops({"a", "b", "c", "s", "t"}, {{"s", "a"}, {"a", "b"}, {"b", "c"}, {"c", "t"}, {"s", "t"}}));
  ct::QueryOptions options;
  options.max_depth = 2;
  const auto result = ct::possible_supply_paths(topology, nid("s"), nid("t"), options);
  CT_REQUIRE(result.has_value());
  CT_CHECK_EQ(routes(result->paths), std::string("[s t]"));
  CT_CHECK(result->truncated);
  // A branch that never gets there is not what a bound left out.
  const auto other = ct::possible_supply_paths(topology, nid("s"), nid("a"), options);
  CT_REQUIRE(other.has_value());
  CT_CHECK_EQ(routes(other->paths), std::string("[s a]"));
  CT_CHECK(!other->truncated);
}

CT_TEST(a_path_longer_than_the_bound_is_not_called_impossible) {
  ct::TopologyDraft draft = loops({"a", "b", "s", "t"}, {{"s", "a"}, {"a", "b"}, {"b", "t"}});
  give_back(draft, "r0", "t", "b");
  give_back(draft, "r1", "b", "a");
  give_back(draft, "r2", "a", "s");
  const ct::Topology topology = build(draft);
  ct::QueryOptions options;
  options.max_depth = 2;
  const auto paths = ct::possible_supply_paths(topology, nid("s"), nid("t"), options);
  CT_REQUIRE(paths.has_value());
  CT_CHECK(paths->paths.empty());
  CT_CHECK(paths->truncated);
  CT_CHECK(paths->claim == ct::ClaimClass::StructurallyPossible);
  const auto circuits = ct::possible_circuits(topology, nid("s"), nid("t"), options);
  CT_REQUIRE(circuits.has_value());
  CT_CHECK(circuits->truncated);
  CT_CHECK(circuits->claim == ct::ClaimClass::StructurallyPossible);
  CT_CHECK(ct::possible_supply_paths(topology, nid("t"), nid("s"), options)->claim ==
           ct::ClaimClass::StructurallyImpossible);
}

CT_TEST(a_return_path_within_the_bound_is_found) {
  // The first return edge leads the long way to c, the second one directly.
  ct::TopologyDraft draft = loops({"a", "b", "c", "s", "t"}, {{"s", "t"}});
  give_back(draft, "r0", "t", "a");
  give_back(draft, "r1", "a", "b");
  give_back(draft, "r2", "b", "c");
  give_back(draft, "r3", "t", "c");
  give_back(draft, "r4", "c", "s");
  ct::QueryOptions options;
  options.max_depth = 3;
  const auto result = ct::possible_circuits(build(draft), nid("s"), nid("t"), options);
  CT_REQUIRE(result.has_value());
  CT_REQUIRE(result->circuits.size() == 1);
  CT_CHECK_EQ(text_of(result->circuits[0].return_nodes), std::string("t c s"));
  CT_CHECK(!result->truncated);
}

CT_TEST(a_changeover_counts_whichever_name_its_members_have) {
  ct::TopologyDraft draft = loops({"a", "b", "c", "d", "s", "t"}, {{"s", "a"}, {"s", "b"}, {"a", "c"},
                                                                   {"b", "d"}, {"c", "t"}, {"d", "t"}});
  add_alias(draft, "old-a", "a");
  add_changeover(draft, "valve-1", {"old-a", "b"}, 1);
  add_changeover(draft, "valve-2", {"c", "d"}, 1);
  const auto result = ct::possible_supply_paths(build(draft), nid("s"), nid("t"));
  CT_REQUIRE(result.has_value());
  std::string pairs;
  for (const ct::PathPairExclusivity& pair : result->exclusive_pairs) {
    pairs += std::to_string(pair.first) + "-" + std::to_string(pair.second) + ":" + pair.witness + " ";
  }
  CT_CHECK_EQ(pairs, std::string("0-1:valve-1 0-1:valve-2 "));
}

CT_TEST(a_path_through_any_changeover_group_says_so) {
  ct::TopologyDraft draft = loops({"a", "b", "c", "s", "t"}, {{"s", "a"}, {"s", "b"}, {"s", "c"}, {"a", "t"},
                                                              {"s", "t"}});
  add_changeover(draft, "two-of-three", {"a", "b", "c"}, 2);
  const ct::Topology topology = build(draft);
  const auto possible = ct::possible_supply_paths(topology, nid("s"), nid("t"));
  CT_REQUIRE(possible.has_value() && possible->paths.size() == 2);
  CT_CHECK(possible->paths[0].crosses_changeover);
  CT_CHECK(!possible->paths[1].crosses_changeover);
  CT_CHECK(possible->exclusive_pairs.empty());
  const auto independent = ct::independent_supply_paths(topology, nid("s"), nid("t"));
  CT_REQUIRE(independent.has_value() && independent->paths.size() == 2);
  CT_CHECK(!independent->paths[0].crosses_changeover);
  CT_CHECK(independent->paths[1].crosses_changeover);
}

}  // namespace
