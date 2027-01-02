#include "session/zenz_feedback_store.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "base/file/temp_dir.h"
#include "base/file_util.h"
#include "base/system_util.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

#if defined(_WIN32)
#include <windows.h>
#endif

namespace mozc {
namespace session {
namespace {

#if defined(_WIN32)

std::wstring JoinPath(const std::wstring& lhs, const std::wstring& rhs) {
  if (lhs.empty()) {
    return rhs;
  }
  if (lhs.back() == L'\\') {
    return lhs + rhs;
  }
  return lhs + L"\\" + rhs;
}

bool EnsureDirectory(const std::wstring& path) {
  if (::CreateDirectoryW(path.c_str(), nullptr)) {
    return true;
  }
  return ::GetLastError() == ERROR_ALREADY_EXISTS;
}

std::string WideToUtf8ForTest(const std::wstring& wide) {
  if (wide.empty()) {
    return "";
  }
  const int len = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                        static_cast<int>(wide.size()), nullptr,
                                        0, nullptr, nullptr);
  if (len <= 0) {
    return "";
  }
  std::string utf8(len, '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                        utf8.data(), len, nullptr, nullptr);
  return utf8;
}

// The Windows feedback store lives in the Mozc user profile directory
// (SystemUtil::GetUserProfileDirectory()), so this fixture redirects the user
// profile instead of %USERPROFILE%.
class ScopedUserProfileForZenzFeedbackStoreTest {
 public:
  ScopedUserProfileForZenzFeedbackStoreTest()
      : old_profile_dir_(SystemUtil::GetUserProfileDirectory()) {
    wchar_t temp_path[MAX_PATH] = {};
    const DWORD temp_len = ::GetTempPathW(MAX_PATH, temp_path);
    if (temp_len == 0 || temp_len >= MAX_PATH) {
      return;
    }

    profile_dir_ =
        std::wstring(temp_path, temp_len) +
        L"mozc_zenz_feedback_store_test_" +
        std::to_wstring(::GetCurrentProcessId()) + L"_" +
        std::to_wstring(::GetTickCount64());

    if (!EnsureDirectory(profile_dir_)) {
      return;
    }

    const std::string profile_dir_utf8 = WideToUtf8ForTest(profile_dir_);
    if (profile_dir_utf8.empty()) {
      return;
    }
    SystemUtil::SetUserProfileDirectory(profile_dir_utf8);
    ok_ = true;
  }

  ~ScopedUserProfileForZenzFeedbackStoreTest() {
    SystemUtil::SetUserProfileDirectory(old_profile_dir_);

    ::DeleteFileW(feedback_path().c_str());
    ::RemoveDirectoryW(profile_dir_.c_str());
  }

  bool ok() const { return ok_; }

  std::wstring feedback_path() const {
    return JoinPath(profile_dir_, L"zenz_feedback.tsv");
  }

  std::wstring temp_file_path(const std::string& name) const {
    return JoinPath(profile_dir_, std::wstring(name.begin(), name.end()));
  }

 private:
  bool ok_ = false;
  std::string old_profile_dir_;
  std::wstring profile_dir_;
};

#elif defined(__APPLE__) || defined(MOZKEY_LINUX_SESSION_FEEDBACK)

class ScopedUserProfileForZenzFeedbackStoreTest {
 public:
  ScopedUserProfileForZenzFeedbackStoreTest()
      : old_profile_dir_(SystemUtil::GetUserProfileDirectory()),
        profile_dir_(mozc::testing::MakeTempDirectoryOrDie()) {
    ok_ = !profile_dir_.path().empty();
    if (ok_) {
      SystemUtil::SetUserProfileDirectory(profile_dir_.path());
    }
  }

  ~ScopedUserProfileForZenzFeedbackStoreTest() {
    SystemUtil::SetUserProfileDirectory(old_profile_dir_);
  }

  bool ok() const { return ok_; }

  std::string feedback_path() const {
    return FileUtil::JoinPath(profile_dir_.path(), "zenz_feedback.tsv");
  }

  std::string temp_file_path(const std::string& name) const {
    return FileUtil::JoinPath(profile_dir_.path(), name);
  }

 private:
  bool ok_ = false;
  std::string old_profile_dir_;
  TempDirectory profile_dir_;
};

#endif  // defined(_WIN32) || defined(__APPLE__)

#if defined(_WIN32) || defined(__APPLE__)

// Unlike the existing per-test fixture, this guard permits switching between
// independently allocated directories while restoring the original profile
// even if a fatal assertion ends the test early.
class ScopedFeedbackProfileRestore {
 public:
  ScopedFeedbackProfileRestore()
      : previous_(SystemUtil::GetUserProfileDirectory()) {}
  ~ScopedFeedbackProfileRestore() {
    SystemUtil::SetUserProfileDirectory(previous_);
  }

 private:
  const std::string previous_;
};

#if defined(_WIN32)
// Redirect the old Windows implementation as well. A regression must never
// read, append to, or clear the real user's legacy feedback file.
class ScopedLegacyFeedbackUserProfile {
 public:
  explicit ScopedLegacyFeedbackUserProfile(const std::string& path) {
    wchar_t previous[32767] = {};
    ::SetLastError(ERROR_SUCCESS);
    const DWORD length =
        ::GetEnvironmentVariableW(L"USERPROFILE", previous, 32767);
    const DWORD error = ::GetLastError();
    if (length >= 32767 ||
        (length == 0 && error != ERROR_SUCCESS &&
         error != ERROR_ENVVAR_NOT_FOUND)) {
      return;
    }
    had_previous_ = length != 0 || error != ERROR_ENVVAR_NOT_FOUND;
    previous_.assign(previous, length);
    const std::wstring wide = std::filesystem::u8path(path).wstring();
    if (wide.empty()) {
      return;
    }
    ok_ = ::SetEnvironmentVariableW(L"USERPROFILE", wide.c_str()) != 0;
  }
  ~ScopedLegacyFeedbackUserProfile() {
    if (ok_) {
      ::SetEnvironmentVariableW(L"USERPROFILE",
                                had_previous_ ? previous_.c_str() : nullptr);
    }
  }
  bool ok() const { return ok_; }

