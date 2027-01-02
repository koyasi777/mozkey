// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

// CandidateList and Candidate classes to be used with Session class.

#ifndef MOZC_ENGINE_CANDIDATE_LIST_H_
#define MOZC_ENGINE_CANDIDATE_LIST_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/log/check.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"

namespace mozc {
namespace engine {

class CandidateList;  // This is fully declared at the bottom.

// Attribute is added to candidates for annotating additional
// information to the candidates.  This is used for toggling ASCII
// transliterations at this moment.  Multiple attributes can be used
// to one candidates.
enum Attribute {
  NO_ATTRIBUTES = 0,
  HALF_WIDTH = 1,
  FULL_WIDTH = 2,
  ASCII = 4,
  HIRAGANA = 8,
  KATAKANA = 16,
  UPPER = 32,
  LOWER = 64,
  CAPITALIZED = 128,
  ASIS = 256,
};

using Attributes = uint32_t;

class Candidate final {
 public:
  void Clear();

  bool HasSubcandidateList() const { return subcandidate_list_ != nullptr; }

  int id() const { return id_; }
  void set_id(int id) { id_ = id; }

  Attributes attributes() const { return attributes_; }
  void add_attributes(Attributes attributes) { attributes_ |= attributes; }
  void set_attributes(Attributes attributes) { attributes_ = attributes; }
  bool has_attributes(Attributes attributes) const {
    return (attributes_ & attributes) == attributes;
  }

  const CandidateList& subcandidate_list() const {
    DCHECK(subcandidate_list_);
    return *subcandidate_list_;
  }
  CandidateList* mutable_subcandidate_list() {
    if (!subcandidate_list_) {
      subcandidate_list_ = std::make_unique<CandidateList>();
    }
    return subcandidate_list_.get();
  }

 private:
  int id_ = 0;
  Attributes attributes_ = NO_ATTRIBUTES;
  std::unique_ptr<CandidateList> subcandidate_list_;
};

class CandidateList final {
 public:
  explicit CandidateList(bool rotate = false)
      : page_size_(kDefaultPageSize),
        focused_index_(0),
        next_available_id_(0),
        rotate_(rotate),
        focused_(false) {}

  // Minimum copy operator.
  // TODO(all): Support full copy operation of CandidateList as EngineConverter
  // is currently copyable. Since the CandidateList contractor is
  // initialized with `rotate`, `rotate_` is copied in the copy operator.
  CandidateList& operator=(const CandidateList& candidate_list) {
    rotate_ = candidate_list.rotate_;
    return *this;
  }

  void Clear();

  const Candidate& GetDeepestFocusedCandidate() const;
  void AddCandidate(int id, absl::string_view value) {
    AddCandidateWithAttributes(id, value, NO_ATTRIBUTES);
  }
  void AddCandidateWithAttributes(int id, absl::string_view value,
                                  Attributes attributes);
  CandidateList* AddSubCandidateList();

  void set_name(std::string name) { name_ = std::move(name); }
  absl::string_view name() const { return name_; }

  void set_page_size(size_t page_size);
  size_t page_size() const { return page_size_; }
  void SetScrolling(bool fixed_pages, size_t scroll_margin);
  bool fixed_pages() const { return fixed_pages_; }

  // Accessors
  size_t size() const { return candidates_.size(); }
  size_t last_index() const { return size() - 1; }
  const Candidate& candidate(size_t index) const { return candidates_[index]; }
  const Candidate& focused_candidate() const {
    return candidate(focused_index_);
  }
  int focused_id() const;
  size_t focused_index() const { return focused_index_; }
  int next_available_id() const;
  // Returns a pair of the page index as [begin, end).
  std::pair<size_t, size_t> GetPageRange(size_t index) const {
    const size_t begin = index - (index % page_size_);
    return {begin, std::min(size(), begin + page_size_)};
  }

