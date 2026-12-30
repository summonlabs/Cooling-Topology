// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#include "contract/network.hpp"
#include "contract/run_program.hpp"
#include "store_support.hpp"

namespace {

using namespace ct_test;
using namespace ctctest;

Finished tool(const Scratch& scratch, const std::vector<std::string>& arguments, bool writable = true) {
  return Program(scratch, PROGRAM_CTOPCTL, arguments, Scratch::utf8(scratch.path()), writable).finish();
}

CT_TEST(an_answer_that_could_not_be_written_is_an_error) {
  const Scratch scratch;
  CT_CHECK_EQ(tool(scratch, {"posture"}).code, 0);
  const Finished finished = tool(scratch, {"posture"}, false);
  CT_CHECK_EQ(finished.code, 3);
  CT_CHECK(finished.err.find("io_error") != std::string::npos);
}

CT_TEST(what_the_tool_exports_it_can_read) {
  const Scratch scratch;
  CT_REQUIRE(put_bytes(scratch.file("a.ctg"),
                       "facility dc\nprovenance producer=p origin=authored\nnode z thermal_zone class=room\n"
                       "node s cooling_sink kind=rack_load consumer=r@4\nedge c contains z.container -> s.contained\n"));
  const Finished first = tool(scratch, {"export", scratch.file("a.ctg")});
  CT_CHECK_EQ(first.code, 0);
  CT_REQUIRE(put_bytes(scratch.file("b.ctg"), first.out));
  const Finished second = tool(scratch, {"export", scratch.file("b.ctg")});
  CT_CHECK_EQ(second.code, 0);
  CT_CHECK_EQ(second.out, first.out);
}

CT_TEST(the_facility_of_a_store_stays_on_its_line) {
  const Scratch scratch;
  const StoreOptions options = store_options(scratch.file("store"), ct::StoreMode::ReadWrite, true);
  const ct::ExternalRef facility = extref("dc\nhead=99", ct::ExternalRefKind::Facility);
  {
    auto store = create_store_with(options, facility);
    CT_REQUIRE(store.has_value());
    ct::TopologyDraft draft = loops({"a"}, {});
    draft.facility = facility;
    CT_REQUIRE(publish_draft(store.value(), "m", draft).has_value());
  }
  const Finished finished = tool(scratch, {"store", scratch.file("store"), "head"});
  CT_CHECK_EQ(finished.code, 0);
  CT_CHECK(finished.out.find("\nhead=99") == std::string::npos);
  CT_CHECK(finished.out.find("\nhead=1 ") != std::string::npos);
}

}  // namespace