 private:
  bool ok_ = false;
  bool had_previous_ = false;
  std::wstring previous_;
};
#endif  // defined(_WIN32)

TEST(ZenzFeedbackStoreTest, UserProfileIsolationPreservesOtherProfiles) {
  const TempDirectory profile_a = testing::MakeTempDirectoryOrDie();
  const TempDirectory profile_b = testing::MakeTempDirectoryOrDie();
  ASSERT_NE(profile_a.path(), profile_b.path());
  const std::string path_a =
      FileUtil::JoinPath(profile_a.path(), "zenz_feedback.tsv");
  const std::string path_b =
      FileUtil::JoinPath(profile_b.path(), "zenz_feedback.tsv");
  const ScopedFeedbackProfileRestore restore_profile;

#if defined(_WIN32)
  const TempDirectory legacy = testing::MakeTempDirectoryOrDie();
  const ScopedLegacyFeedbackUserProfile legacy_profile(legacy.path());
  ASSERT_TRUE(legacy_profile.ok());
  const std::string app_data = FileUtil::JoinPath(legacy.path(), "AppData");
  const std::string local_low = FileUtil::JoinPath(app_data, "LocalLow");
  const std::string legacy_dir = FileUtil::JoinPath(local_low, "Mozc");
  ASSERT_TRUE(FileUtil::CreateDirectory(app_data).ok());
  ASSERT_TRUE(FileUtil::CreateDirectory(local_low).ok());
  ASSERT_TRUE(FileUtil::CreateDirectory(legacy_dir).ok());
  const std::string legacy_path =
      FileUtil::JoinPath(legacy_dir, "zenz_feedback.tsv");
  const std::string legacy_contents =
      "v2\taccepted\tprofile_key\tempty\tlegacy_value\t\n";
  ASSERT_TRUE(FileUtil::SetContents(legacy_path, legacy_contents).ok());
#endif  // defined(_WIN32)

  // Reuse one store instance to exercise the process-wide file cache as well
  // as the path resolver. The two profiles use the same reading.
  ZenzFeedbackStore store;
  SystemUtil::SetUserProfileDirectory(profile_a.path());
  ASSERT_TRUE(store.ListEntries().empty());
  ASSERT_TRUE(store.RecordAccepted("profile_key", "empty", "value_a"));
  const auto a_contents = FileUtil::GetContents(path_a);
  ASSERT_TRUE(a_contents.ok());
  ASSERT_FALSE(a_contents->empty());
  EXPECT_FALSE(FileUtil::FileExists(path_b).ok());
  const auto a_candidates = store.GetAcceptedCandidates("profile_key", "empty");
  ASSERT_EQ(a_candidates.size(), 1);
  EXPECT_EQ(a_candidates[0].value, "value_a");

  SystemUtil::SetUserProfileDirectory(profile_b.path());
  ASSERT_TRUE(store.ListEntries().empty());
  EXPECT_TRUE(store.GetAcceptedCandidates("profile_key", "empty").empty());
  ASSERT_TRUE(store.RecordAccepted("profile_key", "empty", "value_b"));
  ASSERT_TRUE(store.RecordAccepted("profile_key", "empty", "keep_b"));
  ASSERT_TRUE(FileUtil::FileExists(path_b).ok());
  EXPECT_EQ(store.Decide("profile_key", "empty", "value_a").accepted_count, 0);
  EXPECT_EQ(store.Decide("profile_key", "empty", "value_b").accepted_count, 1);
  ASSERT_TRUE(store.DeleteEntry("profile_key", "empty", "value_b"));
  const auto b_entries = store.ListEntries();
  ASSERT_EQ(b_entries.size(), 1);
  EXPECT_EQ(b_entries[0].value, "keep_b");
  ASSERT_TRUE(store.ClearAll());
  EXPECT_TRUE(store.ListEntries().empty());
  EXPECT_FALSE(FileUtil::FileExists(path_b).ok());

  // An unavailable profile must fail rather than fall back to another store.
  const std::string blocked = FileUtil::JoinPath(profile_b.path(), "blocked");
  ASSERT_TRUE(FileUtil::SetContents(blocked, "not a directory").ok());
  SystemUtil::SetUserProfileDirectory(blocked);
  EXPECT_FALSE(store.RecordAccepted("profile_key", "empty", "unwanted"));
  EXPECT_FALSE(store.ClearAll());
  EXPECT_TRUE(store.ListEntries().empty());

  SystemUtil::SetUserProfileDirectory(profile_a.path());
  const auto restored = store.GetAcceptedCandidates("profile_key", "empty");
  ASSERT_EQ(restored.size(), 1);
  EXPECT_EQ(restored[0].value, "value_a");
  EXPECT_EQ(restored[0].accepted_count, 1);
  const auto final_a = FileUtil::GetContents(path_a);
  ASSERT_TRUE(final_a.ok());
  EXPECT_EQ(*final_a, *a_contents);
#if defined(_WIN32)
  const auto final_legacy = FileUtil::GetContents(legacy_path);
  ASSERT_TRUE(final_legacy.ok());
  EXPECT_EQ(*final_legacy, legacy_contents);
#endif  // defined(_WIN32)
}

TEST(ZenzFeedbackStoreTest, GetAcceptedCandidatesAllowsSingleAcceptedAndSorts) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  // One accepted record is enough and should be returned.
  store.RecordAccepted("k", "empty", "弱い");

  // accepted=2, rejected=0, margin=2. Returned.
  store.RecordAccepted("k", "empty", "強い");
  store.RecordAccepted("k", "empty", "強い");

  // accepted=3, rejected=1, margin=2. Returned and sorted before "強い"
  // because accepted_count is larger.
  store.RecordAccepted("k", "empty", "さらに強い");
  store.RecordAccepted("k", "empty", "さらに強い");
  store.RecordAccepted("k", "empty", "さらに強い");
  store.RecordRejected("k", "empty", "さらに強い", "explicit_reject");

  // Ordinary rejected feedback is a ranking signal, not a hard exclusion.
  // accepted=2 and two medium rejections still produce a positive score, so the
  // candidate remains available but is sorted below stronger candidates.
  store.RecordAccepted("k", "empty", "拒否優勢");
  store.RecordAccepted("k", "empty", "拒否優勢");
  store.RecordRejected("k", "empty", "拒否優勢", "explicit_reject");
  store.RecordRejected("k", "empty", "拒否優勢", "explicit_reject");

  // Different key must be ignored.
  store.RecordAccepted("other", "empty", "別キー");
  store.RecordAccepted("other", "empty", "別キー");
  store.RecordAccepted("other", "empty", "別キー");

  // Sensitive-like context must never be used for normal candidate promotion,
  // even if it has many accepted records.
  store.RecordAccepted("k", "sensitive_like", "機密文脈");
  store.RecordAccepted("k", "sensitive_like", "機密文脈");
  store.RecordAccepted("k", "sensitive_like", "機密文脈");

  const std::vector<ZenzFeedbackCandidate> candidates =
      store.GetAcceptedCandidates("k", "empty");

  ASSERT_EQ(candidates.size(), 4);

  EXPECT_EQ(candidates[0].value, "さらに強い");
  EXPECT_EQ(candidates[0].accepted_count, 3);
  EXPECT_EQ(candidates[0].rejected_count, 1);
  EXPECT_EQ(candidates[0].reason, "feedback_preferred");

  EXPECT_EQ(candidates[1].value, "強い");
  EXPECT_EQ(candidates[1].accepted_count, 2);
  EXPECT_EQ(candidates[1].rejected_count, 0);
  EXPECT_EQ(candidates[1].reason, "feedback_preferred");

  EXPECT_EQ(candidates[2].value, "拒否優勢");
  EXPECT_EQ(candidates[2].accepted_count, 2);
  EXPECT_EQ(candidates[2].rejected_count, 2);
  EXPECT_EQ(candidates[2].reason, "feedback_preferred");
  EXPECT_GT(candidates[2].total_score, 0);

  EXPECT_EQ(candidates[3].value, "弱い");
  EXPECT_EQ(candidates[3].accepted_count, 1);
  EXPECT_EQ(candidates[3].rejected_count, 0);
  EXPECT_EQ(candidates[3].reason, "feedback_preferred");
}

TEST(ZenzFeedbackStoreTest,
     ManualHardRejectBypassesAutomaticLengthAndRespectsContext) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  store.RecordRejected("あい", "japanese_only", "亜衣", "hard_reject");
  store.RecordRejected("あい", "sensitive_like", "愛", "hard_reject");
  store.RecordRejected("あい", "empty", "藍", "space_revert_zenz_to_mozc");

  EXPECT_TRUE(store.IsManuallyBlocked("あい", "empty", "亜衣"));
  EXPECT_TRUE(store.IsManuallyBlocked("あい", "japanese_only", "亜衣"));
  EXPECT_FALSE(store.IsManuallyBlocked("あい", "empty", "愛"));
  EXPECT_TRUE(store.IsManuallyBlocked("あい", "sensitive_like", "愛"));
  EXPECT_FALSE(store.IsManuallyBlocked("あい", "empty", "藍"));
  EXPECT_FALSE(store.IsManuallyBlocked("あい", "empty", "青"));
}

TEST(ZenzFeedbackStoreTest, DecideTreatsOrdinaryRejectedAsSoftSignal) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordRejected("k", "empty", "v", "space_revert_zenz_to_mozc");

  ZenzFeedbackDecision decision = store.Decide("k", "empty", "v");
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kNeutral);
  EXPECT_EQ(decision.reason, "feedback_downgraded");
  EXPECT_EQ(decision.accepted_count, 0);
  EXPECT_EQ(decision.rejected_count, 1);
  EXPECT_LT(decision.total_score, 0);

  store.RecordAccepted("k", "empty", "v");
  decision = store.Decide("k", "empty", "v");
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kPrefer);
  EXPECT_EQ(decision.reason, "feedback_preferred");
  EXPECT_EQ(decision.accepted_count, 1);
  EXPECT_EQ(decision.rejected_count, 1);
  EXPECT_GT(decision.total_score, 0);
}

TEST(ZenzFeedbackStoreTest,
     CancelVisibleZenzRejectUsesExplicitConversionWeight) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "empty", "v");
  store.RecordRejected(
      "k", "empty", "v", "cancel_visible_zenz_to_composition");

  const ZenzFeedbackDecision decision =
      store.Decide("k", "empty", "v");

  EXPECT_EQ(decision.accepted_count, 1);
  EXPECT_EQ(decision.rejected_count, 1);
  EXPECT_EQ(decision.positive_score, 1000);
  EXPECT_EQ(decision.negative_score, 400);
  EXPECT_EQ(decision.total_score, 600);
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kPrefer);
}

