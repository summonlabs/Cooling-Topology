// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#include <functional>

#include "contract/network.hpp"

namespace {

using namespace ct_test;
using namespace ctctest;

ct::TopologyDraft facility() {
  ct::TopologyDraft draft = reference_facility();
  draft.nodes[0].references = {extref("asset-1", ct::ExternalRefKind::Asset)};
  draft.nodes.push_back(plant_node("plant:chp-c"));
  add_changeover(draft, "valve", {"plant:chp-a", "plant:chp-b"}, 1);
  return draft;
}

template <class Attributes>
Attributes& attributes_of(ct::TopologyDraft& draft, const std::string& id) {
  for (ct::Node& node : draft.nodes) {
    if (node.id == nid(id)) {
      return std::get<Attributes>(node.attributes);
    }
  }
  throw TestAborted{"no such node"};
}

CT_TEST(a_change_that_keeps_every_number_is_reported) {
  struct Change {
    ct::DiffChangeKind kind;
    std::string subject;
    std::function<void(ct::TopologyDraft&)> make;
  };
  const std::vector<Change> changes = {
      {ct::DiffChangeKind::NodeChanged, "plant:chp-a",
       [](ct::TopologyDraft& draft) {
         attributes_of<ct::CoolingPlantAttributes>(draft, "plant:chp-a").kind = ct::PlantKind::HybridPlant;
       }},
      {ct::DiffChangeKind::NodeChanged, "pump:p-1",
       [](ct::TopologyDraft& draft) {
         attributes_of<ct::PumpAttributes>(draft, "pump:p-1").role = ct::PumpRole::Standby;
       }},
      {ct::DiffChangeKind::NodeChanged, "crah:ir-1",
       [](ct::TopologyDraft& draft) {
         attributes_of<ct::CrahAttributes>(draft, "crah:ir-1").placement = ct::AirHandlerPlacement::Overhead;
       }},
      {ct::DiffChangeKind::NodeChanged, "zone:cold-aisle-1",
       [](ct::TopologyDraft& draft) {
         attributes_of<ct::ThermalZoneAttributes>(draft, "zone:cold-aisle-1").zone_class = ct::ZoneClass::Pod;
       }},
      {ct::DiffChangeKind::NodeChanged, "sink:rack-a1",
       [](ct::TopologyDraft& draft) {
         attributes_of<ct::CoolingSinkAttributes>(draft, "sink:rack-a1").consumer =
             extref("rack-z9", ct::ExternalRefKind::Consumer);
       }},
      {ct::DiffChangeKind::NodeChanged, "source:facility-water",
       [](ct::TopologyDraft& draft) {
         draft.nodes[0].references = {extref("asset-2", ct::ExternalRefKind::Asset)};
       }},
      {ct::DiffChangeKind::GroupChanged, "group:plants",
       [](ct::TopologyDraft& draft) { draft.groups[0].members[1] = member("plant:chp-c"); }},
      {ct::DiffChangeKind::GroupChanged, "group:plants",
       [](ct::TopologyDraft& draft) { draft.groups[0].members[1] = member("plant:chp-b", "hall-2"); }},
      {ct::DiffChangeKind::GroupChanged, "group:plants",
       [](ct::TopologyDraft& draft) { draft.groups[0].basis = "two plants in two halls"; }},
      {ct::DiffChangeKind::ChangeoverChanged, "valve",
       [](ct::TopologyDraft& draft) {
         draft.changeovers[0].members[1] = endpoint("loop:primary", ct::PortRole::SourceIn);
       }},
  };
  const ct::Topology before = build(facility());
  CT_CHECK(ct::diff_topologies(before, build(facility()))->entries.empty());
  for (const Change& change : changes) {
    ct::TopologyDraft draft = facility();
    change.make(draft);
    const auto diff = ct::diff_topologies(before, build(draft));
    CT_REQUIRE(diff.has_value());
    CT_CHECK_MSG(diff->entries.size() == 1, change.subject + ": " + std::to_string(diff->entries.size()));
    if (diff->entries.size() == 1) {
      CT_CHECK(diff->entries[0].kind == change.kind);
      CT_CHECK_EQ(diff->entries[0].subject, change.subject);
      CT_CHECK(!diff->entries[0].detail.empty());
    }
  }
}

}  // namespace
