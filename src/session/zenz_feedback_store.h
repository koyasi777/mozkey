#ifndef MOZC_SESSION_ZENZ_FEEDBACK_STORE_H_
#define MOZC_SESSION_ZENZ_FEEDBACK_STORE_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"

#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
#define MOZKEY_LINUX_SESSION_FEEDBACK
#endif

namespace mozc {
namespace session {

enum class ZenzFeedbackAction {
  kNeutral = 0,
  kPrefer = 1,
  kReject = 2,
};

enum class ZenzFeedbackImportMode {
  kAppend = 0,
  kReplace = 1,
};

struct ZenzFeedbackAutoBlockPolicy {
  bool enabled = false;
  int minimum_reject_count = 0;
  int minimum_reject_percentage = 0;
};

// Use policy for interpreting recorded feedback; no data is discarded.
// Compatibility overloads that take AutoBlockPolicy bypass the new
// key-length filter so existing internal call sites remain unchanged.
struct ZenzFeedbackReusePolicy {
  ZenzFeedbackAutoBlockPolicy auto_block_policy;
  bool minimum_key_length_enabled = false;
  uint32_t minimum_key_length = 7;
};

struct ZenzFeedbackDecision {
  ZenzFeedbackAction action = ZenzFeedbackAction::kNeutral;
  std::string reason = "feedback_neutral";
  int accepted_count = 0;
  int rejected_count = 0;
  int positive_score = 0;
  int negative_score = 0;
  int total_score = 0;
  int auto_block_reject_count = 0;
  bool hard_rejected = false;
  bool auto_blocked = false;
};

struct ZenzFeedbackCandidate {
  std::string value;
  int accepted_count = 0;
  int rejected_count = 0;
  int positive_score = 0;
  int negative_score = 0;
  int total_score = 0;
  int auto_block_reject_count = 0;
  bool hard_rejected = false;
  bool auto_blocked = false;
  std::string reason = "feedback_neutral";
};

struct ZenzFeedbackEntry {
  std::string key;
  std::string context_class;
  std::string value;
  int accepted_count = 0;
  int rejected_count = 0;
  int auto_block_reject_count = 0;
  int auto_block_reject_percentage = 0;
  bool hard_rejected = false;
  bool auto_blocked = false;
  bool reuse_excluded = false;  // automatic feedback only; manual block wins
  std::string reason = "feedback_neutral";
};

// Local feedback for Zenz live correction. Only Windows and macOS persist
// records. Linux instances are empty until their owning Session grants access.
//
// Scope is intentionally full-sequence only:
//   key   = the complete reading submitted to Zenz
//   value = the complete validated Zenz correction observed for that request
//
// This store does not own segment-local or lexical-unit learning.  If an
// accepted full-sequence correction is later decomposed into safe local units,
// those units belong to Mozc history/user-segment learning, not to this TSV.
// The context dimension is also a coarse, non-reversible class.  Raw left
// context must never be persisted here.
class ZenzFeedbackStore {
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  struct SessionMemory;
#endif
 public:
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  ZenzFeedbackStore();
  ~ZenzFeedbackStore();
  ZenzFeedbackStore(const ZenzFeedbackStore&) = delete;
  ZenzFeedbackStore& operator=(const ZenzFeedbackStore&) = delete;

  // Each SessionHandler has a distinct lease. No process-global cache.
  // The last public session releases its loaded records and directory lock.
  class Profile {
   public:
    struct Usage {
      uint32_t used;
      uint32_t capacity;
      uint32_t manual_blocks;
    };
    bool Inspect(Usage& usage) const;
    bool Clear(bool keep_manual_blocks);
   private:
    friend class ZenzFeedbackStore;
    std::weak_ptr<SessionMemory> active_;
  };
  bool AttachProfile(Profile& profile);
  bool UsingProfile() const;

  // The temporary scope is always private to one field and never persisted.
  // This store is confined to its owning Session's command thread.
  void EnableSessionMemory(bool enabled);
  // Only an explicit management action can retain manual blocks.
  void ClearSessionObservations();
  // Check before queuing a comparison as well as before storing it.
  bool CanUseSessionMemory(absl::string_view context_class = {}) const;
  // Capacity check only. A disabled store imposes no limit and this
  // predicate never grants permission to learn or apply a correction.
  bool SessionBlockWouldOverflow(absl::string_view key,
                                 absl::string_view context_class,
                                 absl::string_view value) const;
  // Avoid assembling context for readings that have no observations.
  bool HasSessionFeedbackForKey(absl::string_view key) const;
#endif
  ZenzFeedbackDecision Decide(absl::string_view key,
                              absl::string_view context_class,
                              absl::string_view value) const;

  ZenzFeedbackDecision Decide(
      absl::string_view key,
      absl::string_view context_class,
      absl::string_view value,
      const ZenzFeedbackAutoBlockPolicy& auto_block_policy) const;
  ZenzFeedbackDecision Decide(
      absl::string_view key, absl::string_view context_class,
      absl::string_view value,
      const ZenzFeedbackReusePolicy& reuse_policy) const;