TEST(ZenzFeedbackStoreTest,
     DecideAutoBlockPolicyUsesMinimumRejectCountAndPercentageDynamically) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "empty", "v");
  store.RecordAccepted("k", "empty", "v");
  store.RecordAccepted("k", "empty", "v");
  store.RecordRejected("k", "empty", "v", "space_revert_zenz_to_mozc");
  store.RecordRejected("k", "empty", "v", "space_revert_zenz_to_mozc");

  ZenzFeedbackAutoBlockPolicy policy;
  policy.enabled = true;
  policy.minimum_reject_count = 2;
  policy.minimum_reject_percentage = 50;

  // 2 / (3 + 2) = 40%, so the count is sufficient but the percentage is not.
  ZenzFeedbackDecision decision = store.Decide("k", "empty", "v", policy);
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kPrefer);
  EXPECT_EQ(decision.reason, "feedback_preferred");
  EXPECT_FALSE(decision.auto_blocked);
  EXPECT_EQ(decision.accepted_count, 3);
  EXPECT_EQ(decision.rejected_count, 2);
  EXPECT_EQ(decision.auto_block_reject_count, 2);

  policy.minimum_reject_percentage = 40;
  decision = store.Decide("k", "empty", "v", policy);
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kReject);
  EXPECT_EQ(decision.reason, "feedback_auto_blocked");
  EXPECT_TRUE(decision.auto_blocked);

  policy.minimum_reject_count = 3;
  decision = store.Decide("k", "empty", "v", policy);
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kPrefer);
  EXPECT_FALSE(decision.auto_blocked);

  policy.enabled = false;
  policy.minimum_reject_count = 1;
  policy.minimum_reject_percentage = 1;
  decision = store.Decide("k", "empty", "v", policy);
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kPrefer);
  EXPECT_FALSE(decision.auto_blocked);
}

TEST(ZenzFeedbackStoreTest, AutoBlockDefaultShapeSelfRecoversAfterMajorityMatches) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  ZenzFeedbackAutoBlockPolicy policy;
  policy.enabled = true;
  policy.minimum_reject_count = 1;
  policy.minimum_reject_percentage = 50;

  store.RecordRejected("k", "empty", "v", "space_revert_zenz_to_mozc");
  ZenzFeedbackDecision decision = store.Decide("k", "empty", "v", policy);
  EXPECT_TRUE(decision.auto_blocked);

  store.RecordAccepted("k", "empty", "v");
  decision = store.Decide("k", "empty", "v", policy);
  EXPECT_TRUE(decision.auto_blocked);  // 1 / 2 == 50%.

  store.RecordAccepted("k", "empty", "v");
  decision = store.Decide("k", "empty", "v", policy);
  EXPECT_FALSE(decision.auto_blocked);  // 1 / 3 < 50%.
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kPrefer);

  const std::vector<ZenzFeedbackEntry> entries = store.ListEntries(policy);
  ASSERT_EQ(entries.size(), 1);
  EXPECT_EQ(entries[0].auto_block_reject_percentage, 33);
}

TEST(ZenzFeedbackStoreTest,
     DecideStopsPreferenceWhenOrdinaryRejectCountDominates) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "empty", "v");
  store.RecordRejected("k", "empty", "v", "space_revert_zenz_to_mozc");
  store.RecordRejected("k", "empty", "v", "space_revert_zenz_to_mozc");

  ZenzFeedbackDecision decision = store.Decide("k", "empty", "v");
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kNeutral);
  EXPECT_EQ(decision.reason, "feedback_reject_count_dominant");
  EXPECT_FALSE(decision.auto_blocked);
  EXPECT_FALSE(decision.hard_rejected);
  EXPECT_EQ(decision.accepted_count, 1);
  EXPECT_EQ(decision.rejected_count, 2);
  EXPECT_EQ(decision.auto_block_reject_count, 2);
  EXPECT_GT(decision.total_score, 0);

  EXPECT_TRUE(store.GetRankedCandidates("k", "empty").empty());

  const std::vector<ZenzFeedbackEntry> entries = store.ListEntries();
  ASSERT_EQ(entries.size(), 1);
  EXPECT_EQ(entries[0].reason, "feedback_reject_count_dominant");
}

TEST(ZenzFeedbackStoreTest, AutoBlockPolicyUsesExactContextClass) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "japanese_only", "v");
  store.RecordRejected("k", "japanese_only", "v",
                       "space_revert_zenz_to_mozc");
  store.RecordRejected("k", "japanese_only", "v",
                       "space_revert_zenz_to_mozc");

  ZenzFeedbackAutoBlockPolicy policy;
  policy.enabled = true;
  policy.minimum_reject_count = 2;
  policy.minimum_reject_percentage = 50;

  ZenzFeedbackDecision decision = store.Decide("k", "empty", "v", policy);
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kPrefer);
  EXPECT_EQ(decision.reason, "feedback_preferred");
  EXPECT_FALSE(decision.auto_blocked);
  EXPECT_EQ(decision.auto_block_reject_count, 0);

  decision = store.Decide("k", "japanese_only", "v", policy);
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kReject);
  EXPECT_EQ(decision.reason, "feedback_auto_blocked");
  EXPECT_TRUE(decision.auto_blocked);
  EXPECT_EQ(decision.auto_block_reject_count, 2);
}

TEST(ZenzFeedbackStoreTest, DecideAllowsFutureHardRejectReason) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordRejected("k", "empty", "v", "hard_reject");

  ZenzFeedbackDecision decision = store.Decide("k", "empty", "v");
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kReject);
  EXPECT_EQ(decision.reason, "feedback_hard_rejected");
  EXPECT_TRUE(decision.hard_rejected);
}

TEST(ZenzFeedbackStoreTest, ManualBlockIsPersistentAndIdempotent) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  EXPECT_TRUE(store.RecordManualBlock("あいうえお", "empty", "愛上尾"));
  EXPECT_TRUE(store.RecordManualBlock("あいうえお", "empty", "愛上尾"));
  EXPECT_TRUE(store.IsManuallyBlocked("あいうえお", "empty", "愛上尾"));
  EXPECT_FALSE(store.IsManuallyBlocked("あいうえお", "empty", "愛上緒"));
  const auto entries = store.ListEntries();
  ASSERT_EQ(entries.size(), 1);
  EXPECT_TRUE(entries[0].hard_rejected);
  EXPECT_EQ(entries[0].rejected_count, 1);
  EXPECT_FALSE(store.RecordManualBlock("bad\nkey", "empty", "v"));
}

TEST(ZenzFeedbackStoreTest, DecideHardRejectOverridesAcceptedFeedback) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "empty", "v");
  store.RecordAccepted("k", "empty", "v");
  store.RecordAccepted("k", "empty", "v");
  store.RecordRejected("k", "empty", "v", "hard_reject");

  const ZenzFeedbackDecision decision = store.Decide("k", "empty", "v");
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kReject);
  EXPECT_EQ(decision.reason, "feedback_hard_rejected");
  EXPECT_TRUE(decision.hard_rejected);
  EXPECT_GT(decision.total_score, 0);
}

TEST(ZenzFeedbackStoreTest, GetRankedCandidatesExcludesHardRejectedValue) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "empty", "kept");
  store.RecordAccepted("k", "empty", "blocked");
  store.RecordAccepted("k", "empty", "blocked");
  store.RecordAccepted("k", "empty", "blocked");
  store.RecordRejected("k", "empty", "blocked", "hard_reject");

  const std::vector<ZenzFeedbackCandidate> candidates =
      store.GetRankedCandidates("k", "empty");

  ASSERT_EQ(candidates.size(), 1);
  EXPECT_EQ(candidates[0].value, "kept");
  EXPECT_FALSE(candidates[0].hard_rejected);
}

