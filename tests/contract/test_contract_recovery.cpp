// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#include "contract/network.hpp"
#include "contract/scratch.hpp"
#include "store_support.hpp"

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace {

using namespace ct_test;
using namespace ctctest;
namespace fs = std::filesystem;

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

void damage(const std::string& path) { CT_REQUIRE(flip_file_byte(path, file_bytes(path).size() / 2)); }

// While it lives nobody can read the file, as when another program holds it. It can still be
// moved and replaced, so nothing but the store itself decides what becomes of it.
class Held {
 public:
  explicit Held(const std::string& path) : path_(from_utf8(path)) {
#if defined(_WIN32)
    handle_ = ::CreateFileW(path_.c_str(), GENERIC_READ, FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    held_ = handle_ != INVALID_HANDLE_VALUE;
#else
    held_ = ::chmod(path_.c_str(), 0) == 0 && ::geteuid() != 0;
#endif
  }
  ~Held() {
#if defined(_WIN32)
    ::CloseHandle(handle_);
#else
    (void)::chmod(path_.c_str(), 0600);
#endif
  }
  Held(const Held&) = delete;
  Held& operator=(const Held&) = delete;
  bool held() const { return held_; }

 private:
  fs::path path_;
#if defined(_WIN32)
  HANDLE handle_ = INVALID_HANDLE_VALUE;
#endif
  bool held_ = false;
};

CT_TEST(a_head_that_cannot_be_read_now_is_not_given_up) {
  const Scratch scratch;
  const std::string root = scratch.file("store");
  {
    Store store = published(root, 2);
    const Held held(generation_file_path(root, 2));
    if (!held.held()) {
      report_note("nothing can be held here");
      return;
    }
    CT_CHECK(refused(store.recover(ct::RecoveryOptions{}), ct::ErrorCode::IoError));
    CT_REQUIRE(store.close().has_value());
    CT_CHECK(refused(open_store(root), ct::ErrorCode::IoError));
    CT_CHECK(refused(open_store(root, ct::StoreMode::ReadOnly), ct::ErrorCode::IoError));
  }
  auto store = open_store(root);
  CT_REQUIRE(store.has_value());
  CT_CHECK(store->open_state() == ct::StoreOpenState::Reopened);
  CT_CHECK_EQ(store->info()->head.value(), std::uint64_t{2});
}

CT_TEST(a_head_record_that_cannot_be_read_now_is_not_given_up) {
  const Scratch scratch;
  const std::string root = scratch.file("store");
  CT_REQUIRE(published(root, 2).close().has_value());
  {
    const Held held(join_path(root, "manifest"));
    if (!held.held()) {
      report_note("nothing can be held here");
      return;
    }
    CT_CHECK(refused(open_store(root), ct::ErrorCode::IoError));
    // A reader does not present the state before the last publication either.
    CT_CHECK(refused(open_store(root, ct::StoreMode::ReadOnly), ct::ErrorCode::IoError));
  }
  CT_CHECK_EQ(manifest_head(root), std::uint64_t{2});
}

CT_TEST(a_generation_that_cannot_be_read_now_is_not_put_aside) {
  const Scratch scratch;
  const std::string root = scratch.file("store");
  Store store = published(root, 3);
  damage(generation_file_path(root, 3));
  {
    const Held held(generation_file_path(root, 1));
    if (!held.held()) {
      report_note("nothing can be held here");
      return;
    }
    ct::RecoveryOptions options;
    options.deep_verify = false;
    CT_CHECK(store.recover(options).has_value());
  }
  CT_CHECK_EQ(quarantine_file_names(root).size(), std::size_t{1});
  CT_CHECK(store.load(ct::TopologyGeneration(1)).has_value());
}

CT_TEST(opening_a_store_does_not_use_up_its_previous_publication) {
  const Scratch scratch;
  const std::string root = scratch.file("store");
  CT_REQUIRE(published(root, 2).close().has_value());
  std::uint64_t epoch = 0;
  std::uint64_t incarnation = 0;
  for (int round = 0; round < 3; ++round) {
    auto store = open_store(root);
    CT_REQUIRE(store.has_value());
    epoch = store->epoch().value();
    incarnation = store->incarnation().value();
  }
  damage(generation_file_path(root, 2));
  auto store = open_store(root);
  CT_CHECK_MSG(store.has_value(), reported_code(store));
  CT_REQUIRE(store.has_value());
  CT_CHECK_EQ(store->info()->head.value(), std::uint64_t{1});
  // No writer that is still around has these numbers.
  CT_CHECK(store->epoch().value() > epoch);
  CT_CHECK(store->incarnation().value() > incarnation);
}

CT_TEST(a_lost_head_record_does_not_bring_back_an_old_epoch) {
  const Scratch scratch;
  const std::string root = scratch.file("store");
  CT_REQUIRE(published(root, 2).close().has_value());
  std::uint64_t epoch = 0;
  for (int round = 0; round < 3; ++round) {
    auto store = open_store(root);
    CT_REQUIRE(store.has_value());
    epoch = store->epoch().value();
  }
  CT_REQUIRE(put_bytes(join_path(root, "manifest"), "CLDT-MANIFEST 1\n"));
  auto store = open_store(root);
  CT_REQUIRE(store.has_value());
  CT_CHECK(store->open_state() == ct::StoreOpenState::Recovered);
  CT_CHECK_EQ(store->info()->head.value(), std::uint64_t{1});
  CT_CHECK(store->epoch().value() > epoch);
}

CT_TEST(the_only_publication_is_not_replaced_by_an_empty_store) {
  const Scratch scratch;
  const std::string root = scratch.file("store");
  Store store = published(root, 1);
  damage(generation_file_path(root, 1));
  CT_CHECK(refused(store.recover(ct::RecoveryOptions{}), ct::ErrorCode::GenerationFloorViolation));
  CT_REQUIRE(store.close().has_value());
  CT_CHECK(refused(open_store(root), ct::ErrorCode::GenerationFloorViolation));
  CT_CHECK_EQ(manifest_head(root), std::uint64_t{1});
  CT_CHECK_EQ(generation_file_count(root, 1), std::size_t{1});
}

CT_TEST(an_attempt_whose_generation_was_lost_is_not_answered_as_done) {
  const Scratch scratch;
  const std::string root = scratch.file("store");
  Store store = published(root, 3);
  damage(generation_file_path(root, 3));
  CT_REQUIRE(store.recover(ct::RecoveryOptions{}).has_value());
  const auto retry = publish_variation(store, "m3", 3);
  CT_REQUIRE(retry.has_value());
  CT_CHECK(!retry->replayed);
  CT_CHECK_EQ(store.info()->head.value(), std::uint64_t{3});
  CT_CHECK(publish_variation(store, "m2", 2)->replayed);
  CT_CHECK(publish_variation(store, "m3", 3)->replayed);
}

CT_TEST(a_reader_leaves_the_files_of_the_writer_alone) {
  const Scratch scratch;
  const std::string root = scratch.file("store");
  Store writer = published(root, 1);
  auto reader = open_store(root, ct::StoreMode::ReadOnly);
  CT_REQUIRE(reader.has_value());
  const std::string staged = join_path(join_path(root, "staging"), "staged-2.tmp");
  CT_REQUIRE(put_bytes(staged, "being written"));
  const auto report = reader->recover(ct::RecoveryOptions{});
  CT_REQUIRE(report.has_value());
  CT_CHECK_EQ(report->residue_removed, std::size_t{0});
  CT_CHECK_EQ(file_bytes(staged), std::string("being written"));
}

CT_TEST(the_quarantine_keeps_every_file_it_was_given) {
  const Scratch scratch;
  const std::string root = scratch.file("store");
  Store store = published(root, 2);
  for (std::size_t round = 1; round <= 3; ++round) {
    damage(generation_file_path(root, 2));
    CT_REQUIRE(store.recover(ct::RecoveryOptions{}).has_value());
    CT_CHECK_EQ(quarantine_file_names(root).size(), round);
    // The same content again, so the file has the same name again.
    CT_REQUIRE(publish_variation(store, "again-" + std::to_string(round), 2).has_value());
  }
}

CT_TEST(the_higher_one_of_two_floors_counts) {
  const Scratch scratch;
  const std::string root = scratch.file("store");
  CT_REQUIRE(published(root, 5, 2).close().has_value());
  const std::uint64_t recorded = std::stoull(manifest_field(root, "floor"));
  CT_REQUIRE(recorded > 1);
  CT_REQUIRE(rewrite_record_field(join_path(root, "floor"), "floor", "1"));
  auto store = open_store(root);
  CT_REQUIRE(store.has_value());
  CT_CHECK(store->info()->floor.value() >= recorded);
}

}  // namespace
