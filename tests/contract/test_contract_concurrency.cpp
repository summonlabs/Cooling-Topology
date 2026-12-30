// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#include <atomic>
#include <thread>

#include "contract/network.hpp"
#include "contract/scratch.hpp"
#include "store_support.hpp"

namespace {

using namespace ct_test;
using namespace ctctest;

CT_TEST(readers_open_a_store_while_it_is_written) {
  const Scratch scratch;
  const std::string root = scratch.file("store");
  StoreOptions options = store_options(root, ct::StoreMode::ReadWrite, true);
  options.retained_generations = 1;
  options.idempotency_retention = 1;
  options.durable_flush = false;
  auto created = create_store_with(options, facility_reference());
  CT_REQUIRE(created.has_value());
  CT_REQUIRE(publish_variation(created.value(), "first", 0).has_value());

  std::atomic<bool> done{false};
  std::atomic<int> opened{0};
  std::atomic<int> wrong{0};
  std::vector<std::string> what(3);
  std::vector<std::thread> readers;
  for (std::size_t number = 0; number < what.size(); ++number) {
    readers.emplace_back([&, number] {
      while (!done || opened < 300) {
        const auto reader = open_store(root, ct::StoreMode::ReadOnly);
        if (!reader.has_value() || reader->open_state() != ct::StoreOpenState::Reopened) {
          ++wrong;
          what[number] = reported_code(reader);
          return;
        }
        ++opened;
      }
    });
  }
  bool written = true;
  for (int index = 0; index < 250 && written; ++index) {
    written = publish_variation(created.value(), "p" + std::to_string(index), static_cast<std::size_t>(index)).has_value();
  }
  done = true;
  for (std::thread& reader : readers) {
    reader.join();
  }
  CT_CHECK(written);
  CT_CHECK_MSG(wrong == 0, what[0] + " " + what[1] + " " + what[2]);
}

}  // namespace