TEST(ZenzFeedbackStoreTest,
     GetRankedCandidatesExcludesAutoBlockedValueOnlyWhenPolicyEnabled) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "empty", "kept");
  store.RecordAccepted("k", "empty", "blocked");
  store.RecordAccepted("k", "empty", "blocked");
  store.RecordAccepted("k", "empty", "blocked");
  store.RecordRejected("k", "empty", "blocked",
                       "space_revert_zenz_to_mozc");
  store.RecordRejected("k", "empty", "blocked",
                       "space_revert_zenz_to_mozc");

  ZenzFeedbackAutoBlockPolicy policy;
  policy.enabled = true;
  policy.minimum_reject_count = 2;
  policy.minimum_reject_percentage = 40;

  std::vector<ZenzFeedbackCandidate> candidates =
      store.GetRankedCandidates("k", "empty", policy);

  ASSERT_EQ(candidates.size(), 1);
  EXPECT_EQ(candidates[0].value, "kept");

  policy.enabled = false;
  candidates = store.GetRankedCandidates("k", "empty", policy);

  ASSERT_EQ(candidates.size(), 2);
  EXPECT_EQ(candidates[0].value, "blocked");
  EXPECT_EQ(candidates[1].value, "kept");
}

TEST(ZenzFeedbackStoreTest,
     GetRankedCandidatesExcludesRejectDominantValueWithoutAutoBlock) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "empty", "kept");
  store.RecordAccepted("k", "empty", "dominant");
  store.RecordRejected("k", "empty", "dominant",
                       "space_revert_zenz_to_mozc");
  store.RecordRejected("k", "empty", "dominant",
                       "space_revert_zenz_to_mozc");

  ZenzFeedbackAutoBlockPolicy policy;
  policy.enabled = false;
  policy.minimum_reject_count = 1;
  policy.minimum_reject_percentage = 50;

  const std::vector<ZenzFeedbackCandidate> candidates =
      store.GetRankedCandidates("k", "empty", policy);

  ASSERT_EQ(candidates.size(), 1);
  EXPECT_EQ(candidates[0].value, "kept");
}

TEST(ZenzFeedbackStoreTest,
     GetAcceptedCandidatesSharesSafeContextClassesForPromotion) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  // Feedback learned with a safe Japanese context must still help ordinary
  // conversion where the current lookup context is empty.  Otherwise a useful
  // Zenz correction disappears simply because the later conversion has no
  // preceding text.
  store.RecordAccepted("かれはてんてきです", "japanese_only", "彼は天敵です");

  const std::vector<ZenzFeedbackCandidate> empty_candidates =
      store.GetAcceptedCandidates("かれはてんてきです", "empty");

  ASSERT_EQ(empty_candidates.size(), 1);
  EXPECT_EQ(empty_candidates[0].value, "彼は天敵です");
  EXPECT_EQ(empty_candidates[0].accepted_count, 1);
  EXPECT_EQ(empty_candidates[0].rejected_count, 0);
  EXPECT_EQ(empty_candidates[0].reason, "feedback_preferred");

  const std::vector<ZenzFeedbackCandidate> symbol_candidates =
      store.GetAcceptedCandidates("かれはてんてきです", "symbol_or_other");

  ASSERT_EQ(symbol_candidates.size(), 1);
  EXPECT_EQ(symbol_candidates[0].value, "彼は天敵です");
  EXPECT_EQ(symbol_candidates[0].accepted_count, 1);
  EXPECT_EQ(symbol_candidates[0].rejected_count, 0);
  EXPECT_EQ(symbol_candidates[0].reason, "feedback_preferred");
}

TEST(ZenzFeedbackStoreTest,
     GetAcceptedCandidatesAggregatesSafeContextClassesByValue) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordAccepted("かれはてんてきです", "empty", "彼は天敵です");
  store.RecordAccepted("かれはてんてきです", "japanese_only", "彼は天敵です");
  store.RecordAccepted("かれはてんてきです", "japanese_with_punctuation",
                       "彼は天敵です");
  store.RecordRejected("かれはてんてきです", "empty", "彼は天敵です",
                       "explicit_reject");

  const std::vector<ZenzFeedbackCandidate> candidates =
      store.GetAcceptedCandidates("かれはてんてきです", "empty");

  ASSERT_EQ(candidates.size(), 1);
  EXPECT_EQ(candidates[0].value, "彼は天敵です");
  EXPECT_EQ(candidates[0].accepted_count, 3);
  EXPECT_EQ(candidates[0].rejected_count, 1);
  EXPECT_EQ(candidates[0].reason, "feedback_preferred");
}

TEST(ZenzFeedbackStoreTest,
     GetAcceptedCandidatesDoesNotShareSensitiveLikeContext) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordAccepted("secret_key", "sensitive_like", "秘密候補");
  store.RecordAccepted("secret_key", "sensitive_like", "秘密候補");
  store.RecordAccepted("secret_key", "sensitive_like", "秘密候補");

  EXPECT_TRUE(
      store.GetAcceptedCandidates("secret_key", "empty").empty());
  EXPECT_TRUE(
      store.GetAcceptedCandidates("secret_key", "japanese_only").empty());
  EXPECT_TRUE(
      store.GetAcceptedCandidates("secret_key", "symbol_or_other").empty());
}

TEST(ZenzFeedbackStoreTest,
     GetAcceptedCandidatesAllowsSensitiveLikeExactMatch) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted(
      "はげんざいこうですが",
      "sensitive_like",
      "は現在こうですが");

  const std::vector<ZenzFeedbackCandidate> candidates =
      store.GetAcceptedCandidates(
          "はげんざいこうですが",
          "sensitive_like");

  ASSERT_EQ(candidates.size(), 1);
  EXPECT_EQ(candidates[0].value, "は現在こうですが");
  EXPECT_EQ(candidates[0].accepted_count, 1);
  EXPECT_EQ(candidates[0].rejected_count, 0);

  const std::vector<ZenzFeedbackCandidate> normal_candidates =
      store.GetAcceptedCandidates(
          "はげんざいこうですが",
          "empty");

  EXPECT_TRUE(normal_candidates.empty());
}

TEST(ZenzFeedbackStoreTest, GetAcceptedCandidatesAcceptsUtf8Bom) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  // Create the feedback directory first.  This test intentionally
  // overwrites the TSV directly to simulate a file saved by tools/editors that
  // write UTF-8 with BOM.
  store.RecordAccepted("__mkdir__", "empty", "__mkdir__");

  {
    std::ofstream file(profile.feedback_path(),
                       std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(file);
    file << "\xEF\xBB\xBF"
         << "v2\taccepted\tかれはてんてきです\tjapanese_only\t彼は天敵です\t\n";
  }

  const std::vector<ZenzFeedbackCandidate> candidates =
      store.GetAcceptedCandidates("かれはてんてきです", "empty");

  ASSERT_EQ(candidates.size(), 1);
  EXPECT_EQ(candidates[0].value, "彼は天敵です");
  EXPECT_EQ(candidates[0].accepted_count, 1);
  EXPECT_EQ(candidates[0].rejected_count, 0);
  EXPECT_EQ(candidates[0].reason, "feedback_preferred");
}

TEST(ZenzFeedbackStoreTest, GetAcceptedCandidatesNormalizesEmptyContextClass) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordAccepted("empty_context_key", "", "空文脈候補");
  store.RecordAccepted("empty_context_key", "", "空文脈候補");

  const std::vector<ZenzFeedbackCandidate> candidates_from_empty =
      store.GetAcceptedCandidates("empty_context_key", "");
  const std::vector<ZenzFeedbackCandidate> candidates_from_empty_label =
      store.GetAcceptedCandidates("empty_context_key", "empty");

  ASSERT_EQ(candidates_from_empty.size(), 1);
  EXPECT_EQ(candidates_from_empty[0].value, "空文脈候補");
  EXPECT_EQ(candidates_from_empty[0].accepted_count, 2);
  EXPECT_EQ(candidates_from_empty[0].rejected_count, 0);

  ASSERT_EQ(candidates_from_empty_label.size(), 1);
  EXPECT_EQ(candidates_from_empty_label[0].value, "空文脈候補");
  EXPECT_EQ(candidates_from_empty_label[0].accepted_count, 2);
  EXPECT_EQ(candidates_from_empty_label[0].rejected_count, 0);
}

