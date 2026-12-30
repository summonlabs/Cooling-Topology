// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#include "dccp/cooling_topology/query.hpp"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dccp/cooling_topology/limits.hpp"
#include "dccp/cooling_topology/text.hpp"
#include "graph_internal.hpp"
#include "validate_internal.hpp"

namespace dccp::cooling_topology {
namespace {

using internal::GraphIndex;
using internal::kNoNode;
using internal::NodeIndex;

constexpr EdgeKind kSuppliesKinds[] = {EdgeKind::Supplies};

/// Everything a query needs, derived once from an immutable generation.
struct QueryContext {
  const Topology* topology = nullptr;
  GraphIndex graph;

  static QueryContext build(const Topology& topology) {
    QueryContext context;
    context.topology = &topology;
    context.graph.build(topology.nodes(), topology.edges(), topology.aliases());
    return context;
  }

  Result<std::uint32_t> lookup(const NodeId& identity) const {
    const auto found = graph.identities().find(identity.value());
    if (!found.has_value()) {
      return Error(ErrorCode::NotFound, "identity names neither a node nor an alias in this generation")
          .with_subject(identity.str());
    }
    return *found;
  }

  const Node& node(std::uint32_t index) const { return graph.nodes()[index]; }
  std::size_t node_count() const { return graph.node_count(); }
};

std::vector<std::uint32_t> sorted_unique(std::vector<std::uint32_t> values) {
  std::sort(values.begin(), values.end());
  values.erase(std::unique(values.begin(), values.end()), values.end());
  return values;
}

std::vector<NodeId> to_ids(const QueryContext& context, const std::vector<std::uint32_t>& indices) {
  std::vector<NodeId> ids;
  ids.reserve(indices.size());
  for (const std::uint32_t index : indices) {
    ids.push_back(context.node(index).id);
  }
  return ids;
}

bool hosts_pump(const QueryContext& context, std::uint32_t index) {
  const std::vector<Edge>& edges = context.graph.edges();
  for (const std::uint32_t edge : context.graph.out_edges(index)) {
    if (edges[edge].kind == EdgeKind::Pumps) {
      return true;
    }
  }
  return false;
}

/// The structural sources that can reach an element. Never cut: the walk visits
/// an element once, and an answer made of some of the sources would call members
/// independent that are not.
std::vector<std::uint32_t> sources_of(const QueryContext& context, std::uint32_t node) {
  return internal::member_source_set(context.graph, node, limits::kMaxTraversalNodes).sources;
}

/// The sources that appear in more than one of the sets, ascending.
std::vector<std::uint32_t> shared_by_two(const std::vector<std::vector<std::uint32_t>>& sets) {
  std::vector<std::uint32_t> all;
  for (const std::vector<std::uint32_t>& set : sets) {
    all.insert(all.end(), set.begin(), set.end());  // a set holds a source once
  }
  std::sort(all.begin(), all.end());
  std::vector<std::uint32_t> shared;
  for (std::size_t index = 1; index < all.size(); ++index) {
    if (all[index] == all[index - 1] && (shared.empty() || shared.back() != all[index])) {
      shared.push_back(all[index]);
    }
  }
  return shared;
}

/// The declared changeover groups by endpoint. An endpoint is the element and
/// the port, whichever of its names the element is spelled with.
struct ChangeoverIndex {
  struct Membership {
    std::uint32_t group = 0;
    std::uint32_t member = 0;
    bool exclusive = false;  ///< at most one member of the group can be selected
  };
  std::map<std::pair<std::uint32_t, PortRole>, std::vector<Membership>> by_endpoint;

  static ChangeoverIndex build(const QueryContext& context) {
    ChangeoverIndex index;
    const std::vector<ChangeoverGroup>& groups = context.topology->changeovers();
    for (std::uint32_t group = 0; group < groups.size(); ++group) {
      for (std::uint32_t member = 0; member < groups[group].members.size(); ++member) {
        const Endpoint& endpoint = groups[group].members[member];
        const auto node = context.graph.identities().find(endpoint.node.value());
        if (node.has_value()) {
          index.by_endpoint[{*node, endpoint.port}].push_back(
              Membership{group, member, groups[group].max_concurrent == 1});
        }
      }
    }
    return index;
  }

  /// The memberships of both endpoints of an edge.
  std::vector<Membership> of_edge(const QueryContext& context, std::uint32_t edge) const {
    std::vector<Membership> result;
    const Edge& record = context.graph.edges()[edge];
    for (const auto& key : {std::pair{context.graph.from_of(edge), record.from.port},
                            std::pair{context.graph.to_of(edge), record.to.port}}) {
      if (const auto found = by_endpoint.find(key); found != by_endpoint.end()) {
        result.insert(result.end(), found->second.begin(), found->second.end());
      }
    }
    return result;
  }
};

constexpr std::uint32_t kUnreachable = UINT32_MAX;

/// For every element the number of edges of one kind on the shortest way from
/// it to the target, or kUnreachable. Exact: it visits an element once.
std::vector<std::uint32_t> distances_to(const QueryContext& context, std::uint32_t target, EdgeKind kind) {
  std::vector<std::uint32_t> distance(context.node_count(), kUnreachable);
  std::vector<std::uint32_t> queue;
  distance[target] = 0;
  queue.push_back(target);
  for (std::size_t head = 0; head < queue.size(); ++head) {
    const std::uint32_t node = queue[head];
    for (const std::uint32_t edge : context.graph.in_edges(node)) {
      const std::uint32_t other = context.graph.from_of(edge);
      if (context.graph.edges()[edge].kind != kind || other == kNoNode || distance[other] != kUnreachable) {
        continue;
      }
      distance[other] = distance[node] + 1;
      queue.push_back(other);
    }
  }
  return distance;
}

std::size_t path_depth_bound(const QueryOptions& options) {
  return std::min(options.max_depth, limits::kMaxPathLength);
}

/// The path along the given edges, with everything a path reports.
CoolingPath describe_path(const QueryContext& context, const ChangeoverIndex& changeovers,
                          std::uint32_t origin, const std::vector<std::uint32_t>& edges,
                          std::size_t origin_source_count) {
  CoolingPath path;
  path.nodes.reserve(edges.size() + 1);
  path.edges.reserve(edges.size());
  path.nodes.push_back(context.node(origin).id);
  path.passes_pump_host = hosts_pump(context, origin);
  for (const std::uint32_t edge : edges) {
    const std::uint32_t node = context.graph.to_of(edge);
    path.nodes.push_back(context.node(node).id);
    path.edges.push_back(context.graph.edges()[edge].id);
    path.passes_pump_host = path.passes_pump_host || hosts_pump(context, node);
    path.crosses_changeover = path.crosses_changeover || !changeovers.of_edge(context, edge).empty();
  }
  path.origin_source_count = origin_source_count;
  return path;
}

/// Bounded depth-first enumeration of simple supply paths from origin to target.
///
/// Supplies edges form a DAG (enforced by validation), so the enumeration
/// terminates. It only ever enters an element from which the target can still be
/// reached within the length bound, so every step belongs to a path that is
/// reported and a branch that is too long never hides a shorter one. The bounds
/// on paths, length and expanded elements keep an adversarial graph from
/// exhausting time or memory.
struct PathSearch {
  const QueryContext* context = nullptr;
  const QueryOptions* options = nullptr;
  std::uint32_t target = kNoNode;
  std::vector<std::uint32_t> distance;  ///< supply edges left to the target
  std::vector<std::vector<std::uint32_t>> paths;
  bool truncated = false;
  std::size_t budget = 0;

