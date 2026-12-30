// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#include "contract/network.hpp"

namespace {

using namespace ct_test;
using namespace ctctest;

const std::string kHeader = "facility facility:dc-1@7\nprovenance producer=planner origin=authored\n";

// The generation an exported document describes.
ct::Topology read_back(const ct::Topology& topology) {
  const auto draft = ct::parse_import(ct::export_import(topology));
  CT_CHECK_MSG(draft.has_value(), draft.has_value() ? "" : draft.error().to_string());
  CT_REQUIRE(draft.has_value());
  return build(*draft);
}

CT_TEST(a_generation_without_a_witness_can_be_read_back) {
  ct::TopologyDraft draft = reference_facility();
  draft.provenance.witness.clear();
  const ct::Topology topology = build(draft);
  CT_CHECK(read_back(topology).digest() == topology.digest());
}

CT_TEST(the_generation_of_a_consumer_does_not_grow_into_its_name) {
  const auto parsed = ct::parse_import(kHeader +
                                       "node z thermal_zone class=room\n"
                                       "node s cooling_sink kind=rack_load consumer=rack:12@7\n"
                                       "edge c contains z.container -> s.contained\n");
  CT_REQUIRE(parsed.has_value());
  const ct::ExternalRef consumer = parsed->nodes[1].as_cooling_sink()->consumer;
  CT_CHECK_EQ(consumer.identity, std::string("rack:12"));
  CT_CHECK_EQ(consumer.generation.value(), std::uint64_t{7});
  const ct::Topology topology = build(*parsed);
  CT_CHECK(read_back(topology).digest() == topology.digest());
}

CT_TEST(an_identity_with_an_at_sign_can_be_read_back) {
  ct::TopologyDraft draft = loops({"loop:a"}, {});
  draft.facility = extref("dc@5", ct::ExternalRefKind::Facility);
  draft.provenance.source_reference = extref("cad@office", ct::ExternalRefKind::Registry);
  draft.nodes[0].references = {extref("pump@3", ct::ExternalRefKind::Asset), extref("a@b", ct::ExternalRefKind::Rack, 4)};
  add_sink(draft, "sink:s");
  std::get<ct::CoolingSinkAttributes>(draft.nodes[1].attributes).consumer =
      extref("tenant@12", ct::ExternalRefKind::Consumer);
  add_group(draft, "group:g", ct::RedundancyScope::CoolingLoop, {member("loop:a", "hall=1@2")});
  const ct::Topology topology = build(draft);
  CT_CHECK(read_back(topology).digest() == topology.digest());
}

CT_TEST(a_key_the_record_does_not_know_is_never_ignored) {
  const std::string body = "node a cooling_loop kind=primary\nnode b cooling_loop kind=primary\n"
                           "node c cooling_loop kind=primary\n"
                           "edge e supplies a.supply_out -> b.source_in\nedge f supplies a.supply_out -> c.source_in\n";
  CT_CHECK(ct::parse_import(kHeader + body +
                            "group g scope=cooling_loop name=pair a b\nchangeover x max=1 name=valve b.source_in "
                            "c.source_in\n")
               .has_value());
  for (const std::string line : {"group g scope=cooling_loop ref=asset:1 a b\n",
                                 "changeover x max=1 ref=asset:1 b.source_in c.source_in\n",
                                 "evidence flow_observation producer=m subject=asset:1 name=x\n",
                                 "evidence flow_observation producer=m subject=asset:1 ref=x\n"}) {
    CT_CHECK_MSG(refused(ct::parse_import(kHeader + body + line), ct::ErrorCode::UnknownEnumToken), line);
  }
  CT_CHECK(refused(ct::parse_import("facility dc-1\nprovenance producer=p origin=authored name=x\n"),
                   ct::ErrorCode::UnknownEnumToken));
}

CT_TEST(a_member_declared_by_an_alias_names_the_element) {
  const auto parsed = ct::parse_import(kHeader +
                                       "group g scope=cooling_loop old-a b\n"
                                       "alias old-a a\n"
                                       "node a cooling_loop kind=primary\nnode b cooling_loop kind=primary\n");
  CT_REQUIRE(parsed.has_value());
  const ct::RedundancyMember& member = parsed->groups[0].members[0];
  CT_CHECK_EQ(member.node.str(), std::string("a"));
  CT_CHECK_EQ(member.declared, std::string("old-a"));
  const ct::Topology topology = build(*parsed);
  CT_CHECK(read_back(topology).digest() == topology.digest());
}

}  // namespace
