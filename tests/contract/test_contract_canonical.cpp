// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#include "contract/network.hpp"
#include "contract/scratch.hpp"
#include "dccp/cooling_topology/canonical.hpp"
#include "dccp/cooling_topology/mutation.hpp"
#include "store_support.hpp"

namespace {

using namespace ct_test;
using namespace ctctest;

ct::EvidenceBinding flow_evidence(const std::string& subject, std::uint64_t generation = 1) {
  auto binding = ct::EvidenceBinding::create(ct::EvidenceKind::FlowObservation, "airflow-control/1.0.0",
                                             extref(subject, ct::ExternalRefKind::Asset),
                                             ct::EvidenceGeneration(generation), ct::ObservationSequence(1));
  CT_REQUIRE(binding.has_value());
  return *binding;
}

CT_TEST(a_design_temperature_below_zero_can_be_published_and_read) {
  const Scratch scratch;
  ct::TopologyDraft draft = reference_facility();
  for (ct::Node& node : draft.nodes) {
    if (node.id == nid("loop:primary")) {
      std::get<ct::CoolingLoopAttributes>(node.attributes).design_supply_temperature = ct::MilliCelsius(-12500);
    }
    if (node.id == nid("loop:secondary")) {
      std::get<ct::CoolingLoopAttributes>(node.attributes).max_acceptable_supply_temperature =
          ct::MilliCelsius(ct::MilliCelsius::kMinValue + 9999999);
    }
  }
  auto created = create_store(scratch.file("store"));
  CT_REQUIRE(created.has_value());
  Store store = std::move(created.value());
  CT_REQUIRE(publish_draft(store, "below-zero", draft).has_value());
  const auto head = store.head();
  CT_REQUIRE(head.has_value());
  CT_CHECK(ct::declared_supply_temperature(*head->find_node(nid("loop:primary"))) == ct::MilliCelsius(-12500));
  CT_CHECK(ct::declared_max_supply_temperature(*head->find_node(nid("loop:secondary"))) == ct::MilliCelsius(-1));
}

CT_TEST(the_order_of_the_evidence_is_no_new_content) {
  ct::TopologyDraft draft = reference_facility();
  draft.provenance.evidence = {flow_evidence("valve-2"), flow_evidence("valve-1"), flow_evidence("valve-1", 2)};
  ct::TopologyDraft reversed = draft;
  std::reverse(reversed.provenance.evidence.begin(), reversed.provenance.evidence.end());
  CT_CHECK(build(draft).digest() == build(reversed).digest());
  CT_CHECK(ct::mutation_content_digest(draft) == ct::mutation_content_digest(reversed));
}

CT_TEST(a_connection_declared_twice_through_an_alias_is_refused_but_a_stored_one_is_read) {
  ct::TopologyDraft draft = loops({"loop:a", "loop:b"}, {{"loop:a", "loop:b"}});
  add_alias(draft, "old-b", "loop:b");
  const ct::Topology once = build(draft);
  supply(draft, "again", "loop:a", "old-b");
  CT_CHECK(refused(try_build(draft), ct::ErrorCode::DuplicateEdge));

  // The first release published such a generation. It stays readable.
  const auto tables = ct::canonical_order(draft);
  CT_REQUIRE(tables.has_value());
  const auto payload = ct::encode_topology(once.header(), tables->nodes, tables->edges, tables->groups,
                                           tables->aliases, tables->changeovers);
  CT_REQUIRE(payload.has_value());
  const auto file = ct::encode_generation_file(*payload);
  CT_REQUIRE(file.has_value());
  const auto read = ct::Topology::decode(*file);
  CT_REQUIRE(read.has_value());
  CT_CHECK_EQ(read->edge_count(), std::size_t{2});
}

}  // namespace