  // Explicit hard rejects are user-managed exclusions, not automatic feedback
  // ranking. They apply even when automatic reuse is disabled and are exempt
  // from the minimum-reading-length filter. Incognito/privacy must be checked
  // by the caller before consulting this persistent store.
  bool IsManuallyBlocked(absl::string_view key,
                         absl::string_view context_class,
                         absl::string_view value) const;

  // Returns feedback-scored values for the given key/context_class.
  //
  // Compatible non-sensitive context classes are aggregated, as in Decide().
  // Sensitive-like feedback is not promoted across context classes.
  //
  // The returned candidates are not a hard accepted/rejected binary list.
  // Accepted feedback contributes positive score. Ordinary rejected feedback
  // contributes a reason-dependent negative score and should be interpreted as
  // a ranking signal, not as a command to suppress the candidate. Candidates
  // with only negative observations are not returned because they provide no
  // evidence that the value should be inserted into the normal conversion
  // candidate list.
  //
  // The result is sorted by stronger total feedback score first.
  std::vector<ZenzFeedbackCandidate> GetRankedCandidates(
      absl::string_view key,
      absl::string_view context_class) const;

  std::vector<ZenzFeedbackCandidate> GetRankedCandidates(
      absl::string_view key,
      absl::string_view context_class,
      const ZenzFeedbackAutoBlockPolicy& auto_block_policy) const;
  std::vector<ZenzFeedbackCandidate> GetRankedCandidates(
      absl::string_view key, absl::string_view context_class,
      const ZenzFeedbackReusePolicy& reuse_policy) const;

  // Compatibility wrapper for older call sites.  Prefer GetRankedCandidates()
  // for new code so rejected feedback can be used as a cost/ranking signal.
  std::vector<ZenzFeedbackCandidate> GetAcceptedCandidates(
      absl::string_view key,
      absl::string_view context_class) const;

  std::vector<ZenzFeedbackCandidate> GetAcceptedCandidates(
      absl::string_view key,
      absl::string_view context_class,
      const ZenzFeedbackAutoBlockPolicy& auto_block_policy) const;
  std::vector<ZenzFeedbackCandidate> GetAcceptedCandidates(
      absl::string_view key, absl::string_view context_class,
      const ZenzFeedbackReusePolicy& reuse_policy) const;

  // Returns exact persisted feedback entries aggregated by
  // key/context_class/value.  Unlike ranked candidate lookup, this method does
  // not merge compatible context classes.  It is intended for management UI.
  std::vector<ZenzFeedbackEntry> ListEntries() const;

  std::vector<ZenzFeedbackEntry> ListEntries(
      const ZenzFeedbackAutoBlockPolicy& auto_block_policy) const;
  std::vector<ZenzFeedbackEntry> ListEntries(
      const ZenzFeedbackReusePolicy& reuse_policy) const;

  // Exports the raw feedback history as normalized v2 UTF-8 TSV.
  [[nodiscard]]
  bool ExportToFile(const std::wstring& path) const;
  [[nodiscard]]
  bool ExportToFile(absl::string_view path) const;

  // Imports normalized v2 UTF-8 TSV.  Legacy v1 rows are accepted and converted
  // to the non-reversible "legacy" context class.
  [[nodiscard]]
  bool ImportFromFile(const std::wstring& path,
                      ZenzFeedbackImportMode mode);
  [[nodiscard]]
  bool ImportFromFile(absl::string_view path,
                      ZenzFeedbackImportMode mode);

  // Deletes all raw records matching exactly key/context_class/value.
  [[nodiscard]]
  bool DeleteEntry(absl::string_view key,
                   absl::string_view context_class,
                   absl::string_view value);

  // Removes all persisted zenz feedback data.
  [[nodiscard]]
  bool ClearAll();

  // Records one accepted full-sequence Zenz correction.
  // Returns true only when the observation was successfully stored.
  // The caller may compensate this acceptance on Undo only after true.
  bool RecordAccepted(absl::string_view key,
                      absl::string_view context_class,
                      absl::string_view value);

  // Compensates one previously recorded accepted observation for the same
  // full-sequence entry. This is an undo marker, not rejected feedback: it must
  // not contribute negative score or auto-block evidence.
  void RecordAcceptedRollback(absl::string_view key,
                              absl::string_view context_class,
                              absl::string_view value,
                              absl::string_view reason);

  // Records one rejected full-sequence Zenz correction.  Ordinary rejects are
  // later interpreted as ranking signals; they are not segment-local negatives.
  void RecordRejected(absl::string_view key,
                      absl::string_view context_class,
                      absl::string_view value,
                      absl::string_view reason);

  // User-managed hard block. Unlike statistical rejection, the caller
  // must be able to observe persistence failure. Idempotent.
  // The caller is responsible for enforcing privacy restrictions.
  [[nodiscard]] bool RecordManualBlock(absl::string_view key,
                                       absl::string_view context_class,
                                       absl::string_view value);

 private:
  decltype(auto) LoadCounts() const;
  bool AppendRecord(absl::string_view action, absl::string_view key,
                    absl::string_view context_class, absl::string_view value,
                    absl::string_view reason);
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  std::shared_ptr<SessionMemory> memory_;
#endif
};

}  // namespace session
}  // namespace mozc

#endif  // MOZC_SESSION_ZENZ_FEEDBACK_STORE_H_
