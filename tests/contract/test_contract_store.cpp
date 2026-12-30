// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#include "contract/network.hpp"
#include "contract/scratch.hpp"
#include "store_support.hpp"

namespace {

using namespace ct_test;
using namespace ctctest;
namespace fs = std::filesystem;

// An open store with this many publications: m1, m2 and so on, each with a facility of its own.
Store published(const std::string& root, std::size_t count, std::size_t retained = 8) {
  StoreOptions options = store_options(root, ct::StoreMode::ReadWrite, true);
  options.retained_generations = retained;
  auto created = create_store_with(options, facility_reference());
  CT_REQUIRE(created.has_value());
  Store store = std::move(created.value());
  for (std::size_t index = 1; index <= count; ++index) {
    CT_REQUIRE(publish_variation(store, "m" + std::to_string(index), index).has_value());
  }
  return store;
}

Store reopened(const std::string& root) {
  auto store = open_store(root);
  CT_CHECK_MSG(store.has_value(), reported_code(store));
  CT_REQUIRE(store.has_value());
  return std::move(store.value());
}

// The record of the attempt that made a generation.
std::string record_of(const std::string& root, std::uint64_t generation) {
  for (const std::string& name : idempotency_file_names(root)) {
    const std::string path = join_path(join_path(root, "idem"), name);
    if (record_field(path, "generation") == std::to_string(generation)) {
      return path;
    }
  }
  return std::string();
}

CT_TEST(an_attempt_that_was_committed_but_not_marked_is_not_published_twice) {
  const Scratch scratch;
  const std::string root = scratch.file("store");
  {
    Store store = published(root, 2);
    CT_REQUIRE(store.close().has_value());
  }
  // What a crash directly behind the commit leaves.
  CT_REQUIRE(rewrite_record_field(record_of(root, 2), "state", "pending"));
  Store store = reopened(root);
  CT_REQUIRE(publish_variation(store, "m3", 3).has_value());
  const auto retry = publish_variation(store, "m2", 2);
  CT_REQUIRE(retry.has_value());
  CT_CHECK(retry->replayed);
  CT_CHECK_EQ(retry->generation.value(), std::uint64_t{2});
  CT_CHECK_EQ(store.info()->head.value(), std::uint64_t{3});
}

CT_TEST(tidying_up_behind_the_commit_cannot_fail_the_publication) {
  const Scratch scratch;
  const std::string root = scratch.file("store");
  Store store = published(root, 2, 1);
  // The floor cannot be written while a folder stands in its way.
  CT_REQUIRE(fs::create_directory(from_utf8(join_path(root, "floor.tmp"))));
  const auto third = publish_variation(store, "m3", 3);
  CT_CHECK_MSG(third.has_value(), reported_code(third));
  CT_CHECK_EQ(manifest_head(root), std::uint64_t{3});
  // Nothing is retired before the floor says so.
  CT_CHECK_EQ(generation_file_count(root, 2), std::size_t{1});
  CT_REQUIRE(fs::remove(from_utf8(join_path(root, "floor.tmp"))));
  CT_CHECK(publish_variation(store, "m4", 4).has_value());
  CT_CHECK_EQ(floor_file_value(root), std::uint64_t{4});
  CT_CHECK_EQ(generation_file_names(root).size(), std::size_t{1});
  const auto report = store.verify(ct::VerifyOptions{});
  CT_REQUIRE(report.has_value());
  CT_CHECK(report->ok());
}

CT_TEST(an_interrupted_creation_can_be_done_again) {
  const Scratch scratch;
  const std::string root = scratch.file("store");
  fs::create_directories(from_utf8(join_path(root, "generations")));
  fs::create_directories(from_utf8(join_path(root, "idem")));
  put_bytes(join_path(root, "manifest.tmp"), "half a rec");
  {
    auto created = create_store(root);
    CT_CHECK_MSG(created.has_value(), reported_code(created));
    CT_REQUIRE(created.has_value());
    CT_CHECK(publish_variation(created.value(), "m1", 1).has_value());
  }
  CT_CHECK_EQ(reopened(root).info()->head.value(), std::uint64_t{1});

  const std::string other = scratch.file("other");
  fs::create_directories(from_utf8(join_path(other, "generations")));
  put_bytes(join_path(join_path(other, "generations"), "notes"), "mine");
  CT_CHECK(refused(create_store(other), ct::ErrorCode::StoreNotEmpty));
}

CT_TEST(a_store_that_lost_its_floor_before_the_first_publication_gets_one) {
  const Scratch scratch;
  const std::string root = scratch.file("store");
  CT_REQUIRE(published(root, 0).close().has_value());
  CT_REQUIRE(fs::remove(from_utf8(join_path(root, "floor"))));
  CT_REQUIRE(reopened(root).close().has_value());
  CT_CHECK(file_exists(join_path(root, "floor")));
}

CT_TEST(a_facility_no_open_could_read_makes_no_store) {
  const Scratch scratch;
  ct::ExternalRef facility;
  facility.kind = ct::ExternalRefKind::Facility;
  facility.identity = "dc-\xff";
  const StoreOptions options = store_options(scratch.file("store"), ct::StoreMode::ReadWrite, true);
  CT_CHECK(refused(create_store_with(options, facility), ct::ErrorCode::InvalidUtf8));
}

CT_TEST(a_file_that_only_carries_the_number_of_a_generation_is_not_served_as_it) {
  const Scratch scratch;
  const std::string root = scratch.file("store");
  const std::string other = scratch.file("other");
  Store store = published(root, 2);
  {
    auto created = create_store(other);
    CT_REQUIRE(created.has_value());
    CT_REQUIRE(publish_variation(created.value(), "x", 7).has_value());
  }
  CT_CHECK(store.load(ct::TopologyGeneration(1)).has_value());
  CT_REQUIRE(put_bytes(generation_file_path(root, 1), file_bytes(generation_file_path(other, 1))));
  CT_CHECK(refused(store.load(ct::TopologyGeneration(1)), ct::ErrorCode::DigestMismatch));
}

CT_TEST(a_file_in_the_place_of_the_next_generation_refuses_the_publication) {
  const Scratch scratch;
  const std::string root = scratch.file("store");
  Store store = published(root, 1);
  const std::string stray = join_path(join_path(root, "generations"), "g0000000000000002-0000000000000000.ctgen");
  CT_REQUIRE(put_bytes(stray, "residue"));
  CT_REQUIRE(put_bytes(join_path(root, "quarantine"), "no folder"));
  CT_CHECK(refused(publish_variation(store, "m2", 2), ct::ErrorCode::GenerationAlreadyExists));
  CT_CHECK_EQ(manifest_head(root), std::uint64_t{1});
  CT_REQUIRE(fs::remove(from_utf8(join_path(root, "quarantine"))));
  CT_CHECK(publish_variation(store, "m2", 2).has_value());
  CT_CHECK(store.head().has_value());
  CT_CHECK_EQ(generation_file_count(root, 2), std::size_t{1});
}

CT_TEST(the_history_holds_only_what_was_committed) {
  const Scratch scratch;
  const std::string root = scratch.file("store");
  const std::string other = scratch.file("other");
  Store store = published(root, 2);
  Store longer = published(other, 3);
  const std::string third = generation_file_path(other, 3);
  fs::copy_file(from_utf8(third), from_utf8(join_path(root, "generations")) / from_utf8(third).filename());
  const auto history = store.history();
  CT_REQUIRE(history.has_value());
  CT_REQUIRE(history->size() == 2);
  CT_CHECK((*history)[0].is_head);
  CT_CHECK((*history)[0].chain_verified);
  CT_CHECK((*history)[1].chain_verified);
}

}  // namespace
