// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.
//
// Random networks, answered a second time by the simplest means there are.

#include <functional>
#include <set>

#include "contract/network.hpp"

namespace {

using namespace ct_test;
using namespace ctctest;

// A supply network without cycles: an edge always leads to a later element.
struct Network {
  std::size_t count = 0;
  std::vector<std::pair<std::size_t, std::size_t>> edges;
  ct::TopologyDraft draft;
};

std::string name(std::size_t index) { return std::string(1, static_cast<char>('a' + index)); }

Network random_network(Rng& rng) {
  Network network;
  network.count = 3 + rng.below(7);
  std::vector<std::string> names;
  std::vector<std::pair<std::string, std::string>> supplies;
  for (std::size_t from = 0; from < network.count; ++from) {
    names.push_back(name(from));
    for (std::size_t to = from + 1; to < network.count; ++to) {
      if (rng.chance(2, 5)) {
        network.edges.emplace_back(from, to);
        supplies.emplace_back(name(from), name(to));
      }
    }
  }
  network.draft = loops(names, supplies);
  return network;
}

// Every path from one element to another, as the edges it uses.
std::vector<std::vector<std::size_t>> all_paths(const Network& network, std::size_t from, std::size_t to) {
  std::vector<std::vector<std::size_t>> found;
  std::vector<std::size_t> walked;
  const std::function<void(std::size_t)> walk = [&](std::size_t at) {
    if (at == to) {
      found.push_back(walked);
      return;
    }
    for (std::size_t edge = 0; edge < network.edges.size(); ++edge) {
      if (network.edges[edge].first == at) {
        walked.push_back(edge);
        walk(network.edges[edge].second);
        walked.pop_back();
      }
    }
  };
  walk(from);
  return found;
}

// The fewest edges whose removal separates the two, which is the number of independent routes.
std::size_t smallest_cut(const Network& network, std::size_t from, std::size_t to) {
  // The side of the source, over every choice of the elements in between.
  std::size_t best = network.edges.size();
  for (std::uint32_t side = 0; side < (1u << network.count); ++side) {
    if ((side >> from & 1u) == 0 || (side >> to & 1u) != 0) {
      continue;
    }
    std::size_t cut = 0;
    for (const auto& edge : network.edges) {
      cut += (side >> edge.first & 1u) != 0 && (side >> edge.second & 1u) == 0 ? 1 : 0;
    }
    best = std::min(best, cut);
  }
  return best;
}

// Whether an element still has a source when another one is gone.
bool has_source(const Network& network, std::size_t element, std::size_t gone) {
  bool fed = false;
  for (const auto& edge : network.edges) {
    if (edge.second == element) {
      fed = true;
      if (edge.first != gone && has_source(network, edge.first, gone)) {
        return true;
      }
    }
  }
  return !fed;
}

CT_TEST(the_paths_of_random_networks_are_the_ones_there_are) {
  Rng rng(case_seed("the_paths_of_random_networks_are_the_ones_there_are"));
  for (int round = 0; round < 300; ++round) {
    const Network network = random_network(rng);
    const ct::Topology topology = build(network.draft);
    const std::size_t from = rng.below(static_cast<std::uint32_t>(network.count - 1));
    const std::size_t to = from + 1 + rng.below(static_cast<std::uint32_t>(network.count - 1 - from));
    const auto expected = all_paths(network, from, to);
    ct::QueryOptions options;
    options.max_depth = rng.chance(1, 2) ? 512 : 1 + rng.below(5);
    std::set<std::string> within;
    for (const auto& path : expected) {
      std::string text;
      for (const std::size_t edge : path) {
        text += (text.empty() ? "" : " ") + ("e" + std::to_string(edge));
      }
      if (path.size() <= options.max_depth) {
        within.insert(text);
      }
    }
    const auto paths = ct::possible_supply_paths(topology, nid(name(from)), nid(name(to)), options);
    CT_REQUIRE(paths.has_value());
    std::set<std::string> reported;
    for (const ct::CoolingPath& path : paths->paths) {
      reported.insert(text_of(path.edges));
    }
    CT_CHECK(reported == within);
    CT_CHECK_EQ(paths->paths.size(), within.size());
    CT_CHECK_EQ(paths->truncated, within.size() != expected.size());
    CT_CHECK_EQ(paths->claim == ct::ClaimClass::StructurallyPossible, !expected.empty());

    const auto independent = ct::independent_supply_paths(topology, nid(name(from)), nid(name(to)));
    CT_REQUIRE(independent.has_value());
    CT_CHECK_EQ(independent->path_count, smallest_cut(network, from, to));
    std::set<std::string> used;
    std::size_t length = 0;
    for (const ct::CoolingPath& path : independent->paths) {
      CT_CHECK_EQ(path.nodes.front().str(), name(from));
      CT_CHECK_EQ(path.nodes.back().str(), name(to));
      length += path.edges.size();
      for (const ct::EdgeId& edge : path.edges) {
        used.insert(edge.str());
      }
    }
    CT_CHECK_EQ(used.size(), length);
  }
}

CT_TEST(the_single_points_of_random_networks_are_the_ones_there_are) {
  Rng rng(case_seed("the_single_points_of_random_networks_are_the_ones_there_are"));
  for (int round = 0; round < 300; ++round) {
    const Network network = random_network(rng);
    const std::size_t first = rng.below(static_cast<std::uint32_t>(network.count));
    const std::size_t second = rng.below(static_cast<std::uint32_t>(network.count));
    std::string expected;
    for (std::size_t gone = 0; gone < network.count; ++gone) {
      std::string lost;
      for (const std::size_t subject : {first, second}) {
        if (subject != gone && !has_source(network, subject, gone)) {
          lost += name(subject);
        }
      }
      expected += lost.empty() ? "" : name(gone) + ":" + lost + " ";
    }
    const auto result = ct::single_points_of_structural_dependency(build(network.draft),
                                                                   {nid(name(first)), nid(name(second))});
    CT_REQUIRE(result.has_value());
    std::string reported;
    for (const ct::DependencyPoint& point : result->points) {
      reported += point.node.str() + ":";
      for (const ct::NodeId& subject : point.disconnected_subjects) {
        reported += subject.str();
      }
      reported += " ";
    }
    CT_CHECK_EQ(reported, expected);
  }
}

CT_TEST(random_generations_can_be_exported_and_read_back) {
  Rng rng(case_seed("random_generations_can_be_exported_and_read_back"));
  const std::vector<std::string> identities = {"plain", "with blank", "a@b", "x@7", "asset:9", "#1", "q\"uote",
                                               "back\\slash", "line\nbreak", "\xc3\xa4", "=", "@", ":"};
  const auto identity = [&] { return identities[rng.below(static_cast<std::uint32_t>(identities.size()))]; };
  for (int round = 0; round < 300; ++round) {
    Network network = random_network(rng);
    ct::TopologyDraft& draft = network.draft;
    draft.facility = extref(identity(), ct::ExternalRefKind::Facility, rng.below(3));
    if (rng.chance(1, 2)) {
      draft.provenance.witness.clear();
    }
    if (rng.chance(1, 2)) {
      draft.provenance.source_reference = extref(identity(), ct::ExternalRefKind::Registry, rng.below(3));
    }
    draft.nodes[0].references = {extref(identity(), ct::ExternalRefKind::Asset, rng.below(3))};
    draft.nodes[1].display_name = rng.chance(1, 2) ? "" : "Loop # 1 = \"main\"";
    std::get<ct::CoolingLoopAttributes>(draft.nodes[0].attributes).max_acceptable_supply_temperature =
        ct::MilliCelsius(static_cast<std::int64_t>(rng.below(40000)) - 20000);
    add_sink(draft, "sink");
    std::get<ct::CoolingSinkAttributes>(draft.nodes[network.count].attributes).consumer =
        extref(identity(), ct::ExternalRefKind::Consumer, rng.below(3));
    add_group(draft, "group", ct::RedundancyScope::CoolingLoop, {member("a", identity()), member("b")});
    const ct::Topology topology = build(draft);
    const auto parsed = ct::parse_import(ct::export_import(topology));
    CT_CHECK_MSG(parsed.has_value(), parsed.has_value() ? "" : parsed.error().to_string());
    CT_REQUIRE(parsed.has_value());
    CT_CHECK(build(*parsed).digest() == topology.digest());
    const auto file = ct::encode_generation_file(*topology.canonical_bytes());
    CT_REQUIRE(file.has_value());
    CT_CHECK(ct::Topology::decode(*file).has_value());
  }
}

}  // namespace