  // The last fixed page may be short. Continuous scrolling keeps the
  // viewport full whenever enough candidates exist.
  std::pair<size_t, size_t> GetVisibleRange() const {
    const size_t count = std::min(size() - first_visible_index_, page_size_);
    return {first_visible_index_, first_visible_index_ + count};
  }
  absl::Span<const Candidate> visible_candidates() const {
    const auto [begin, end] = GetVisibleRange();
    if (begin == end) {
      return {};
    }
    return absl::MakeSpan(candidates_.data() + begin, end - begin);
  }
  // Restore a focused candidate's relative row after rebuilding a list.
  void SetFocusedVisibleRow(size_t row);
  // Clone() rebuilds candidates and restores their focused ID first.
  void RestoreFocusedViewportFrom(const CandidateList& source);

  bool focused() const { return focused_; }
  void set_focused(bool focused) { focused_ = focused; }
  bool rotate() const { return rotate_; }
  void set_rotate(bool rotate) { rotate_ = rotate; }

  // Returns the page at index as a Span.
  absl::Span<const Candidate> page(size_t index) const {
    const auto [begin, end] = GetPageRange(index);
    return absl::MakeSpan(candidates_.data() + begin, end - begin);
  }
  absl::Span<const Candidate> focused_page() const {
    return page(focused_index_);
  }

  // Operations
  void MoveFirst() { SetFocusedIndex(0); }
  void MoveLast() { SetFocusedIndex(size() == 0 ? 0 : last_index()); }
  bool MoveNext();
  bool MovePrev();
  bool MoveNextPage();
  bool MovePrevPage();
  bool MoveNextAttributes(Attributes attributes);
  bool MoveToAttributes(Attributes attributes);
  bool MoveToId(int id);
  // Move to an index within the logical page (legacy page API).
  bool MoveToPageIndex(size_t index);
  // Move to a row in the exact range used for the displayed shortcuts.
  bool MoveToVisibleIndex(size_t index);
  // Resolve shortcuts using the same viewport used to render the child.
  bool MoveToChildVisibleIndex(size_t index);
  // Select a row in the fixed page of the depth-first flattened list, as
  // exposed by FillAllCandidateWords to application-owned candidate UIs.
  bool MoveToFlattenedPageIndex(size_t index, size_t page_size);

 private:
  CandidateList* mutable_focused_subcandidate_list();
  enum class Movement { kDirect, kNext, kPrev };
  void SetFocusedIndex(size_t index, Movement movement = Movement::kDirect);
  void EnsureFocusVisible(Movement movement = Movement::kDirect);
  bool MoveToRangeIndex(size_t index, std::pair<size_t, size_t> range);
  size_t FlattenedSize() const;
  bool GetFlattenedFocusedIndex(size_t* index) const;
  bool MoveToFlattenedIndex(size_t* index);

  static bool IsFirst(size_t index) { return index == 0; }
  bool IsLast(size_t index) const { return index == size() - 1; }
  bool IsFirstPage(size_t index) const { return index < page_size_; }
  bool IsLastPage(size_t index) const {
    auto [begin, end] = GetPageRange(index);
    return end == size();
  }

  static constexpr size_t kDefaultPageSize = 9;

  size_t page_size_;
  size_t focused_index_;
  size_t first_visible_index_ = 0;
  bool fixed_pages_ = false;
  size_t scroll_margin_ = 1;
  std::string name_;
  std::vector<Candidate> candidates_;

  // Map marking added candidate values.  The keys are fingerprints of
  // the candidate values, the values of the map are candidate ids.
  absl::flat_hash_map<size_t, int> added_candidates_;

  // Id-to-id map.  The key and value ids have the same candidate
  // value.  (ex. {id:0, value:"kanji"} and {id:-5, value:"kanji"}).
  // The key ids are not directly stored in candidates, so accessing
  // these ids, they should be converted with this map.
  absl::flat_hash_map<int, int> alternative_ids_;

  int next_available_id_;
  bool rotate_;
  bool focused_;
};

}  // namespace engine
}  // namespace mozc

#endif  // MOZC_ENGINE_CANDIDATE_LIST_H_
