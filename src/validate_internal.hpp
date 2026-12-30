// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.
//
// Internal validation contract. Not installed and not part of the public API.

#ifndef DCCP_COOLING_TOPOLOGY_VALIDATE_INTERNAL_HPP
#define DCCP_COOLING_TOPOLOGY_VALIDATE_INTERNAL_HPP

#include <string>
#include <string_view>

#include "dccp/cooling_topology/canonical.hpp"
#include "dccp/cooling_topology/digest.hpp"
#include "dccp/cooling_topology/result.hpp"
#include "dccp/cooling_topology/text.hpp"
#include "dccp/cooling_topology/topology.hpp"

namespace dccp::cooling_topology::internal {

/// Validates a draft and returns its canonically ordered tables.
///
/// Returns the primary (first, deterministic) error when the draft is
/// structurally invalid. Warning-severity findings do not make a draft invalid
/// and are not reported here; use Topology::validate_draft for the full report.
///
/// stored is set for a generation that was published before. It is held to the
/// rules every release applied: a rule that was added later must not make a
/// committed generation unreadable.
Result<CanonicalTables> validate_and_order(const TopologyDraft& draft, bool stored = false);

/// The content digest releases up to 1.0.0 recorded: the evidence bindings in
/// the order the producer listed them.
Digest content_digest_as_listed(const TopologyDraft& draft);

/// An identity owned by another registry, for a line of output. It is printed
/// as it is unless it holds control characters, which could end the line or
/// steer a terminal; then it is escaped.
inline std::string printable_identity(std::string_view identity) {
  return is_valid_display_text(identity, identity.size()) ? std::string(identity) : escape_text(identity);
}

/// Converts a validation report into the error a caller sees. The error carries
/// the primary issue code, message, subject and the remaining issues as details,
/// so the machine-readable contract is the ErrorCode and never the message text.
Error primary_error(const ValidationReport& report);

}  // namespace dccp::cooling_topology::internal

#endif  // DCCP_COOLING_TOPOLOGY_VALIDATE_INTERNAL_HPP