TEST(ZenzFeedbackStoreTest, ListEntriesAggregatesExactEntries) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordAccepted("b", "empty", "B");
  store.RecordRejected("b", "empty", "B", "explicit_reject");
  store.RecordAccepted("a", "japanese_only", "A");

  const std::vector<ZenzFeedbackEntry> entries = store.ListEntries();

  ASSERT_EQ(entries.size(), 2);

  EXPECT_EQ(entries[0].key, "a");
  EXPECT_EQ(entries[0].context_class, "japanese_only");
  EXPECT_EQ(entries[0].value, "A");
  EXPECT_EQ(entries[0].accepted_count, 1);
  EXPECT_EQ(entries[0].rejected_count, 0);
  EXPECT_EQ(entries[0].reason, "feedback_preferred");

  EXPECT_EQ(entries[1].key, "b");
  EXPECT_EQ(entries[1].context_class, "empty");
  EXPECT_EQ(entries[1].value, "B");
  EXPECT_EQ(entries[1].accepted_count, 1);
  EXPECT_EQ(entries[1].rejected_count, 1);
  EXPECT_EQ(entries[1].reason, "feedback_preferred");
  EXPECT_GT(store.Decide("b", "empty", "B").total_score, 0);
}

TEST(ZenzFeedbackStoreTest,
     FullSequenceFeedbackDoesNotMatchSegmentLocalLookup) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  // ZenzFeedbackStore is scoped to the complete Zenz reading/correction pair.
  // Recording a full-sequence observation must not implicitly create
  // segment-local or lexical-unit feedback.
  store.RecordAccepted("full_sequence_reading", "japanese_only",
                       "full_sequence_correction");
  store.RecordRejected("full_sequence_reading", "japanese_only",
                       "full_sequence_correction",
                       "space_revert_zenz_to_mozc");

  const std::vector<ZenzFeedbackCandidate> full_candidates =
      store.GetRankedCandidates("full_sequence_reading", "empty");
  ASSERT_EQ(full_candidates.size(), 1);
  EXPECT_EQ(full_candidates[0].value, "full_sequence_correction");
  EXPECT_EQ(full_candidates[0].accepted_count, 1);
  EXPECT_EQ(full_candidates[0].rejected_count, 1);
  EXPECT_GT(full_candidates[0].total_score, 0);

  EXPECT_TRUE(store.GetRankedCandidates("segment_reading", "empty").empty());
  EXPECT_EQ(store.Decide("segment_reading", "empty", "segment_correction")
                .action,
            ZenzFeedbackAction::kNeutral);

  const std::vector<ZenzFeedbackEntry> entries = store.ListEntries();
  ASSERT_EQ(entries.size(), 1);
  EXPECT_EQ(entries[0].key, "full_sequence_reading");
  EXPECT_EQ(entries[0].context_class, "japanese_only");
  EXPECT_EQ(entries[0].value, "full_sequence_correction");
  EXPECT_EQ(entries[0].accepted_count, 1);
  EXPECT_EQ(entries[0].rejected_count, 1);
}

TEST(ZenzFeedbackStoreTest, AcceptedAppendReportsSuccessAndValidationFailure) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  EXPECT_TRUE(store.RecordAccepted("k", "empty", "v"));
  // An unsafe record cannot be appended or later compensated.
  EXPECT_FALSE(store.RecordAccepted("bad\nkey", "empty", "v"));
  const ZenzFeedbackDecision decision = store.Decide("k", "empty", "v");
  EXPECT_EQ(decision.accepted_count, 1);
}

#if defined(_WIN32)
TEST(ZenzFeedbackStoreTest, AcceptedAppendReportsExclusiveFileLockFailure) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted("k", "empty", "v"));

  const std::wstring path = profile.feedback_path();
  HANDLE lock = ::CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  ASSERT_NE(lock, INVALID_HANDLE_VALUE);
  EXPECT_FALSE(store.RecordAccepted("k", "empty", "v"));
  ::CloseHandle(lock);

  const ZenzFeedbackDecision decision = store.Decide("k", "empty", "v");
  EXPECT_EQ(decision.accepted_count, 1);
}
#endif  // _WIN32

TEST(ZenzFeedbackStoreTest, AcceptedRollbackCancelsOnlyOneAcceptedObservation) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "empty", "v");
  store.RecordAccepted("k", "empty", "v");
  store.RecordAcceptedRollback("k", "empty", "v", "undo_after_commit");

  const ZenzFeedbackDecision decision = store.Decide("k", "empty", "v");
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kPrefer);
  EXPECT_EQ(decision.accepted_count, 1);
  EXPECT_EQ(decision.rejected_count, 0);
  EXPECT_GT(decision.total_score, 0);
}

TEST(ZenzFeedbackStoreTest, AcceptedRollbackDoesNotCreateNegativeEvidence) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("k", "empty", "v");
  store.RecordAcceptedRollback("k", "empty", "v", "backspace_after_commit");

  const ZenzFeedbackDecision decision = store.Decide("k", "empty", "v");
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kNeutral);
  EXPECT_EQ(decision.accepted_count, 0);
  EXPECT_EQ(decision.rejected_count, 0);
  EXPECT_EQ(decision.total_score, 0);
  EXPECT_TRUE(store.ListEntries().empty());

  // A later real acceptance must not be consumed by an older rollback marker.
  store.RecordAccepted("k", "empty", "v");
  const ZenzFeedbackDecision accepted_again =
      store.Decide("k", "empty", "v");
  EXPECT_EQ(accepted_again.action, ZenzFeedbackAction::kPrefer);
  EXPECT_EQ(accepted_again.accepted_count, 1);
  EXPECT_EQ(accepted_again.rejected_count, 0);
}

TEST(ZenzFeedbackStoreTest, DeleteEntryRemovesOnlyMatchingRawRecords) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordAccepted("k", "empty", "削除対象");
  store.RecordAccepted("k", "empty", "削除対象");
  store.RecordRejected("k", "empty", "削除対象", "explicit_reject");
  store.RecordAccepted("k", "empty", "残す");
  store.RecordAccepted("k", "japanese_only", "削除対象");

  EXPECT_TRUE(store.DeleteEntry("k", "empty", "削除対象"));

  const std::vector<ZenzFeedbackEntry> entries = store.ListEntries();

  ASSERT_EQ(entries.size(), 2);

  auto find_entry = [&](const char* key,
                        const char* context_class,
                        const char* value) -> const ZenzFeedbackEntry* {
    for (const ZenzFeedbackEntry& entry : entries) {
      if (entry.key == key &&
          entry.context_class == context_class &&
          entry.value == value) {
        return &entry;
      }
    }
    return nullptr;
  };

  EXPECT_EQ(find_entry("k", "empty", "削除対象"), nullptr);

  const ZenzFeedbackEntry* empty_remaining =
      find_entry("k", "empty", "残す");
  ASSERT_NE(empty_remaining, nullptr);
  EXPECT_EQ(empty_remaining->accepted_count, 1);
  EXPECT_EQ(empty_remaining->rejected_count, 0);
  EXPECT_EQ(empty_remaining->reason, "feedback_preferred");

  const ZenzFeedbackEntry* japanese_only_remaining =
      find_entry("k", "japanese_only", "削除対象");
  ASSERT_NE(japanese_only_remaining, nullptr);
  EXPECT_EQ(japanese_only_remaining->accepted_count, 1);
  EXPECT_EQ(japanese_only_remaining->rejected_count, 0);
  EXPECT_EQ(japanese_only_remaining->reason, "feedback_preferred");
}

TEST(ZenzFeedbackStoreTest, ClearAllRemovesAllEntries) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordAccepted("k", "empty", "v");
  ASSERT_FALSE(store.ListEntries().empty());

  EXPECT_TRUE(store.ClearAll());
  EXPECT_TRUE(store.ListEntries().empty());

  std::ifstream file(profile.feedback_path(), std::ios::binary);
  EXPECT_FALSE(file);
}

TEST(ZenzFeedbackStoreTest, ExportAndImportReplacePreservesRecords) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordAccepted("k", "empty", "v");
  store.RecordRejected("k", "empty", "v", "explicit_reject");

  const auto export_path = profile.temp_file_path("export.tsv");
  ASSERT_TRUE(store.ExportToFile(export_path));

  ASSERT_TRUE(store.ClearAll());
  ASSERT_TRUE(store.ListEntries().empty());

  ASSERT_TRUE(store.ImportFromFile(
      export_path, ZenzFeedbackImportMode::kReplace));

  const std::vector<ZenzFeedbackEntry> entries = store.ListEntries();

  ASSERT_EQ(entries.size(), 1);
  EXPECT_EQ(entries[0].key, "k");
  EXPECT_EQ(entries[0].context_class, "empty");
  EXPECT_EQ(entries[0].value, "v");
  EXPECT_EQ(entries[0].accepted_count, 1);
  EXPECT_EQ(entries[0].rejected_count, 1);
  EXPECT_EQ(entries[0].reason, "feedback_preferred");
  EXPECT_GT(store.Decide("k", "empty", "v").total_score, 0);
}

