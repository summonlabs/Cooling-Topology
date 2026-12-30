// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#include "contract/network.hpp"
#include "file_ops.hpp"

namespace {

using namespace ctctest;

CT_TEST(a_device_is_a_device_behind_blanks_too) {
#if defined(_WIN32)
  const std::string folder = "C:\\stores\\";
#else
  const std::string folder = "/stores/";
#endif
  for (const std::string name : {"nul", "NUL.txt", "nul .txt", "com1  .d"}) {
    CT_CHECK_MSG(refused(ct::internal::validate_path_spelling(folder + name), ct::ErrorCode::PathUnsafeName), name);
  }
  CT_CHECK(ct::internal::validate_path_spelling(folder + "nul x.txt").has_value());
}

}  // namespace
