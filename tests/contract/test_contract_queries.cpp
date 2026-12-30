// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#include "contract/network.hpp"

namespace {

using namespace ct_test;
using namespace ctctest;

std::string points(const ct::SinglePointResult& result) {
  std::string text;
  for (const ct::DependencyPoint& point : result.points) {
    text += point.node.str() + "[" + text_of(point.disconnected_subjects) + "]" +
            (point.disconnects_all_subjects ? "all " : " ");
  }
  return text;
}

CT_TEST(a_sink_nothing_feeds_loses_no_source) {
  ct::TopologyDraft draft = loops({"a", "b"}, {{"a", "b"}});
  add_sink(draft, "fed");
  add_sink(draft, "unfed");
  supply(draft, "last", "b", "fed");
  const auto result =
      ct::single_points_of_structural_dependency(build(draft), {nid("fed"), nid("unfed")});
  CT_REQUIRE(result.has_value());
  CT_CHECK_EQ(points(*result), std::string("a[fed]all b[fed]all "));
}

CT_TEST(the_size_of_the_facility_does_not_hide_a_single_point) {
  // The source feeds 5000 loops that have nothing to do with the question.
  ct::TopologyDraft draft = loops({"a", "b", "source"}, {{"a", "b"}, {"source", "a"}});
  for (int index = 0; index < 5000; ++index) {
    add_loop(draft, "other-" + std::to_string(index));
    supply(draft, "o" + std::to_string(index), "source", "other-" + std::to_string(index));
  }
  const auto result = ct::single_points_of_structural_dependency(build(draft), {nid("b")});
  CT_REQUIRE(result.has_value());
  CT_CHECK_EQ(points(*result), std::string("a[b]all source[b]all "));
  CT_CHECK(!result->truncated);
}

CT_TEST(feeds_that_share_a_distant_source_are_not_independent) {
  // Each feeder has a source of its own and, 5000 loops away, a common one.
  ct::TopologyDraft draft = loops({"feed-1", "feed-2", "own-1", "own-2", "shared"},
                                  {{"own-1", "feed-1"}, {"own-2", "feed-2"}});
  std::string last = "shared";
  for (int index = 0; index < 5000; ++index) {
    const std::string next = "way-" + std::to_string(index);
    add_loop(draft, next);
    supply(draft, "w" + std::to_string(index), last, next);
    last = next;
  }
  supply(draft, "z1", last, "feed-1");
  supply(draft, "z2", last, "feed-2");
  add_sink(draft, "sink");
  supply(draft, "s1", "feed-1", "sink");
  supply(draft, "s2", "feed-2", "sink");
  add_group(draft, "pair", ct::RedundancyScope::CoolingLoop, {member("feed-1"), member("feed-2")});
  const ct::Topology topology = build(draft);
  const auto sink = ct::sink_service_report(topology, nid("sink"));
  CT_REQUIRE(sink.has_value());
  CT_CHECK_EQ(text_of(sink->shared_sources), std::string("shared"));
  CT_CHECK(sink->verdict == ct::SinkFeedVerdict::MultipleFeedsSharingDependency);
  CT_CHECK_EQ(text_of(*ct::sources_serving(topology, nid("feed-1"))), std::string("own-1 shared"));
  const auto group = ct::redundancy_group_report(topology, gid("pair"));
  CT_REQUIRE(group.has_value());
  CT_CHECK_EQ(text_of(group->shared_sources), std::string("shared"));
  CT_CHECK(!group->truncated);
}

CT_TEST(a_group_of_any_element_in_the_zone_belongs_to_the_zone) {
  ct::TopologyDraft draft = loops({"loop"}, {});
  draft.nodes.push_back(cdu_node("cdu-1"));
  draft.nodes.push_back(cdu_node("cdu-2"));
  draft.nodes.push_back(zone_node("zone"));
  contain(draft, "c", "zone", "cdu-1");
  add_group(draft, "units", ct::RedundancyScope::Distribution, {member("cdu-1"), member("cdu-2")});
  const auto report = ct::zone_report(build(draft), nid("zone"));
  CT_REQUIRE(report.has_value());
  CT_CHECK_EQ(text_of(report->groups), std::string("units"));
}

CT_TEST(the_names_of_the_edges_do_not_change_the_order_of_an_answer) {
  ct::TopologyDraft draft = loops({"a", "b", "c", "d", "x", "y"}, {});
  supply(draft, "e1", "a", "d");
  supply(draft, "e2", "a", "c");
  supply(draft, "e3", "a", "b");
  supply(draft, "e4", "y", "x");
  add_loop(draft, "0");
  supply(draft, "e5", "d", "0");
  const ct::Topology topology = build(draft);
  const auto downstream = ct::downstream_of(topology, nid("a"));
  CT_REQUIRE(downstream.has_value());
  std::string order;
  for (const ct::ReachedElement& element : downstream->elements) {
    order += element.node.str() + "/" + element.via_edge.str() + " ";
  }
  CT_CHECK_EQ(order, std::string("b/e3 c/e2 d/e1 0/e5 "));

  // The components come in the order of their first elements.
  ct::TopologyDraft islands = loops({"a", "b", "c", "d"}, {{"d", "a"}, {"b", "c"}});
  const auto components = ct::connected_components(build(islands));
  CT_REQUIRE(components.has_value());
  std::string text;
  for (const auto& component : components->components) {
    text += "[" + text_of(component) + "]";
  }
  CT_CHECK_EQ(text, std::string("[a d][b c]"));
}

CT_TEST(an_identity_of_another_registry_cannot_forge_a_line) {
  ct::TopologyDraft draft = loops({"a"}, {});
  draft.facility = extref("dc-1\nnodes 0", ct::ExternalRefKind::Facility);
  add_sink(draft, "sink");
  std::get<ct::CoolingSinkAttributes>(draft.nodes[1].attributes).consumer =
      extref("rack\n  node ghost kind=pump", ct::ExternalRefKind::Consumer);
  const auto binding = ct::EvidenceBinding::create(ct::EvidenceKind::FlowObservation, "monitor",
                                                   extref("valve\r\nedges 0", ct::ExternalRefKind::Asset),
                                                   ct::EvidenceGeneration(1), ct::ObservationSequence(1));
  CT_REQUIRE(binding.has_value());
  draft.provenance.evidence = {*binding};
  const std::string text = build(draft).render_text();
  CT_CHECK(text.find("\nnodes 0") == std::string::npos);
  CT_CHECK(text.find("\nedges 0") == std::string::npos);
  CT_CHECK(text.find("\n  node ghost") == std::string::npos);
  CT_CHECK(text.find("facility facility:\"dc-1\\nnodes 0\"") != std::string::npos);
}

}  // namespace