TEST(ZenzFeedbackStoreTest, ImportAppendKeepsExistingRecords) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordAccepted("existing", "empty", "既存");

  const auto import_path = profile.temp_file_path("import_append.tsv");
  {
    std::ofstream file(import_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(file);
    file << "v2\taccepted\timported\tempty\t追加\t\n";
  }

  ASSERT_TRUE(store.ImportFromFile(
      import_path, ZenzFeedbackImportMode::kAppend));

  const std::vector<ZenzFeedbackEntry> entries = store.ListEntries();

  ASSERT_EQ(entries.size(), 2);
  EXPECT_EQ(entries[0].key, "existing");
  EXPECT_EQ(entries[0].value, "既存");
  EXPECT_EQ(entries[1].key, "imported");
  EXPECT_EQ(entries[1].value, "追加");
}

TEST(ZenzFeedbackStoreTest, ImportRejectsMalformedFileWithoutChangingExisting) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;

  store.RecordAccepted("existing", "empty", "既存");

  const auto import_path =
      profile.temp_file_path("import_malformed.tsv");
  {
    std::ofstream file(import_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(file);
    file << "v2\tunknown_action\tk\tempty\tv\t\n";
  }

  EXPECT_FALSE(store.ImportFromFile(
      import_path, ZenzFeedbackImportMode::kAppend));

  const std::vector<ZenzFeedbackEntry> entries = store.ListEntries();

  ASSERT_EQ(entries.size(), 1);
  EXPECT_EQ(entries[0].key, "existing");
  EXPECT_EQ(entries[0].context_class, "empty");
  EXPECT_EQ(entries[0].value, "既存");
  EXPECT_EQ(entries[0].accepted_count, 1);
  EXPECT_EQ(entries[0].rejected_count, 0);
}

TEST(ZenzFeedbackStoreTest, MinimumKeyLengthExcludesAutomaticButRecordsRemain) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  store.RecordAccepted("はし", "japanese_only", "橋");
  store.RecordRejected("はし", "japanese_only", "橋",
                       "space_revert_zenz_to_mozc");
  store.RecordAccepted("おねがいします", "empty", "お願いします");

  ZenzFeedbackReusePolicy policy;
  policy.minimum_key_length_enabled = true;
  policy.minimum_key_length = 7;
  policy.auto_block_policy.enabled = true;
  policy.auto_block_policy.minimum_reject_count = 1;
  policy.auto_block_policy.minimum_reject_percentage = 50;

  const auto short_decision = store.Decide("はし", "japanese_only", "橋", policy);
  EXPECT_EQ(short_decision.action, ZenzFeedbackAction::kNeutral);
  EXPECT_EQ(short_decision.reason, "feedback_key_length_excluded");
  EXPECT_EQ(short_decision.accepted_count, 1);
  EXPECT_EQ(short_decision.rejected_count, 1);
  EXPECT_FALSE(short_decision.auto_blocked);
  EXPECT_TRUE(store.GetRankedCandidates("はし", "empty", policy).empty());
  EXPECT_TRUE(store.GetAcceptedCandidates("はし", "empty", policy).empty());

  const auto long_decision = store.Decide("おねがいします", "empty",
                                          "お願いします", policy);
  EXPECT_EQ(long_decision.action, ZenzFeedbackAction::kPrefer);
  EXPECT_EQ(store.GetRankedCandidates("おねがいします", "empty", policy).size(), 1);

  const auto entries = store.ListEntries(policy);
  ASSERT_EQ(entries.size(), 2);
  for (const auto& entry : entries) {
    EXPECT_EQ(entry.reuse_excluded, entry.key == "はし");
  }
}

TEST(ZenzFeedbackStoreTest, MinimumKeyLengthBoundarySixAndSeven) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());

  ZenzFeedbackStore store;
  // Both keys are Unicode kana strings; this must not count UTF-8 bytes.
  store.RecordAccepted("あしたはあめ", "empty", "明日は雨");  // 6 chars
  store.RecordAccepted("おねがいします", "empty", "お願いします");  // 7 chars

  ZenzFeedbackReusePolicy policy;
  policy.minimum_key_length_enabled = true;
  policy.minimum_key_length = 7;

  EXPECT_TRUE(store.GetRankedCandidates("あしたはあめ", "empty", policy).empty());
  EXPECT_EQ(store.Decide("あしたはあめ", "empty", "明日は雨", policy).action,
            ZenzFeedbackAction::kNeutral);
  EXPECT_EQ(store.GetRankedCandidates("おねがいします", "empty", policy).size(),
            1);
  EXPECT_EQ(store.Decide("おねがいします", "empty", "お願いします", policy).action,
            ZenzFeedbackAction::kPrefer);

  // Changing settings immediately reactivates the same persisted observation.
  policy.minimum_key_length = 6;
  EXPECT_EQ(store.GetRankedCandidates("あしたはあめ", "empty", policy).size(), 1);
}

TEST(ZenzFeedbackStoreTest, ManualHardRejectOverridesMinimumKeyLength) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  store.RecordAccepted("はし", "empty", "橋");
  store.RecordRejected("はし", "empty", "橋", "hard_reject");

  ZenzFeedbackReusePolicy policy;
  policy.minimum_key_length_enabled = true;
  policy.minimum_key_length = 7;
  const auto decision = store.Decide("はし", "empty", "橋", policy);
  EXPECT_TRUE(decision.hard_rejected);
  EXPECT_EQ(decision.action, ZenzFeedbackAction::kReject);
  EXPECT_EQ(decision.reason, "feedback_hard_rejected");
  EXPECT_TRUE(store.GetRankedCandidates("はし", "empty", policy).empty());
  const auto entries = store.ListEntries(policy);
  ASSERT_EQ(entries.size(), 1);
  EXPECT_FALSE(entries[0].reuse_excluded);
}

TEST(ZenzFeedbackStoreTest, ThresholdCanBeDisabledOrChangedWithoutDataLoss) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());
  ZenzFeedbackStore store;
  store.RecordAccepted("はし", "empty", "橋");
  ZenzFeedbackReusePolicy policy;
  policy.minimum_key_length_enabled = true;
  policy.minimum_key_length = 7;
  EXPECT_TRUE(store.GetRankedCandidates("はし", "empty", policy).empty());
  policy.minimum_key_length = 2;
  EXPECT_EQ(store.GetRankedCandidates("はし", "empty", policy).size(), 1);
  policy.minimum_key_length = 7;
  policy.minimum_key_length_enabled = false;
  EXPECT_EQ(store.GetRankedCandidates("はし", "empty", policy).size(), 1);
}

#elif defined(MOZKEY_LINUX_SESSION_FEEDBACK)

TEST(ZenzFeedbackStoreTest, ProfileInspectionIsReadOnlyAndDoesNotGrantAccess) {
  ScopedUserProfileForZenzFeedbackStoreTest root;
  const auto directory = root.temp_file_path("ai-feedback");
  const auto pending = root.temp_file_path("ai-feedback/aggregates.new");
  const auto path = root.temp_file_path("ai-feedback/aggregates.tsv");
  ZenzFeedbackStore::Profile owner, other;
  ZenzFeedbackStore::Profile::Usage usage;
  ASSERT_TRUE(owner.Inspect(usage));
  EXPECT_EQ(usage.capacity, 128u);
  EXPECT_EQ(usage.used, 0u);
  EXPECT_FALSE(std::filesystem::exists(directory));
  {
    ZenzFeedbackStore store;
    ASSERT_TRUE(store.AttachProfile(owner));
    ASSERT_TRUE(store.RecordAccepted("はし", "", "橋"));
    ASSERT_TRUE(store.RecordManualBlock("はし", "", "橋"));
    ASSERT_TRUE(store.RecordAccepted("はし", "", "箸"));
    ASSERT_TRUE(owner.Inspect(usage));
    EXPECT_EQ(usage.used, 2u);
    EXPECT_EQ(usage.manual_blocks, 1u);
    EXPECT_FALSE(other.Inspect(usage));
    EXPECT_EQ(usage.used, 0u);
  }
  std::ofstream(pending) << "staged";
  std::filesystem::permissions(pending, std::filesystem::perms::owner_read |
                                       std::filesystem::perms::owner_write);
  ASSERT_TRUE(other.Inspect(usage));
  EXPECT_EQ(usage.used, 2u);
  EXPECT_EQ(usage.manual_blocks, 1u);
  EXPECT_TRUE(std::filesystem::exists(pending));
  ASSERT_TRUE(owner.Clear(true));
  ASSERT_TRUE(other.Inspect(usage));
  EXPECT_EQ(usage.used, 1u);
  EXPECT_EQ(usage.manual_blocks, 1u);
  std::ofstream(path) << "truncated";
  EXPECT_FALSE(owner.Inspect(usage));
  EXPECT_EQ(usage.capacity, 0u);
  EXPECT_FALSE(owner.Clear(true));
  ASSERT_TRUE(owner.Clear(false));
}

