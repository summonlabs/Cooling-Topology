// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.
//
// Small supply networks for the contract cases.
#ifndef COOLING_TOPOLOGY_TESTS_CONTRACT_NETWORK_HPP
#define COOLING_TOPOLOGY_TESTS_CONTRACT_NETWORK_HPP

#include <string>
#include <utility>
#include <vector>

#include "test_support.hpp"

namespace ctctest {

namespace ct = dccp::cooling_topology;

inline void add_loop(ct::TopologyDraft& draft, const std::string& id) {
  draft.nodes.push_back(ct_test::loop_node(id));
}

inline void supply(ct::TopologyDraft& draft, const std::string& id, const std::string& from,
                   const std::string& to) {
  draft.edges.push_back(ct_test::edge(id, ct::EdgeKind::Supplies, from, ct::PortRole::SupplyOut, to,
                                      ct::PortRole::SourceIn));
}

inline void give_back(ct::TopologyDraft& draft, const std::string& id, const std::string& from,
                      const std::string& to) {
  draft.edges.push_back(ct_test::edge(id, ct::EdgeKind::Returns, from, ct::PortRole::HeatOut, to,
                                      ct::PortRole::ReturnIn));
}

inline void contain(ct::TopologyDraft& draft, const std::string& id, const std::string& container,
                    const std::string& contained) {
  draft.edges.push_back(ct_test::edge(id, ct::EdgeKind::Contains, container, ct::PortRole::Container,
                                      contained, ct::PortRole::Contained));
}

// Loops, and a supply edge for each pair. The edges are called e0, e1 and so on.
inline ct::TopologyDraft loops(const std::vector<std::string>& ids,
                               const std::vector<std::pair<std::string, std::string>>& supplies) {
  ct::TopologyDraft draft = ct_test::base_draft();
  for (const std::string& id : ids) {
    add_loop(draft, id);
  }
  for (std::size_t index = 0; index < supplies.size(); ++index) {
    supply(draft, "e" + std::to_string(index), supplies[index].first, supplies[index].second);
  }
  return draft;
}

// A sink in a zone of its own.
inline void add_sink(ct::TopologyDraft& draft, const std::string& id) {
  draft.nodes.push_back(ct_test::sink_node(id, "consumer-of-" + id));
  draft.nodes.push_back(ct_test::zone_node("zone-of-" + id));
  contain(draft, "place-of-" + id, "zone-of-" + id, id);
}

inline void add_alias(ct::TopologyDraft& draft, const std::string& id, const std::string& target) {
  ct::Alias alias;
  alias.id = ct_test::aid(id);
  alias.target = ct_test::nid(target);
  draft.aliases.push_back(alias);
}

inline ct::RedundancyMember member(const std::string& node, const std::string& domain = {}) {
  ct::RedundancyMember value;
  value.node = ct_test::nid(node);
  value.declared = node;
  if (!domain.empty()) {
    value.failure_domain = ct_test::extref(domain, ct::ExternalRefKind::FailureDomain);
  }
  return value;
}

inline void add_group(ct::TopologyDraft& draft, const std::string& id, ct::RedundancyScope scope,
                      std::vector<ct::RedundancyMember> members, bool distinct_domains = false,
                      bool independent_sources = false) {
  auto group = ct::RedundancyGroup::create(ct_test::gid(id), ct::RedundancyScheme::NPlusOne, scope, "", "",
                                           std::move(members), distinct_domains, independent_sources);
  CT_REQUIRE(group.has_value());
  draft.groups.push_back(*group);
}

inline void add_changeover(ct::TopologyDraft& draft, const std::string& id,
                           const std::vector<std::string>& nodes, std::uint32_t max_concurrent) {
  std::vector<ct::Endpoint> members;
  for (const std::string& node : nodes) {
    members.push_back(ct_test::endpoint(node, ct::PortRole::SourceIn));
  }
  auto group = ct::ChangeoverGroup::create(ct_test::cid(id), "", members, max_concurrent);
  CT_REQUIRE(group.has_value());
  draft.changeovers.push_back(*group);
}

template <class Id>
std::string text_of(const std::vector<Id>& ids) {
  std::string text;
  for (const Id& id : ids) {
    text += (text.empty() ? "" : " ") + id.str();
  }
  return text;
}

template <class T>
bool refused(const ct::Result<T>& result, ct::ErrorCode code) {
  return !result.has_value() && result.error().code() == code;
}

}  // namespace ctctest

#endif  // COOLING_TOPOLOGY_TESTS_CONTRACT_NETWORK_HPP
