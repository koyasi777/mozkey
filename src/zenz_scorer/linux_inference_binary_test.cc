// Copyright 2027 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause
#include "zenz_scorer/linux_inference_binary.h"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <fstream>
#include <string>

#include "testing/gunit.h"

namespace mozc::zenz_scorer {
namespace {
class LinuxInferenceBinaryTest : public ::testing::Test {
 protected:
  void SetUp() override {
    char path[] = "/tmp/mozkey-bin-XXXXXX";
    ASSERT_NE(::mkdtemp(path), nullptr);
    root_ = path;
    base_ = root_ + "/llama-server";
    fast_ = base_ + "-avx2";
    std::ofstream(base_).close();
    ASSERT_EQ(::chmod(base_.c_str(), 0755), 0);
  }
  void TearDown() override {
    if (root_.empty()) return;
    ::unlink(fast_.c_str());
    ::unlink(base_.c_str());
    ::rmdir(root_.c_str());
  }
  std::string root_, base_, fast_;
};

TEST_F(LinuxInferenceBinaryTest, OnlySelectInstalledSupportedBinary) {
  EXPECT_EQ(SelectLinuxInferenceBinary(base_, true), base_);
  std::ofstream(fast_).close();
  ASSERT_EQ(::chmod(fast_.c_str(), 0755), 0);
  EXPECT_EQ(SelectLinuxInferenceBinary(base_, false), base_);
  EXPECT_EQ(SelectLinuxInferenceBinary(base_, true), fast_);
  EXPECT_EQ(SelectLinuxInferenceBinary("llama-server", true), "llama-server");
#if !defined(__x86_64__)
  EXPECT_FALSE(SupportsLinuxAvx2Worker());
#endif
}

TEST_F(LinuxInferenceBinaryTest, RejectLinkAndSpecialFile) {
  ASSERT_EQ(::symlink(base_.c_str(), fast_.c_str()), 0);
  EXPECT_EQ(SelectLinuxInferenceBinary(base_, true), base_);
  ASSERT_EQ(::unlink(fast_.c_str()), 0);
  ASSERT_EQ(::mkfifo(fast_.c_str(), 0755), 0);
  EXPECT_EQ(SelectLinuxInferenceBinary(base_, true), base_);
}

TEST_F(LinuxInferenceBinaryTest, RejectUnsafeModes) {
  std::ofstream(fast_).close();
  for (const int mode : {0644, 0775, 0757, 04755, 02755}) {
    ASSERT_EQ(::chmod(fast_.c_str(), mode), 0);
    EXPECT_EQ(SelectLinuxInferenceBinary(base_, true), base_);
  }
  ASSERT_EQ(::chmod(fast_.c_str(), 0755), 0);
  ASSERT_EQ(::chmod(root_.c_str(), 0775), 0);
  EXPECT_EQ(SelectLinuxInferenceBinary(base_, true), base_);
}
}  // namespace
}  // namespace mozc::zenz_scorer