TEST(ZenzFeedbackStoreTest, ProfileRoundTripSharingWeightsRollbackAndErase) {
  ScopedUserProfileForZenzFeedbackStoreTest root;
  const auto path = root.temp_file_path("ai-feedback/aggregates.tsv");
  ZenzFeedbackStore::Profile owner, competitor;
  ASSERT_TRUE(owner.Clear(false));
  ASSERT_TRUE(owner.Clear(true));
  EXPECT_FALSE(std::filesystem::exists(root.temp_file_path("ai-feedback")));
  {
    ZenzFeedbackStore a, b, denied;
    ASSERT_TRUE(a.AttachProfile(owner));
    ASSERT_TRUE(b.AttachProfile(owner));
    EXPECT_FALSE(denied.AttachProfile(competitor));
    EXPECT_FALSE(competitor.Clear(false));
    EXPECT_FALSE(a.RecordAccepted("秘密", "sensitive_like", "禁止"));
    EXPECT_FALSE(std::filesystem::exists(path));
    ASSERT_TRUE(a.RecordAccepted("はし", "", "橋"));
    ASSERT_TRUE(b.RecordAccepted("はし", "", "橋"));
    b.RecordAcceptedRollback("はし", "", "橋", "undo");
    a.RecordRejected("はし", "", "橋", "predict_after_zenz");
    a.RecordRejected("はし", "", "橋", "space_revert_zenz_to_mozc");
    ASSERT_TRUE(a.RecordManualBlock("はし", "", "端"));
    EXPECT_TRUE(b.IsManuallyBlocked("はし", "", "端"));
    b.ClearSessionObservations();
    EXPECT_EQ(b.Decide("はし", "", "橋").accepted_count, 1);
    EXPECT_EQ(std::filesystem::status(path).permissions(),
              std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    EXPECT_FALSE(std::filesystem::exists(root.feedback_path()));
  }
  {
    ZenzFeedbackStore after;
    ASSERT_TRUE(after.AttachProfile(competitor));
    EXPECT_EQ(after.Decide("はし", "", "橋").accepted_count, 1);
    EXPECT_EQ(after.Decide("はし", "", "橋").rejected_count, 2);
    EXPECT_TRUE(after.IsManuallyBlocked("はし", "", "端"));
    ASSERT_TRUE(competitor.Clear(true));
    EXPECT_EQ(after.ListEntries().size(), 1u);
  }
  ZenzFeedbackStore restored;
  ASSERT_TRUE(restored.AttachProfile(owner));
  EXPECT_TRUE(restored.IsManuallyBlocked("はし", "", "端"));
  ASSERT_TRUE(owner.Clear(false));
  EXPECT_TRUE(restored.ListEntries().empty());
  EXPECT_FALSE(std::filesystem::exists(path));
}

TEST(ZenzFeedbackStoreTest, ProfileRefusesUnsafeFilesAndKeepsPreviousState) {
  ScopedUserProfileForZenzFeedbackStoreTest root;
  const auto path = root.temp_file_path("ai-feedback/aggregates.tsv");
  ZenzFeedbackStore::Profile owner;
  ZenzFeedbackStore store;
  ASSERT_TRUE(store.AttachProfile(owner));
  ASSERT_TRUE(store.RecordAccepted("はし", "", "橋"));
  const auto other = root.temp_file_path("not-feedback");
  std::filesystem::rename(path, other);
  std::filesystem::create_symlink(other, path);
  EXPECT_FALSE(store.RecordAccepted("はし", "", "箸"));
  EXPECT_EQ(store.ListEntries().size(), 1u);
  EXPECT_FALSE(owner.Clear(false));
  store.EnableSessionMemory(false);
  EXPECT_FALSE(store.AttachProfile(owner));
  std::filesystem::remove(path);
  std::filesystem::create_hard_link(other, path);
  EXPECT_FALSE(store.AttachProfile(owner));
  std::filesystem::remove(path);
  std::filesystem::copy_file(other, path);
  std::filesystem::permissions(path, std::filesystem::perms::group_read,
                               std::filesystem::perm_options::add);
  EXPECT_FALSE(store.AttachProfile(owner));
  std::filesystem::permissions(path, std::filesystem::perms::owner_read |
                                     std::filesystem::perms::owner_write);
  for (const auto& payload : {
           "", "MKF1\t1\na\tempty\tb\t1\t0\t0\t0", "MKF1\t2\na\tempty\tb\t1\t0\t0\t0\n",
           "MKF1\t1\na\tsensitive_like\tb\t1\t0\t0\t0\n",
           "MKF1\t1\na\tempty\tb\t1\t1\t1\t350\n",
           "MKF1\t1\na\tempty\tb\t999999999\t1\t1\t150\n"}) {
    std::ofstream(path) << payload;
    EXPECT_FALSE(store.AttachProfile(owner));
    EXPECT_FALSE(store.CanUseSessionMemory());
    EXPECT_FALSE(owner.Clear(true));
    EXPECT_TRUE(std::filesystem::exists(path));
  }
  EXPECT_TRUE(owner.Clear(false));
  EXPECT_TRUE(std::filesystem::exists(other));
}

TEST(ZenzFeedbackStoreTest, SessionMemoryRequiresConsentAndNeverTouchesFiles) {
  ScopedUserProfileForZenzFeedbackStoreTest profile;
  ASSERT_TRUE(profile.ok());
  const std::string path = profile.feedback_path();
  const std::string other = profile.temp_file_path("out.tsv");
  {
    std::ofstream existing(path);
    existing << "v2\taccepted\tはし\tempty\t箸\t\n";
    ASSERT_TRUE(existing);
  }
  ZenzFeedbackStore first;
  EXPECT_FALSE(first.CanUseSessionMemory());
  EXPECT_FALSE(first.RecordAccepted("はし", "empty", "橋"));
  EXPECT_FALSE(first.RecordManualBlock("はし", "empty", "端"));
  first.EnableSessionMemory(true);
  EXPECT_TRUE(first.ListEntries().empty());
  EXPECT_FALSE(first.HasSessionFeedbackForKey("はし"));
  EXPECT_FALSE(first.ImportFromFile(path, ZenzFeedbackImportMode::kReplace));
  ASSERT_TRUE(first.RecordAccepted("はし", "empty", "橋"));
  EXPECT_TRUE(first.HasSessionFeedbackForKey("はし"));
  EXPECT_FALSE(first.HasSessionFeedbackForKey("は"));
  EXPECT_FALSE(first.HasSessionFeedbackForKey("はしを"));
  ASSERT_TRUE(first.RecordManualBlock("はし", "empty", "端"));
  EXPECT_FALSE(first.ExportToFile(other));
  EXPECT_FALSE(std::filesystem::exists(other));
  ZenzFeedbackStore second;
  second.EnableSessionMemory(true);
  EXPECT_TRUE(second.ListEntries().empty());
  EXPECT_FALSE(second.IsManuallyBlocked("はし", "empty", "端"));
  first.EnableSessionMemory(true);
  EXPECT_EQ(first.ListEntries().size(), 2u);
  first.EnableSessionMemory(false);
  EXPECT_FALSE(first.HasSessionFeedbackForKey("はし"));
  EXPECT_TRUE(first.ListEntries().empty());
  first.EnableSessionMemory(true);
  EXPECT_TRUE(first.ListEntries().empty());
  EXPECT_TRUE(first.ClearAll());
  std::ifstream existing(path);
  std::string line;
  ASSERT_TRUE(std::getline(existing, line));
  EXPECT_EQ(line, "v2\taccepted\tはし\tempty\t箸\t");
  EXPECT_FALSE(std::getline(existing, line));
}

TEST(ZenzFeedbackStoreTest, SessionMemoryRejectsSensitiveAndMalformedRecords) {
  ZenzFeedbackStore store;
  store.EnableSessionMemory(true);
  EXPECT_FALSE(store.RecordAccepted("はし", "sensitive_like", "橋"));
  EXPECT_FALSE(store.RecordManualBlock("はし", "sensitive_like", "橋"));
  EXPECT_FALSE(store.RecordAccepted("はし", "raw context", "橋"));
  EXPECT_FALSE(store.RecordAccepted("はし", "empty", std::string(513, 'a')));
  EXPECT_FALSE(store.RecordAccepted(std::string("a\0b", 3), "empty", "橋"));
  EXPECT_FALSE(store.RecordAccepted("はし", "empty", "\xff"));
  EXPECT_FALSE(store.RecordAccepted("はし", "empty", "橋\n"));
  EXPECT_TRUE(store.ListEntries().empty());
}

TEST(ZenzFeedbackStoreTest, SelectiveEraseOnlyKeepsExplicitVetoes) {
  ZenzFeedbackStore store;
  store.ClearSessionObservations();
  EXPECT_FALSE(store.CanUseSessionMemory());
  store.EnableSessionMemory(true);
  ASSERT_TRUE(store.RecordAccepted("はし", "empty", "橋"));
  ASSERT_TRUE(store.RecordAccepted("はし", "empty", "端"));
  store.RecordRejected("はし", "empty", "端", "space_revert");
  store.RecordRejected("はし", "empty", "箸", "space_revert");
  ASSERT_TRUE(store.RecordManualBlock("はし", "empty", "端"));
  for (int pass = 0; pass < 2; ++pass) {
    store.ClearSessionObservations();
    ASSERT_EQ(store.ListEntries().size(), 1);
    const auto decision = store.Decide("はし", "empty", "端");
    EXPECT_TRUE(decision.hard_rejected);
    EXPECT_EQ(decision.accepted_count, 0);
    EXPECT_EQ(decision.rejected_count, 1);
  }
  ASSERT_TRUE(store.RecordAccepted("はし", "empty", "橋"));
  store.EnableSessionMemory(false);
  store.EnableSessionMemory(true);
  EXPECT_TRUE(store.ListEntries().empty());
}

TEST(ZenzFeedbackStoreTest, SessionMemoryRankingBlocksUndoAndExactDeletion) {
  ZenzFeedbackStore store;
  store.EnableSessionMemory(true);
  ASSERT_TRUE(store.RecordAccepted("はし", "japanese_only", "橋"));
  ASSERT_TRUE(store.RecordAccepted("はし", "empty", "箸"));
  ASSERT_TRUE(store.RecordAccepted("はし", "empty", "箸"));
  auto ranked = store.GetRankedCandidates("はし", "empty");
  ASSERT_EQ(ranked.size(), 2u);
  EXPECT_EQ(ranked.front().value, "箸");
  EXPECT_TRUE(store.GetRankedCandidates("はし", "sensitive_like").empty());
  store.RecordAcceptedRollback("はし", "empty", "箸", "undo");
  EXPECT_EQ(store.Decide("はし", "empty", "箸").accepted_count, 1);
  ZenzFeedbackReusePolicy policy;
  policy.auto_block_policy = {true, 2, 66};
  store.RecordRejected("はし", "empty", "箸", "space_revert_zenz_to_mozc");
  EXPECT_FALSE(store.Decide("はし", "empty", "箸", policy).auto_blocked);
  store.RecordRejected("はし", "empty", "箸", "space_revert_zenz_to_mozc");
  EXPECT_TRUE(store.Decide("はし", "empty", "箸", policy).auto_blocked);
  policy.minimum_key_length_enabled = true;
  policy.minimum_key_length = 3;
  EXPECT_FALSE(store.Decide("はし", "empty", "箸", policy).auto_blocked);
  EXPECT_TRUE(store.GetRankedCandidates("はし", "empty", policy).empty());
  ASSERT_TRUE(store.RecordManualBlock("はし", "empty", "箸"));
  ASSERT_TRUE(store.RecordManualBlock("はし", "empty", "箸"));
  EXPECT_TRUE(store.Decide("はし", "empty", "箸", policy).hard_rejected);
  EXPECT_EQ(store.Decide("はし", "empty", "箸").rejected_count, 3);
  ASSERT_TRUE(store.DeleteEntry("はし", "empty", "橋"));
  EXPECT_EQ(store.ListEntries().size(), 2u);
  ASSERT_TRUE(store.DeleteEntry("はし", "japanese_only", "橋"));
  EXPECT_EQ(store.ListEntries().size(), 1u);
  ASSERT_TRUE(store.ClearAll());
  EXPECT_TRUE(store.ListEntries().empty());
}

TEST(ZenzFeedbackStoreTest, SessionAdmissionReservesAnExactManualBlock) {
  ZenzFeedbackStore store;
  const auto full = [&](absl::string_view context, absl::string_view value) {
    return store.SessionBlockWouldOverflow("はし", context, value);
  };
  EXPECT_FALSE(full("empty", "橋"));
  store.EnableSessionMemory(true);
  ASSERT_TRUE(store.RecordAccepted("はし", "japanese_only", "橋"));
  ASSERT_TRUE(store.RecordManualBlock("はし", "empty", "端"));
  for (int i = 2; i < 127; ++i) {
    ASSERT_TRUE(store.RecordAccepted("はし", "empty", std::to_string(i)));
  }
  EXPECT_FALSE(full("empty", "橋"));
  ASSERT_TRUE(store.RecordAccepted("はし", "empty", "箸"));
  EXPECT_TRUE(full("empty", "橋"));  // Only a compatible class exists.
  EXPECT_TRUE(full("empty", "梯"));
  EXPECT_TRUE(store.SessionBlockWouldOverflow("べつ", "empty", "箸"));
  EXPECT_FALSE(full("japanese_only", "橋"));
  EXPECT_FALSE(full("", "箸"));
  EXPECT_TRUE(store.RecordManualBlock("はし", "empty", "箸"));
  EXPECT_TRUE(store.IsManuallyBlocked("はし", "empty", "端"));
  EXPECT_EQ(store.ListEntries().size(), 128);
  store.RecordAcceptedRollback("はし", "empty", "2", "undo");
  EXPECT_FALSE(full("empty", "橋"));
  ASSERT_TRUE(store.RecordManualBlock("はし", "empty", "橋"));
  EXPECT_TRUE(full("empty", "梯"));
  ASSERT_TRUE(store.ClearAll());
  EXPECT_FALSE(full("empty", "梯"));
}

TEST(ZenzFeedbackStoreTest, SessionMemoryCapsRemainReversible) {
  ZenzFeedbackStore store;
  store.EnableSessionMemory(true);
  ASSERT_TRUE(store.RecordManualBlock("はし", "empty", "端"));
  for (int i = 1; i < 128; ++i) {
    ASSERT_TRUE(store.RecordAccepted("はし", "empty", std::to_string(i)));
  }
  EXPECT_FALSE(store.RecordAccepted("はし", "empty", "橋"));
  EXPECT_TRUE(store.IsManuallyBlocked("はし", "empty", "端"));
  store.RecordAcceptedRollback("はし", "empty", "1", "undo");
  for (int i = 0; i < 4096; ++i) {
    ASSERT_TRUE(store.RecordAccepted("はし", "empty", "橋"));
  }
  EXPECT_FALSE(store.RecordAccepted("はし", "empty", "橋"));
  store.RecordAcceptedRollback("はし", "empty", "橋", "undo");
  EXPECT_EQ(store.Decide("はし", "empty", "橋").accepted_count, 4095);
  ASSERT_TRUE(store.RecordAccepted("はし", "empty", "橋"));
  EXPECT_FALSE(store.SessionBlockWouldOverflow("はし", "empty", "橋"));
  ASSERT_TRUE(store.RecordManualBlock("はし", "empty", "橋"));
  EXPECT_TRUE(store.IsManuallyBlocked("はし", "empty", "橋"));
}

#else  // defined(_WIN32) || defined(__APPLE__)

TEST(ZenzFeedbackStoreTest, SkippedOnUnsupportedPlatform) {
  GTEST_SKIP()
      << "ZenzFeedbackStore persistence is supported on Windows and macOS.";
}

#endif  // defined(_WIN32) || defined(__APPLE__)

}  // namespace
}  // namespace session
}  // namespace mozc
