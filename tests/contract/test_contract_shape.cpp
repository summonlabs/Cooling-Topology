// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#include "contract/network.hpp"

namespace {

using namespace ct_test;
using namespace ctctest;

// The first error, or Ok.
ct::ErrorCode verdict(const ct::TopologyDraft& draft) {
  const ct::ValidationReport report = ct::Topology::validate_draft(draft);
  return report.primary() == nullptr ? ct::ErrorCode::Ok : report.primary()->code;
}

CT_TEST(an_enumerator_nobody_declared_is_refused_by_the_validation) {
  const auto with = [](ct::NodeAttributes attributes) {
    ct::TopologyDraft draft = loops({"loop:a"}, {});
    draft.nodes.push_back(node("extra", std::move(attributes)));
    return draft;
  };
  ct::CoolingPlantAttributes plant;
  CT_CHECK(verdict(with(plant)) == ct::ErrorCode::Ok);
  plant.kind = static_cast<ct::PlantKind>(4);
  CT_CHECK(verdict(with(plant)) == ct::ErrorCode::UnknownEnumToken);
  ct::CoolingSourceAttributes source;
  source.medium = static_cast<ct::CoolingMedium>(7);
  CT_CHECK(verdict(with(source)) == ct::ErrorCode::UnknownEnumToken);
  ct::ThermalZoneAttributes zone;
  zone.zone_class = static_cast<ct::ZoneClass>(200);
  CT_CHECK(verdict(with(zone)) == ct::ErrorCode::UnknownEnumToken);
  ct::CracAttributes crac;
  crac.placement = static_cast<ct::AirHandlerPlacement>(4);
  CT_CHECK(verdict(with(crac)) == ct::ErrorCode::UnknownEnumToken);
}

CT_TEST(a_reference_no_store_could_read_back_is_refused_by_the_validation) {
  ct::ExternalRef broken;
  broken.kind = ct::ExternalRefKind::Asset;
  broken.identity = "asset-\xff";
  const ct::ExternalRef asset = extref("asset-1", ct::ExternalRefKind::Asset);

  ct::TopologyDraft twice = loops({"loop:a"}, {});
  twice.nodes[0].references = {asset, extref("asset-2", ct::ExternalRefKind::Asset), asset};
  CT_CHECK(verdict(twice) == ct::ErrorCode::DuplicateField);

  ct::TopologyDraft reference = loops({"loop:a"}, {});
  reference.nodes[0].references = {broken};
  CT_CHECK(verdict(reference) == ct::ErrorCode::InvalidUtf8);

  ct::TopologyDraft facility = loops({"loop:a"}, {});
  facility.facility.identity = "dc-\xc3";
  CT_CHECK(verdict(facility) == ct::ErrorCode::InvalidUtf8);

  ct::TopologyDraft source = loops({"loop:a"}, {});
  source.provenance.source_reference = broken;
  CT_CHECK(verdict(source) == ct::ErrorCode::InvalidUtf8);

  ct::TopologyDraft evidence = loops({"loop:a"}, {});
  ct::EvidenceBinding binding;
  binding.producer = "monitor";
  binding.subject = broken;
  evidence.provenance.evidence = {binding};
  CT_CHECK(verdict(evidence) == ct::ErrorCode::InvalidUtf8);

  ct::TopologyDraft sink = loops({"loop:a"}, {});
  add_sink(sink, "sink:s");
  std::get<ct::CoolingSinkAttributes>(sink.nodes[1].attributes).consumer.identity = std::string("rack\0x", 6);
  CT_CHECK(verdict(sink) == ct::ErrorCode::InvalidUtf8);
}

CT_TEST(evidence_recorded_twice_is_found_wherever_it_stands) {
  const auto binding = [](const std::string& subject) {
    auto created = ct::EvidenceBinding::create(ct::EvidenceKind::PowerStateObservation, "monitor",
                                               extref(subject, ct::ExternalRefKind::Asset),
                                               ct::EvidenceGeneration(1), ct::ObservationSequence(1));
    CT_REQUIRE(created.has_value());
    return *created;
  };
  ct::TopologyDraft draft = loops({"loop:a"}, {});
  draft.provenance.evidence = {binding("a"), binding("b"), binding("c")};
  CT_CHECK(verdict(draft) == ct::ErrorCode::Ok);
  draft.provenance.evidence = {binding("a"), binding("b"), binding("c"), binding("a")};
  CT_CHECK(verdict(draft) == ct::ErrorCode::DuplicateField);
}

CT_TEST(the_member_that_breaks_the_independence_is_the_one_that_is_named) {
  // The first member does not exist, so the list of the ones that do is shorter.
  ct::TopologyDraft draft = loops({"loop:s", "loop:x", "loop:y"}, {{"loop:s", "loop:x"}, {"loop:s", "loop:y"}});
  add_group(draft, "group:g", ct::RedundancyScope::CoolingLoop,
            {member("loop:absent"), member("loop:x"), member("loop:y")}, false, true);
  std::string named;
  for (const ct::ValidationIssue& issue : ct::Topology::validate_draft(draft).issues) {
    if (issue.code == ct::ErrorCode::GroupIndependentPathUnproven) {
      named += issue.subject + " ";
    }
  }
  CT_CHECK_EQ(named, std::string("group:g/loop:y "));
}

}  // namespace
