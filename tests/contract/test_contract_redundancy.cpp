// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#include "contract/network.hpp"

namespace {

using namespace ct_test;
using namespace ctctest;

CT_TEST(a_member_under_another_name_is_still_a_member) {
  ct::TopologyDraft draft = loops({"a", "b"}, {{"a", "b"}});
  draft.nodes.push_back(cdu_node("cdu"));
  draft.nodes.push_back(cdu_node("spare"));
  draft.nodes.push_back(zone_node("zone"));
  draft.edges.push_back(edge("serve", ct::EdgeKind::Serves, "cdu", ct::PortRole::Server, "zone",
                             ct::PortRole::Served));
  add_alias(draft, "old-cdu", "cdu");
  add_group(draft, "units", ct::RedundancyScope::Distribution, {member("old-cdu"), member("spare")});
  const ct::Topology topology = build(draft);
  const auto membership = ct::redundancy_membership(topology, nid("cdu"));
  CT_REQUIRE(membership.has_value());
  CT_REQUIRE(membership->memberships.size() == 1);
  CT_CHECK_EQ(membership->memberships[0].declared, std::string("old-cdu"));
  CT_CHECK_EQ(text_of(ct::zone_report(topology, nid("zone"))->groups), std::string("units"));
}

CT_TEST(a_failure_domain_of_three_members_is_named_once) {
  ct::TopologyDraft draft = loops({"a", "b", "c", "d"}, {});
  add_group(draft, "group", ct::RedundancyScope::CoolingLoop,
            {member("a", "hall"), member("b", "hall"), member("c", "hall"), member("d", "yard")});
  const auto report = ct::redundancy_group_report(build(draft), gid("group"));
  CT_REQUIRE(report.has_value());
  CT_CHECK_EQ(report->duplicate_failure_domains.size(), std::size_t{1});
}

}  // namespace