  std::vector<std::uint32_t> stack_edges;
  bool stopped = false;

  void expand(std::uint32_t current) {
    if (paths.size() >= options->max_paths) {
      truncated = stopped = true;
      return;
    }
    if (current == target) {
      paths.push_back(stack_edges);
      return;
    }
    if (budget == 0) {
      truncated = stopped = true;
      return;
    }
    --budget;
    const std::vector<Edge>& edges = context->graph.edges();
    for (const std::uint32_t edge : context->graph.out_edges(current)) {
      if (edges[edge].kind != EdgeKind::Supplies) {
        continue;
      }
      const std::uint32_t next = context->graph.to_of(edge);
      if (next == kNoNode || distance[next] == kUnreachable) {
        continue;
      }
      if (stack_edges.size() + 1 + distance[next] > path_depth_bound(*options)) {
        truncated = true;
        continue;
      }
      stack_edges.push_back(edge);
      expand(next);
      stack_edges.pop_back();
      if (stopped) {
        return;
      }
    }
  }
};

/// The first return path in edge order that stays within the length bound, or
/// nothing when every return path is longer. distance holds the return edges
/// left to the target, so no step of the walk is ever taken back.
std::optional<std::vector<std::uint32_t>> find_return_path(const QueryContext& context, std::uint32_t from,
                                                           const std::vector<std::uint32_t>& distance,
                                                           const QueryOptions& options) {
  const std::size_t bound = path_depth_bound(options);
  if (distance[from] == kUnreachable || distance[from] > bound) {
    return std::nullopt;
  }
  std::vector<std::uint32_t> edges;
  std::uint32_t current = from;
  while (distance[current] != 0) {
    for (const std::uint32_t edge : context.graph.out_edges(current)) {
      const std::uint32_t next = context.graph.to_of(edge);
      if (context.graph.edges()[edge].kind == EdgeKind::Returns && next != kNoNode &&
          distance[next] != kUnreachable && edges.size() + 1 + distance[next] <= bound) {
        edges.push_back(edge);
        current = next;
        break;
      }
    }
  }
  return edges;
}

const char* claim_statement(ClaimClass claim) noexcept {
  return claim == ClaimClass::StructurallyPossible
             ? "structural possibility only: the relationship exists in this generation and is not "
               "asserted to be operating, flowing, capable, eligible, safe or authorized"
             : "structural impossibility: no such relationship exists in this generation for any "
               "operating state";
}

}  // namespace

// ---------------------------------------------------------------------------
// Vocabulary
// ---------------------------------------------------------------------------

std::string_view to_token(ClaimClass value) noexcept {
  return value == ClaimClass::StructurallyPossible ? std::string_view("structurally_possible")
                                                   : std::string_view("structurally_impossible");
}

std::string_view claim_class_statement(ClaimClass value) noexcept { return claim_statement(value); }

std::string_view to_token(ExclusivityReason reason) noexcept {
  return reason == ExclusivityReason::SharedChangeoverGroup ? std::string_view("shared_changeover_group")
                                                            : std::string_view("unknown");
}

std::string_view to_token(RedundancyVerdict verdict) noexcept {
  switch (verdict) {
    case RedundancyVerdict::DeclarationConsistent:
      return "declaration_consistent";
    case RedundancyVerdict::DeclarationViolated:
      return "declaration_violated";
    case RedundancyVerdict::IndependenceUnproven:
      return "independence_unproven";
    default:
      return "unknown";
  }
}

std::string_view to_token(SinkFeedVerdict verdict) noexcept {
  switch (verdict) {
    case SinkFeedVerdict::SingleFeed:
      return "single_feed";
    case SinkFeedVerdict::MultipleIndependentFeeds:
      return "multiple_independent_feeds";
    case SinkFeedVerdict::MultipleFeedsSharingDependency:
      return "multiple_feeds_sharing_dependency";
    case SinkFeedVerdict::NoStructuralFeed:
      return "no_structural_feed";
    default:
      return "unknown";
  }
}

std::string_view to_token(ZoneVerdict verdict) noexcept {
  switch (verdict) {
    case ZoneVerdict::Served:
      return "served";
    case ZoneVerdict::NoServingElement:
      return "no_serving_element";
    case ZoneVerdict::NoContainedSink:
      return "no_contained_sink";
    case ZoneVerdict::Unpopulated:
      return "unpopulated";
    default:
      return "unknown";
  }
}

// ---------------------------------------------------------------------------
// Reachability
// ---------------------------------------------------------------------------

Result<UpstreamResult> upstream_of(const Topology& topology, const NodeId& identity,
                                   const QueryOptions& options) {
  const QueryContext context = QueryContext::build(topology);
  CT_TRY(origin, context.lookup(identity));
  UpstreamResult result;
  result.origin = context.node(origin).id;
  const internal::TraversalResult traversal = internal::traverse(context.graph, origin, kSuppliesKinds, true,
                                                                 options.max_depth, options.max_results);
  result.truncated = traversal.truncated;
  for (std::size_t index = 0; index < traversal.visited.size(); ++index) {
    ReachedElement element;
    element.node = context.node(traversal.visited[index]).id;
    element.depth = traversal.depth[index];
    element.via_edge = context.graph.edges()[traversal.via_edge[index]].id;
    element.entered_port = context.graph.edges()[traversal.via_edge[index]].from.port;
    result.elements.push_back(std::move(element));
  }
  result.claim = result.elements.empty() ? ClaimClass::StructurallyImpossible : ClaimClass::StructurallyPossible;
  return result;
}

Result<DownstreamResult> downstream_of(const Topology& topology, const NodeId& identity,
                                       const QueryOptions& options) {
  const QueryContext context = QueryContext::build(topology);
  CT_TRY(origin, context.lookup(identity));
  DownstreamResult result;
  result.origin = context.node(origin).id;
  const internal::TraversalResult traversal = internal::traverse(context.graph, origin, kSuppliesKinds, false,
                                                                 options.max_depth, options.max_results);
  result.truncated = traversal.truncated;
  for (std::size_t index = 0; index < traversal.visited.size(); ++index) {
    ReachedElement element;
    element.node = context.node(traversal.visited[index]).id;
    element.depth = traversal.depth[index];
    element.via_edge = context.graph.edges()[traversal.via_edge[index]].id;
    element.entered_port = context.graph.edges()[traversal.via_edge[index]].to.port;
    result.elements.push_back(std::move(element));
  }
  result.claim = result.elements.empty() ? ClaimClass::StructurallyImpossible : ClaimClass::StructurallyPossible;
  return result;
}

Result<std::vector<NodeId>> sources_serving(const Topology& topology, const NodeId& identity,
                                            const QueryOptions&) {
  const QueryContext context = QueryContext::build(topology);
  CT_TRY(node, context.lookup(identity));
  return to_ids(context, sources_of(context, node));
}

// ---------------------------------------------------------------------------
// Paths
// ---------------------------------------------------------------------------

Result<PathQueryResult> possible_supply_paths(const Topology& topology, const NodeId& from, const NodeId& to,
                                              const QueryOptions& options) {
  const QueryContext context = QueryContext::build(topology);
  CT_TRY(origin, context.lookup(from));
  CT_TRY(target, context.lookup(to));
  PathQueryResult result;
  result.from = context.node(origin).id;
  result.to = context.node(target).id;

  result.reachable_sources = to_ids(context, sources_of(context, target));
  result.claim = ClaimClass::StructurallyImpossible;
  if (origin == target) {
    return result;
  }
  PathSearch search;
  search.context = &context;
  search.options = &options;
  search.target = target;
  search.distance = distances_to(context, target, EdgeKind::Supplies);
  search.budget = options.max_search_nodes;
  if (search.distance[origin] == kUnreachable) {
    return result;
  }
  // The claim is about the graph and not about how much of it was enumerated.
  result.claim = ClaimClass::StructurallyPossible;
  search.expand(origin);
  result.truncated = search.truncated;

  const ChangeoverIndex changeovers = ChangeoverIndex::build(context);
  const std::size_t origin_sources = internal::structural_sources_reaching(context.graph, origin,
                                                                          limits::kMaxTraversalNodes)
                                         .sources.size();
  // For every path the members of exclusive groups it goes through.
  std::vector<std::vector<std::pair<std::uint32_t, std::uint32_t>>> selected;
  for (const std::vector<std::uint32_t>& edges : search.paths) {
    result.paths.push_back(describe_path(context, changeovers, origin, edges, origin_sources));
    std::vector<std::pair<std::uint32_t, std::uint32_t>> members;
    for (const std::uint32_t edge : edges) {
      for (const ChangeoverIndex::Membership& entry : changeovers.of_edge(context, edge)) {
        if (entry.exclusive) {
          members.emplace_back(entry.group, entry.member);
        }
      }
    }
    std::sort(members.begin(), members.end());
    members.erase(std::unique(members.begin(), members.end()), members.end());
    selected.push_back(std::move(members));
  }
  for (std::size_t first = 0; first < selected.size(); ++first) {
    for (std::size_t second = first + 1; second < selected.size(); ++second) {
      std::uint32_t reported = kUnreachable;
      for (const auto& lhs : selected[first]) {
        for (const auto& rhs : selected[second]) {
          if (lhs.first != rhs.first || lhs.second == rhs.second || lhs.first == reported) {
            continue;
          }
          reported = lhs.first;
          PathPairExclusivity pair;
          pair.first = first;
          pair.second = second;
          pair.reason = ExclusivityReason::SharedChangeoverGroup;
          pair.witness = topology.changeovers()[lhs.first].id.str();
          result.exclusive_pairs.push_back(std::move(pair));
        }
      }
    }
  }
  return result;
}

Result<CircuitQueryResult> possible_circuits(const Topology& topology, const NodeId& from, const NodeId& to,
                                             const QueryOptions& options) {
  const QueryContext context = QueryContext::build(topology);
  CT_TRY(origin, context.lookup(from));
  CT_TRY(target, context.lookup(to));
  CircuitQueryResult result;
  result.from = context.node(origin).id;
  result.to = context.node(target).id;
  if (origin == target) {
    result.claim = ClaimClass::StructurallyImpossible;
    return result;
  }

  const std::vector<std::uint32_t> back = distances_to(context, origin, EdgeKind::Returns);
  if (back[target] == kUnreachable) {
    result.claim = ClaimClass::StructurallyImpossible;
    return result;
  }
  QueryOptions path_options = options;
  path_options.max_paths = std::min(options.max_paths, limits::kMaxPathCount);
  CT_TRY(supply, possible_supply_paths(topology, from, to, path_options));
  // A circuit exists when both of its halves do, however many of them the
  // bounds let through.
  result.claim = supply.claim;
  if (supply.claim == ClaimClass::StructurallyImpossible) {
    return result;
  }
  result.truncated = supply.truncated;
  const auto return_edges = find_return_path(context, target, back, options);
  if (!return_edges.has_value()) {
    result.truncated = true;
    return result;
  }
  const ChangeoverIndex changeovers = ChangeoverIndex::build(context);
  for (const CoolingPath& path : supply.paths) {
    CoolingCircuit circuit;
    circuit.supply_nodes = path.nodes;
    circuit.supply_edges = path.edges;
    circuit.crosses_changeover = path.crosses_changeover;
    circuit.return_nodes.push_back(context.node(target).id);
    for (const std::uint32_t edge : *return_edges) {
      circuit.return_nodes.push_back(context.node(context.graph.to_of(edge)).id);
      circuit.return_edges.push_back(context.graph.edges()[edge].id);
      circuit.crosses_changeover =
          circuit.crosses_changeover || !changeovers.of_edge(context, edge).empty();
    }
    result.circuits.push_back(std::move(circuit));
  }
  return result;
}

Result<IndependentPathResult> independent_supply_paths(const Topology& topology, const NodeId& from,
                                                       const NodeId& to, const QueryOptions& options) {
  const QueryContext context = QueryContext::build(topology);
  CT_TRY(origin, context.lookup(from));
  CT_TRY(target, context.lookup(to));
  IndependentPathResult result;
  result.from = context.node(origin).id;
  result.to = context.node(target).id;
  if (origin == target) {
    return result;
  }

  const std::vector<std::uint32_t> distance = distances_to(context, target, EdgeKind::Supplies);
  if (distance[origin] == kUnreachable) {
    return result;
  }
  const std::vector<Edge>& table = context.graph.edges();
  std::vector<std::uint8_t> used(table.size(), 0);  // the edges of the routes found so far
  std::size_t budget = options.max_search_nodes;
  const std::size_t limit = std::min(options.max_paths, limits::kMaxPathCount);
  bool exhausted = false;

  // Looks for one more route. A route found earlier can block two others, so the
  // search may also walk an edge in use backwards, which hands that part of the
  // earlier route over. Only that makes the count the largest one there is.
  const auto find_another = [&](bool take) {
    std::vector<std::uint32_t> via(context.node_count(), kNoNode);
    std::vector<std::uint8_t> seen(context.node_count(), 0);
    std::vector<std::uint32_t> frontier{origin};
    seen[origin] = 1;
    while (!frontier.empty() && seen[target] == 0) {
      std::vector<std::uint32_t> next;
      for (const std::uint32_t node : frontier) {
        if (budget == 0) {
          exhausted = true;
          return false;
        }
        --budget;
        const auto reach = [&](std::uint32_t edge, std::uint32_t other) {
          if (other != kNoNode && seen[other] == 0 && distance[other] != kUnreachable) {
            seen[other] = 1;
            via[other] = edge;
            next.push_back(other);
          }
        };
        for (const std::uint32_t edge : context.graph.out_edges(node)) {
          if (table[edge].kind == EdgeKind::Supplies && used[edge] == 0) {
            reach(edge, context.graph.to_of(edge));
          }
        }
        for (const std::uint32_t edge : context.graph.in_edges(node)) {
          if (table[edge].kind == EdgeKind::Supplies && used[edge] != 0) {
            reach(edge, context.graph.from_of(edge));
          }
        }
        if (seen[target] != 0) {
          break;
        }
      }
      std::sort(next.begin(), next.end());
      frontier.swap(next);
    }
    if (seen[target] == 0) {
      return false;
    }
    for (std::uint32_t node = target; take && node != origin;) {
      const std::uint32_t edge = via[node];
      const bool forward = used[edge] == 0;
      used[edge] = forward ? 1 : 0;
      node = forward ? context.graph.from_of(edge) : context.graph.to_of(edge);
    }
    return true;
  };
  std::size_t count = 0;
  while (count < limit && find_another(true)) {
    ++count;
  }
  result.truncated = exhausted || (count == limit && find_another(false)) || exhausted;

  // The edges in use form exactly that many routes; the shortest comes first.
  const ChangeoverIndex changeovers = ChangeoverIndex::build(context);
  const std::size_t origin_sources = internal::structural_sources_reaching(context.graph, origin,
                                                                          limits::kMaxTraversalNodes)
                                         .sources.size();
  while (result.paths.size() < count) {
    std::vector<std::uint32_t> via(context.node_count(), kNoNode);
    std::vector<std::uint32_t> frontier{origin};
    while (!frontier.empty() && via[target] == kNoNode) {
      std::vector<std::uint32_t> next;
      for (const std::uint32_t node : frontier) {
        for (const std::uint32_t edge : context.graph.out_edges(node)) {
          const std::uint32_t other = context.graph.to_of(edge);
          if (used[edge] != 0 && via[other] == kNoNode) {
            via[other] = edge;
            next.push_back(other);
          }
        }
      }
      std::sort(next.begin(), next.end());
      frontier.swap(next);
    }
    std::vector<std::uint32_t> edges;
    for (std::uint32_t node = target; node != origin; node = context.graph.from_of(via[node])) {
      edges.push_back(via[node]);
      used[via[node]] = 0;
    }
    std::reverse(edges.begin(), edges.end());
    result.paths.push_back(describe_path(context, changeovers, origin, edges, origin_sources));
  }
  result.path_count = result.paths.size();
  if (result.path_count > 0) {
    result.claim = ClaimClass::StructurallyPossible;
  }
  return result;
}

// ---------------------------------------------------------------------------
// Dependency analysis
// ---------------------------------------------------------------------------

Result<CommonDependencyResult> common_dependencies(const Topology& topology,
                                                   const std::vector<NodeId>& subjects,
                                                   const QueryOptions& options) {
  if (subjects.empty()) {
    return Error(ErrorCode::EmptyInput, "common-dependency query needs at least one subject");
  }
  if (subjects.size() > limits::kMaxPathQuerySubjects) {
    return Error(ErrorCode::LimitExceeded, "common-dependency query names more subjects than the bound");
  }
  const QueryContext context = QueryContext::build(topology);
  CommonDependencyResult result;
  std::vector<std::uint32_t> resolved;
  for (const NodeId& subject : subjects) {
    CT_TRY(node, context.lookup(subject));
    resolved.push_back(node);
    result.subjects.push_back(context.node(node).id);
  }

  std::vector<std::uint32_t> common;
  for (std::size_t index = 0; index < resolved.size(); ++index) {
    const internal::TraversalResult traversal = internal::traverse(
        context.graph, resolved[index], kSuppliesKinds, true, options.max_depth, options.max_results);
    result.truncated = result.truncated || traversal.truncated;
    std::vector<std::uint32_t> ancestors = sorted_unique(traversal.visited);
    if (index == 0) {
      common = std::move(ancestors);
      continue;
    }
    std::vector<std::uint32_t> intersection;
    std::set_intersection(common.begin(), common.end(), ancestors.begin(), ancestors.end(),
                          std::back_inserter(intersection));
    common = std::move(intersection);
  }
  for (const std::uint32_t node : common) {
    if (std::find(resolved.begin(), resolved.end(), node) != resolved.end()) {
      continue;
    }
    result.dependencies.push_back(context.node(node).id);
  }
  result.claim =
      result.dependencies.empty() ? ClaimClass::StructurallyImpossible : ClaimClass::StructurallyPossible;
  return result;
}

Result<SinglePointResult> single_points_of_structural_dependency(const Topology& topology,
                                                                const std::vector<NodeId>& subjects,
                                                                const QueryOptions& options) {
  if (subjects.empty()) {
    return Error(ErrorCode::EmptyInput, "dependency-point query needs at least one subject");
  }
  if (subjects.size() > limits::kMaxPathQuerySubjects) {
    return Error(ErrorCode::LimitExceeded, "dependency-point query names more subjects than the bound");
  }
  const QueryContext context = QueryContext::build(topology);
  SinglePointResult result;
  std::vector<std::uint32_t> resolved;
  for (const NodeId& subject : subjects) {
    CT_TRY(node, context.lookup(subject));
    resolved.push_back(node);
    result.subjects.push_back(context.node(node).id);
  }

  // Candidates are the structural ancestors of the subjects: only an element
  // that can reach every subject can be a shared dependency of all of them.
  std::vector<std::uint32_t> candidates;
  for (const std::uint32_t subject : resolved) {
    const internal::TraversalResult traversal = internal::traverse(
        context.graph, subject, kSuppliesKinds, true, options.max_depth, options.max_results);
    result.truncated = result.truncated || traversal.truncated;
    candidates.insert(candidates.end(), traversal.visited.begin(), traversal.visited.end());
  }
  candidates = sorted_unique(std::move(candidates));
  if (candidates.size() > options.max_candidates) {
    candidates.resize(options.max_candidates);
    result.truncated = true;
  }

  const std::vector<Edge>& table = context.graph.edges();
  // Everything upstream of a subject, whatever the bounds above cut: a route
  // that is left out would make an element look indispensable. Nothing outside
  // of it can lie on a route to a subject.
  std::vector<std::uint8_t> relevant(context.node_count(), 0);
  for (const std::uint32_t subject : resolved) {
    relevant[subject] = 1;
    const internal::TraversalResult closure = internal::traverse(
        context.graph, subject, kSuppliesKinds, true, limits::kMaxTraversalNodes, limits::kMaxTraversalNodes);
    for (const std::uint32_t node : closure.visited) {
      relevant[node] = 1;
    }
  }
  std::vector<std::uint32_t> origins = internal::origin_nodes(context.graph);
  origins.erase(std::remove_if(origins.begin(), origins.end(),
                               [&relevant](std::uint32_t origin) { return relevant[origin] == 0; }),
                origins.end());
  for (const std::uint32_t candidate : candidates) {
    std::vector<std::uint8_t> reached(context.node_count(), 0);
    std::vector<std::uint32_t> frontier;
    for (const std::uint32_t origin : origins) {
      if (origin == candidate || reached[origin] != 0) {
        continue;
      }
      reached[origin] = 1;
      frontier.push_back(origin);
    }
    std::size_t budget = options.max_search_nodes;
    bool exhausted = false;
    while (!frontier.empty() && !exhausted) {
      std::vector<std::uint32_t> next;
      for (const std::uint32_t node : frontier) {
        if (budget == 0) {
          exhausted = true;
          break;
        }
        --budget;
        for (const std::uint32_t edge : context.graph.out_edges(node)) {
          if (table[edge].kind != EdgeKind::Supplies) {
            continue;
          }
          const std::uint32_t other = context.graph.to_of(edge);
          if (other == kNoNode || other == candidate || relevant[other] == 0 || reached[other] != 0) {
            continue;
          }
          reached[other] = 1;
          next.push_back(other);
        }
      }
      std::sort(next.begin(), next.end());
      frontier.swap(next);
    }
    if (exhausted) {
      result.truncated = true;
      continue;
    }
    DependencyPoint point;
    point.node = context.node(candidate).id;
    point.is_structural_source = std::find(origins.begin(), origins.end(), candidate) != origins.end();
    std::size_t probed = 0;
    for (const std::uint32_t subject : resolved) {
      if (subject == candidate) {
        continue;
      }
      const NodeKind kind = context.node(subject).kind();
      // A subject that can neither deliver nor receive medium has no supply
      // source to lose; reporting it as disconnected would be an unsupported
      // claim, so it is not probed at all.
      if (!is_supplier_kind(kind) && !is_consumer_kind(kind)) {
        continue;
      }
      // Neither has a consumer nothing feeds: it had no source before either.
      const std::span<const std::uint32_t> incoming = context.graph.in_edges(subject);
      if (!is_supplier_kind(kind) &&
          std::none_of(incoming.begin(), incoming.end(), [&table](std::uint32_t edge) {
            return table[edge].kind == EdgeKind::Supplies;
          })) {
        continue;
      }
      ++probed;
      if (reached[subject] == 0) {
        point.disconnected_subjects.push_back(context.node(subject).id);
      }
    }
    if (!point.disconnected_subjects.empty()) {
      point.disconnects_all_subjects = probed > 0 && point.disconnected_subjects.size() == probed;
      result.points.push_back(std::move(point));
    }
  }
  result.claim = result.points.empty() ? ClaimClass::StructurallyImpossible : ClaimClass::StructurallyPossible;
  return result;
}

// ---------------------------------------------------------------------------
// Redundancy
// ---------------------------------------------------------------------------

Result<RedundancyMembershipResult> redundancy_membership(const Topology& topology, const NodeId& identity) {
  CT_TRY(canonical, topology.resolve(identity));
  RedundancyMembershipResult result;
  result.node = canonical;
  for (const RedundancyGroup& group : topology.groups()) {
    for (std::size_t index = 0; index < group.members.size(); ++index) {
      const Result<NodeId> member = topology.resolve(group.members[index].node);
      if (member.has_value() && *member == canonical) {
        GroupMembership membership;
        membership.group = group.id;
        membership.member_index = index;
        membership.declared = group.members[index].declared;
        result.memberships.push_back(std::move(membership));
      }
    }
  }
  return result;
}

Result<RedundancyGroupReport> redundancy_group_report(const Topology& topology,
                                                      const RedundancyGroupId& group_id,
                                                      const QueryOptions&) {
  const RedundancyGroup* group = topology.find_group(group_id);
  if (group == nullptr) {
    return Error(ErrorCode::NotFound, "redundancy group is not present in this generation")
        .with_subject(group_id.str());
  }
  const QueryContext context = QueryContext::build(topology);
  RedundancyGroupReport report;
  report.group = group->id;
  report.scheme = group->scheme;
  report.scope = group->scope;

  std::vector<std::vector<std::uint32_t>> source_sets;
  std::vector<std::uint32_t> member_nodes;
  for (const RedundancyMember& member : group->members) {
    RedundancyMemberReport entry;
    entry.node = member.node;
    entry.declared = member.declared;
    if (member.failure_domain.has_value()) {
      entry.failure_domain_declared = true;
      entry.failure_domain = member.failure_domain->identity;
    }
    const auto resolved = context.graph.identities().find(member.node.value());
    if (resolved.has_value()) {
      std::vector<std::uint32_t> sources = sources_of(context, *resolved);
      entry.node = context.node(*resolved).id;
      entry.sources = to_ids(context, sources);
      source_sets.push_back(std::move(sources));
      member_nodes.push_back(*resolved);
    } else {
      source_sets.emplace_back();
      member_nodes.push_back(kNoNode);
    }
    report.members.push_back(std::move(entry));
  }
  report.shared_sources = to_ids(context, shared_by_two(source_sets));

  // A member that is itself a structural origin of another member is reported
  // as an ancestor. Any other structural ancestor necessarily shares a source
  // with its descendant, so it is already visible through shared_sources and
  // needs no separate traversal. An origin is its own source, so it feeds
  // another member exactly when it is a shared one.
  for (const std::uint32_t member : member_nodes) {
    if (member != kNoNode &&
        std::find(report.shared_sources.begin(), report.shared_sources.end(), context.node(member).id) !=
            report.shared_sources.end()) {
      report.ancestor_members.push_back(context.node(member).id);
    }
  }

  std::vector<std::pair<std::string, std::size_t>> domains;
  for (std::size_t index = 0; index < group->members.size(); ++index) {
    if (group->members[index].failure_domain.has_value()) {
      domains.emplace_back(group->members[index].failure_domain->identity, index);
    }
  }
  std::sort(domains.begin(), domains.end());
  for (std::size_t index = 1; index < domains.size(); ++index) {
    if (domains[index].first == domains[index - 1].first) {
      report.duplicate_failure_domains.push_back(domains[index].first);
    }
  }
  report.duplicate_failure_domains.erase(
      std::unique(report.duplicate_failure_domains.begin(), report.duplicate_failure_domains.end()),
      report.duplicate_failure_domains.end());

  const bool has_members = group->members.size() >= 1;
  const bool every_member_sourced =
      std::all_of(source_sets.begin(), source_sets.end(),
                  [](const std::vector<std::uint32_t>& sources) { return !sources.empty(); });
  const bool domains_ok = !group->require_distinct_failure_domains || report.duplicate_failure_domains.empty();
  const bool sources_ok = !group->require_independent_sources || report.shared_sources.empty();
  report.independence_holds = has_members && every_member_sourced && domains_ok && sources_ok;
  if (!has_members) {
    report.verdict = RedundancyVerdict::IndependenceUnproven;
  } else if (!report.independence_holds) {
    report.verdict = RedundancyVerdict::DeclarationViolated;
  } else if (group->require_distinct_failure_domains || group->require_independent_sources) {
    report.verdict = RedundancyVerdict::DeclarationConsistent;
  } else {
    report.verdict = RedundancyVerdict::IndependenceUnproven;
  }
  return report;
}

// ---------------------------------------------------------------------------
// Sinks and zones
// ---------------------------------------------------------------------------

Result<SinkServiceReport> sink_service_report(const Topology& topology, const NodeId& identity,
                                              const QueryOptions&) {
  const QueryContext context = QueryContext::build(topology);
  CT_TRY(sink, context.lookup(identity));
  const Node& node = context.node(sink);
  if (node.kind() != NodeKind::CoolingSink) {
    return Error(ErrorCode::InvalidArgument, "sink service report requires a cooling-sink element")
        .with_subject(node.id.str());
  }
  SinkServiceReport report;
  report.sink = node.id;
  report.kind = node.as_cooling_sink()->kind;

  const std::vector<Edge>& table = context.graph.edges();
  std::vector<std::vector<std::uint32_t>> source_sets;
  for (const std::uint32_t edge : context.graph.in_edges(sink)) {
    if (table[edge].kind != EdgeKind::Supplies) {
      continue;
    }
    const std::uint32_t feeder = context.graph.from_of(edge);
    if (feeder == kNoNode) {
      continue;
    }
    SinkFeed feed;
    feed.feeder = context.node(feeder).id;
    feed.edge = table[edge].id;
    std::vector<std::uint32_t> sources = sources_of(context, feeder);
    feed.sources = to_ids(context, sources);
    source_sets.push_back(std::move(sources));
    report.feeds.push_back(std::move(feed));
  }
  std::sort(report.feeds.begin(), report.feeds.end(), [](const SinkFeed& lhs, const SinkFeed& rhs) {
    return lhs.feeder != rhs.feeder ? lhs.feeder < rhs.feeder : lhs.edge < rhs.edge;
  });
  report.shared_sources = to_ids(context, shared_by_two(source_sets));

  if (report.feeds.empty()) {
    report.verdict = SinkFeedVerdict::NoStructuralFeed;
  } else if (report.feeds.size() == 1) {
    report.verdict = SinkFeedVerdict::SingleFeed;
  } else if (report.shared_sources.empty()) {
    report.verdict = SinkFeedVerdict::MultipleIndependentFeeds;
  } else {
    report.verdict = SinkFeedVerdict::MultipleFeedsSharingDependency;
  }
  return report;
}

Result<ZoneReport> zone_report(const Topology& topology, const NodeId& identity, const QueryOptions&) {
  const QueryContext context = QueryContext::build(topology);
  CT_TRY(zone, context.lookup(identity));
  const Node& node = context.node(zone);
  if (node.kind() != NodeKind::ThermalZone) {
    return Error(ErrorCode::InvalidArgument, "zone report requires a thermal-zone element")
        .with_subject(node.id.str());
  }
  ZoneReport report;
  report.zone = node.id;
  report.zone_class = node.as_thermal_zone()->zone_class;
  std::set<NodeId> concerned;  // what serves the zone or is contained in it

  const std::vector<Edge>& table = context.graph.edges();
  for (const std::uint32_t edge : context.graph.in_edges(zone)) {
    if (table[edge].kind != EdgeKind::Serves) {
      continue;
    }
    const std::uint32_t server = context.graph.from_of(edge);
    if (server != kNoNode) {
      concerned.insert(context.node(server).id);
      report.serving_elements.push_back(context.node(server).id);
    }
  }
  for (const std::uint32_t edge : context.graph.out_edges(zone)) {
    if (table[edge].kind != EdgeKind::Contains) {
      continue;
    }
    const std::uint32_t contained = context.graph.to_of(edge);
    if (contained == kNoNode) {
      continue;
    }
    concerned.insert(context.node(contained).id);
    const NodeKind kind = context.node(contained).kind();
    if (kind == NodeKind::CoolingSink) {
      report.contained_sinks.push_back(context.node(contained).id);
    } else if (kind == NodeKind::Crah || kind == NodeKind::Crac) {
      report.contained_air_handlers.push_back(context.node(contained).id);
    }
  }
  std::sort(report.serving_elements.begin(), report.serving_elements.end());
  std::sort(report.contained_sinks.begin(), report.contained_sinks.end());
  std::sort(report.contained_air_handlers.begin(), report.contained_air_handlers.end());

  for (const RedundancyGroup& group : topology.groups()) {
    for (const RedundancyMember& member : group.members) {
      const Result<NodeId> resolved = topology.resolve(member.node);
      if (resolved.has_value() && concerned.count(*resolved) != 0) {
        report.groups.push_back(group.id);
        break;
      }
    }
  }

  if (report.serving_elements.empty() && report.contained_sinks.empty()) {
    report.verdict = ZoneVerdict::Unpopulated;
  } else if (report.serving_elements.empty()) {
    report.verdict = ZoneVerdict::NoServingElement;
  } else if (report.contained_sinks.empty()) {
    report.verdict = ZoneVerdict::NoContainedSink;
  } else {
    report.verdict = ZoneVerdict::Served;
  }
  return report;
}

// ---------------------------------------------------------------------------
// Blast radius and connectivity
// ---------------------------------------------------------------------------

Result<BlastRadiusResult> blast_radius(const Topology& topology, const NodeId& identity,
                                       const QueryOptions& options) {
  const QueryContext context = QueryContext::build(topology);
  CT_TRY(origin, context.lookup(identity));
  BlastRadiusResult result;
  result.origin = context.node(origin).id;

  const internal::TraversalResult traversal = internal::traverse(context.graph, origin, kSuppliesKinds, false,
                                                                 options.max_depth, options.max_results);
  result.truncated = traversal.truncated;
  std::vector<std::uint32_t> affected;
  affected.push_back(origin);
  for (std::size_t index = 0; index < traversal.visited.size(); ++index) {
    ReachedElement element;
    element.node = context.node(traversal.visited[index]).id;
    element.depth = traversal.depth[index];
    element.via_edge = context.graph.edges()[traversal.via_edge[index]].id;
    element.entered_port = context.graph.edges()[traversal.via_edge[index]].to.port;
    result.supplied_downstream.push_back(std::move(element));
    affected.push_back(traversal.visited[index]);
  }
  affected = sorted_unique(std::move(affected));

  for (const std::uint32_t node : affected) {
    if (context.node(node).kind() == NodeKind::CoolingSink) {
      result.affected_sinks.push_back(context.node(node).id);
    }
    if (context.node(node).kind() == NodeKind::ThermalZone) {
      result.affected_zones.push_back(context.node(node).id);
    }
  }
  for (const std::uint32_t node : affected) {
    for (const std::uint32_t edge : context.graph.out_edges(node)) {
      if (context.graph.edges()[edge].kind != EdgeKind::Serves) {
        continue;
      }
      const std::uint32_t served = context.graph.to_of(edge);
      if (served != kNoNode && context.node(served).kind() == NodeKind::ThermalZone) {
        result.affected_zones.push_back(context.node(served).id);
      }
    }
  }
  std::sort(result.affected_zones.begin(), result.affected_zones.end());
  result.affected_zones.erase(std::unique(result.affected_zones.begin(), result.affected_zones.end()),
                              result.affected_zones.end());

  if (options.include_containment_peers) {
    for (const std::uint32_t edge : context.graph.in_edges(origin)) {
      if (context.graph.edges()[edge].kind != EdgeKind::Contains) {
        continue;
      }
      const std::uint32_t container = context.graph.from_of(edge);
      if (container == kNoNode) {
        continue;
      }
      ContainmentPeer peer;
      peer.node = context.node(container).id;
      peer.contains_origin = true;
      result.containment_peers.push_back(std::move(peer));
      for (const std::uint32_t sibling_edge : context.graph.out_edges(container)) {
        if (context.graph.edges()[sibling_edge].kind != EdgeKind::Contains) {
          continue;
        }
        const std::uint32_t sibling = context.graph.to_of(sibling_edge);
        if (sibling == kNoNode || sibling == origin) {
          continue;
        }
        ContainmentPeer sibling_peer;
        sibling_peer.node = context.node(sibling).id;
        sibling_peer.sibling = true;
        result.containment_peers.push_back(std::move(sibling_peer));
      }
    }
    for (const std::uint32_t edge : context.graph.out_edges(origin)) {
      if (context.graph.edges()[edge].kind != EdgeKind::Contains) {
        continue;
      }
      const std::uint32_t contained = context.graph.to_of(edge);
      if (contained == kNoNode) {
        continue;
      }
      ContainmentPeer peer;
      peer.node = context.node(contained).id;
      peer.contained_by_origin = true;
      result.containment_peers.push_back(std::move(peer));
    }
    std::sort(result.containment_peers.begin(), result.containment_peers.end(),
              [](const ContainmentPeer& lhs, const ContainmentPeer& rhs) {
                if (lhs.node != rhs.node) {
                  return lhs.node < rhs.node;
                }
                if (lhs.contains_origin != rhs.contains_origin) {
                  return lhs.contains_origin;
                }
                if (lhs.contained_by_origin != rhs.contained_by_origin) {
                  return lhs.contained_by_origin;
                }
                return lhs.sibling < rhs.sibling;
              });
    result.containment_peers.erase(
        std::unique(result.containment_peers.begin(), result.containment_peers.end(),
                    [](const ContainmentPeer& lhs, const ContainmentPeer& rhs) {
                      return lhs.node == rhs.node && lhs.contains_origin == rhs.contains_origin &&
                             lhs.contained_by_origin == rhs.contained_by_origin && lhs.sibling == rhs.sibling;
                    }),
        result.containment_peers.end());
  }

  result.claim = result.supplied_downstream.empty() ? ClaimClass::StructurallyImpossible
                                                    : ClaimClass::StructurallyPossible;
  return result;
}

Result<ComponentReport> connected_components(const Topology& topology, const QueryOptions& options) {
  const QueryContext context = QueryContext::build(topology);
  ComponentReport report;
  const std::size_t count = context.node_count();
  std::vector<std::uint32_t> parent(count);
  for (std::uint32_t index = 0; index < count; ++index) {
    parent[index] = index;
  }
  const auto find_root = [&parent](std::uint32_t value) {
    while (parent[value] != value) {
      parent[value] = parent[parent[value]];
      value = parent[value];
    }
    return value;
  };
  std::vector<std::uint8_t> touched(count, 0);
  for (const Edge& edge : topology.edges()) {
    const auto from = context.graph.identities().find(edge.from.node.value());
    const auto to = context.graph.identities().find(edge.to.node.value());
    if (!from.has_value() || !to.has_value()) {
      continue;
    }
    touched[*from] = 1;
    touched[*to] = 1;
    const std::uint32_t left = find_root(*from);
    const std::uint32_t right = find_root(*to);
    // The smallest element leads its component, so the components come in
    // canonical order whatever the edges are called.
    if (left < right) {
      parent[right] = left;
    } else {
      parent[left] = right;
    }
  }
  std::vector<std::vector<std::uint32_t>> groups(count);
  for (std::uint32_t index = 0; index < count; ++index) {
    if (touched[index] == 0) {
      report.isolated.push_back(context.node(index).id);
      continue;
    }
    groups[find_root(index)].push_back(index);
  }
  for (std::uint32_t index = 0; index < count; ++index) {
    if (groups[index].empty()) {
      continue;
    }
    std::sort(groups[index].begin(), groups[index].end());
    report.components.push_back(to_ids(context, groups[index]));
    if (report.components.size() > options.max_results) {
      report.components.resize(options.max_results);
      report.truncated = true;
      break;
    }
  }
  report.components.erase(
      std::remove_if(report.components.begin(), report.components.end(),
                     [](const std::vector<NodeId>& component) { return component.empty(); }),
      report.components.end());
  return report;
}

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------

namespace {

void append_temperature(std::string& out, const char* key, const std::optional<MilliCelsius>& value) {
  if (!value.has_value()) {
    return;
  }
  out += ' ';
  out += key;
  out += '=';
  out += value->to_string();
}

}  // namespace

std::string describe_node(const Topology&, const Node& node) {
  std::string out;
  out.reserve(160);
  out += "node ";
  out += node.id.str();
  out += " kind=";
  out += to_token(node.kind());
  switch (node.kind()) {
    case NodeKind::CoolingPlant: {
      const auto& value = *node.as_cooling_plant();
      out += " plant=";
      out += to_token(value.kind);
      if (value.medium.has_value()) {
        out += " medium=";
        out += to_token(*value.medium);
      }
      append_temperature(out, "design-supply", value.design_supply_temperature);
      append_temperature(out, "max-supply", value.max_acceptable_supply_temperature);
      break;
    }
    case NodeKind::Chiller: {
      const auto& value = *node.as_chiller();
      out += " chiller=";
      out += to_token(value.kind);
      if (value.medium.has_value()) {
        out += " medium=";
        out += to_token(*value.medium);
      }
      append_temperature(out, "design-supply", value.design_supply_temperature);
      append_temperature(out, "max-supply", value.max_acceptable_supply_temperature);
      break;
    }
    case NodeKind::Pump: {
      const auto& value = *node.as_pump();
      out += " pump=";
      out += to_token(value.kind);
      out += " role=";
      out += to_token(value.role);
      break;
    }
    case NodeKind::CoolingLoop: {
      const auto& value = *node.as_cooling_loop();
      out += " loop=";
      out += to_token(value.kind);
      if (value.medium.has_value()) {
        out += " medium=";
        out += to_token(*value.medium);
      }
      append_temperature(out, "design-supply", value.design_supply_temperature);
      append_temperature(out, "max-supply", value.max_acceptable_supply_temperature);
      break;
    }
    case NodeKind::Cdu: {
      const auto& value = *node.as_cdu();
      out += " cdu=";
      out += to_token(value.kind);
      if (value.medium.has_value()) {
        out += " medium=";
        out += to_token(*value.medium);
      }
      append_temperature(out, "design-supply", value.design_supply_temperature);
      append_temperature(out, "max-supply", value.max_acceptable_supply_temperature);
      break;
    }
    case NodeKind::Crah: {
      const auto& value = *node.as_crah();
      out += " placement=";
      out += to_token(value.placement);
      if (value.medium.has_value()) {
        out += " medium=";
        out += to_token(*value.medium);
      }
      append_temperature(out, "max-supply", value.max_acceptable_supply_temperature);
      break;
    }
    case NodeKind::Crac: {
      const auto& value = *node.as_crac();
      out += " placement=";
      out += to_token(value.placement);
      if (value.medium.has_value()) {
        out += " medium=";
        out += to_token(*value.medium);
      }
      append_temperature(out, "max-supply", value.max_acceptable_supply_temperature);
      break;
    }
    case NodeKind::Manifold: {
      const auto& value = *node.as_manifold();
      out += " manifold=";
      out += to_token(value.kind);
      if (value.medium.has_value()) {
        out += " medium=";
        out += to_token(*value.medium);
      }
      append_temperature(out, "design-supply", value.design_supply_temperature);
      append_temperature(out, "max-supply", value.max_acceptable_supply_temperature);
      break;
    }
    case NodeKind::Branch: {
      const auto& value = *node.as_branch();
      out += " branch=";
      out += to_token(value.kind);
      if (value.medium.has_value()) {
        out += " medium=";
        out += to_token(*value.medium);
      }
      append_temperature(out, "design-supply", value.design_supply_temperature);
      append_temperature(out, "max-supply", value.max_acceptable_supply_temperature);
      break;
    }
    case NodeKind::ThermalZone: {
      const auto& value = *node.as_thermal_zone();
      out += " class=";
      out += to_token(value.zone_class);
      break;
    }
    case NodeKind::CoolingSink: {
      const auto& value = *node.as_cooling_sink();
      out += " sink=";
      out += to_token(value.kind);
      out += " consumer=";
      out += to_token(value.consumer.kind);
      out += ':';
      out += internal::printable_identity(value.consumer.identity);
      append_temperature(out, "max-supply", value.max_acceptable_supply_temperature);
      break;
    }
    case NodeKind::CoolingSource: {
      const auto& value = *node.as_cooling_source();
      out += " source=";
      out += to_token(value.kind);
      if (value.medium.has_value()) {
        out += " medium=";
        out += to_token(*value.medium);
      }
      append_temperature(out, "design-supply", value.design_supply_temperature);
      break;
    }
    default:
      break;
  }
  if (!node.display_name.empty()) {
    out += " name=";
    out += escape_text(node.display_name);
  }
  return out;
}

std::string describe_edge(const Topology&, const Edge& edge) {
  std::string out;
  out.reserve(128);
  out += "edge ";
  out += edge.id.str();
  out += ' ';
  out += to_token(edge.kind);
  out += ' ';
  out += edge.from.node.str();
  out += '.';
  out += to_token(edge.from.port);
  out += " -> ";
  out += edge.to.node.str();
  out += '.';
  out += to_token(edge.to.port);
  return out;
}

}  // namespace dccp::cooling_topology
