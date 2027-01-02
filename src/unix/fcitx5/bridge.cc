// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "unix/fcitx5/bridge.h"

#include <fcitx-utils/capabilityflags.h>
#include <fcitx-utils/key.h>
#include <fcitx-utils/textformatflags.h>
#include <fcitx/candidatelist.h>
#include <fcitx/inputpanel.h>
#include <fcitx/text.h>
#include <fcitx/userinterface.h>
#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <ctime>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/const.h"
#include "base/strings/unicode.h"
#include "config/linux_kana_layout.h"
#include "config/linux_preedit.h"
#include "protocol/candidate_window.pb.h"
#include "unix/common/output_util.h"
#include "unix/fcitx5/menu.h"
#include "unix/fcitx5/surrounding_access.h"
#include "unix/ibus/candidate_menu.h"

namespace mozc::fcitx5 {
namespace {
using Flag = fcitx::CapabilityFlag;
using Cmd = commands::SessionCommand;
using Window = commands::CandidateWindow;

using unix_frontend::ReadingView;
using unix_frontend::SenseIndex;

bool Has(const fcitx::InputContext& ic, Flag flag) {
  return ic.capabilityFlags().test(flag);
}

// Two panel owners can display the same glyphs with different formatting.
// A delayed dismissal must not erase a replacement by another component.
bool SamePanelText(const fcitx::Text& expected, const fcitx::Text& current) {
  if (expected.size() != current.size() ||
      expected.cursor() != current.cursor()) {
    return false;
  }
  for (size_t i = 0; i < expected.size(); ++i) {
    if (expected.formatAt(i) != current.formatAt(i) ||
        expected.stringAt(i) != current.stringAt(i)) {
      return false;
    }
  }
  return true;
}

void Refresh(fcitx::InputContext& ic, bool mode_changed, bool update_client) {
  auto ref = ic.watch();
  if (update_client) ic.updatePreedit();
  if (ref.isValid()) {
    ic.updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
  }
  // The status area reads the current context. No cached mode or candidate
  // from a preceding synchronous UI update is sent to the application.
  if (mode_changed && ref.isValid() && ic.hasFocus()) {
    ic.updateUserInterface(fcitx::UserInterfaceComponent::StatusArea);
  }
}

// IDs are server values (including negative transliteration IDs), not offsets
// in the visible page. The UI can outlive its input context or this page.
class Word final : public fcitx::CandidateWord {
 public:
  Word(const commands::Output& output, const Window::Candidate& item,
       std::weak_ptr<Bridge> owner, uint64_t generation, fcitx::InputContext& ic)
      : owner_(std::move(owner)), generation_(generation), ref_(ic.watch()) {
    const auto& a = item.annotation();
    setText(fcitx::Text(
        unix_frontend::CandidateText(output, item, UseJapaneseMenu())));
    if (a.has_description()) setComment(fcitx::Text(a.description()));
    if (item.has_id()) id_ = item.id();
    setPlaceHolder(!id_.has_value());
  }
  void select(fcitx::InputContext* ic) const override {
    auto owner = owner_.lock();
    if (!owner || !id_ || !ic || ic != ref_.get()) return;
    // select() has no mouse-down identity. A frontend may have resolved
    // a delayed row index against a new list. Leave it as selection only.
    Cmd cmd;
    cmd.set_type(Cmd::SELECT_CANDIDATE);
    cmd.set_id(*id_);
    owner->ChooseCandidate(generation_, cmd);
  }

 private:
  std::weak_ptr<Bridge> owner_;
  uint64_t generation_;
  fcitx::TrackableObjectReference<fcitx::InputContext> ref_;
  std::optional<int32_t> id_;
};

}  // namespace

// Keep only menu entries authorized by this server snapshot. An action
// may arrive long after a new list was shown or the focus moved.
class Bridge::Actions final : public fcitx::ActionableCandidateList {
 public:
  Actions(std::weak_ptr<Bridge> owner, uint64_t generation)
      : owner_(std::move(owner)), generation_(generation) {}

  void Add(const fcitx::CandidateWord& word, const Window& window,
           const Window::Candidate& item, uint64_t suggestion_page) {
    auto commands = unix_frontend::CandidateActions(window, item);
    if (suggestion_page && item.has_id() && !item.value().empty()) {
      // Unlike select(), an explicit action carries a unique native handle
      // bound to this word. Only send the server's own page and candidate ID.
      auto& cmd = commands.emplace_back();
      cmd.set_type(Cmd::SUBMIT_CANDIDATE);
      cmd.set_id(item.id());
      cmd.set_candidate_page_generation(suggestion_page);
    }
    for (auto& cmd : commands) {
      const char* label;
      switch (cmd.type()) {
        case Cmd::SUBMIT_CANDIDATE:
          label = kSubmitSuggestion.Get();
          break;
        case Cmd::PIN_CANDIDATE:
          label = kPin.Get();
          break;
        case Cmd::UNPIN_CANDIDATE:
          label = kUnpin.Get();
          break;
        case Cmd::DELETE_CANDIDATE_FROM_HISTORY:
          label = kDeleteFromHistory.Get();
          break;
        case Cmd::SUPPRESS_CANDIDATE:
          label = kHideCandidate.Get();
          break;
        default:
          continue;
      }
      const int id = ReserveActionIds(1);
      if (id) entries_.push_back({&word, id, label, std::move(cmd)});
    }
  }
  void AddDetails(const fcitx::CandidateWord& word) {
    const auto owner = owner_.lock();
    if (!owner || !owner->active_page_) return;
    const SenseIndex index(owner->active_page_->usage);
    // Reserve a distinct range per candidate list. Querying the same view
    // again must give the same IDs without allocating during a menu callback.
    const int64_t dictionary =
        kFirstPage + int64_t{index.first} * kPageStride +
        int64_t{index.last + 1 - index.first} * kIndexStride;
    const int64_t readings = owner->active_page_->reading.size();
    const int64_t ids = dictionary + readings * kReadingStride;
    if (ids > std::numeric_limits<int>::max()) return;
    detail_base_ = ReserveActionIds(static_cast<int>(ids));
    if (detail_base_) {
      reading_base_ = detail_base_ + static_cast<int>(dictionary);
      detail_word_ = &word;
    }
  }

  // The tray cannot bind a delayed ID to a candidate generation. Resolve
  // only the focused word of this exact panel in the original input context.
  static bool HandleKey(Bridge& owner, fcitx::InputContext& ic, uint32_t sym) {
    if (!owner.CanOfferActions(ic)) {
      return false;
    }
    auto& active = *owner.active_page_;
    if (sym != IBUS_KEY_Menu && !active.overlay) {
      return false;
    }
    if (!owner.CheckCandidateTarget()) return false;
    auto list = active.list.lock();
    auto& panel = ic.inputPanel();
    auto* actions = list ? dynamic_cast<Actions*>(list->toActionable()) : nullptr;
    if (!actions || actions->Owner().get() != &owner ||
        list->cursorIndex() < 0 || list->cursorIndex() >= list->size()) {
      return false;
    }
    const auto& word = list->candidate(list->cursorIndex());
    const SenseIndex index(active.usage);
    if (auto page = index.Destination(sym, active.detail_index,
                                      static_cast<int>(active.reading.size()))) {
      if (*page != active.detail_index) ShowDetail(owner, *page);
      return true;
    }
    unix_frontend::CandidateMenu<int> menu;
    // Only the issuing list knows which command a native handle represents.
    // Do not infer the command from a translated label or a numeric range.
    for (const auto& item : actions->entries_) {
      if (item.word == &word) {
        menu.AddCommand(item.command.type(), item.id, item.label);
      }
    }
    for (const auto& item : actions->DetailChoices(word, active)) {
      if (index.Contains(item.page)) {
        menu.senses.emplace(item.id, item.label);
      } else if (item.page == unix_frontend::kReadingView) {
        menu.reading.emplace(item.id, item.label);
      } else if (item.page == 0) {
        menu.usage.emplace(item.id, active.usage.headings.empty()
                                        ? item.label
                                        : kOpenNumberedUsage.Get());
      }
    }
    if (active.overlay && active.detail_index == unix_frontend::kPreviewView) {
      if (const auto* item = menu.Match(sym)) {
        // Retain the list across the call. It may replace this page.
        actions->triggerAction(word, item->handle);
        return true;
      }
      active.overlay.reset();
      panel.setAuxDown(active.footer);
      ic.updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
      return sym == IBUS_KEY_Menu || sym == IBUS_KEY_Escape;
    }
    if (sym != IBUS_KEY_Menu) return false;
    auto prompt = menu.Prompt();
    if (prompt.empty()) return false;
    panel.setAuxDown(active.overlay.emplace(std::move(prompt)));
    ic.updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
    return true;
  }

  bool hasAction(const fcitx::CandidateWord& word) const override {
    if (!Owner()) return false;
    if (&word == detail_word_) return true;
    return std::any_of(entries_.begin(), entries_.end(),
                       [&](const Entry& entry) { return entry.word == &word; });
  }
  std::vector<fcitx::CandidateAction> candidateActions(
      const fcitx::CandidateWord& word) const override {
    auto owner = Owner();
    if (!owner) return {};
    std::vector<fcitx::CandidateAction> result;
    for (const auto& entry : entries_) {
      if (entry.word != &word) continue;
      auto& action = result.emplace_back();
      action.setId(entry.id);
      action.setText(entry.label);
    }
    for (const auto& choice : DetailChoices(word, *owner->active_page_)) {
      auto& action = result.emplace_back();
      action.setId(choice.id);
      action.setText(choice.label);
    }
    return result;
  }
  void triggerAction(const fcitx::CandidateWord& word, int id) override {
    auto owner = Owner();
    if (!owner) return;
    for (const auto& entry : entries_) {
      if (entry.word != &word || id != entry.id) continue;
      const Cmd command = entry.command;
      owner->ChooseCandidate(generation_, command);
      return;
    }
    for (const auto& choice : DetailChoices(word, *owner->active_page_)) {
      if (choice.id == id) return ShowDetail(*owner, choice.page);
    }
  }

 private:
  // SDK objects may outlive a page. Revocation withdraws the menu as well
  // as rejecting requests already issued from a previous menu.
  std::shared_ptr<Bridge> Owner() const {
    auto owner = owner_.lock();
    if (!owner || generation_ != owner->generation_) return {};
    auto* ic = owner->Current();
    if (!ic) {
      // Like a row selection, a native callback may observe a privacy
      // transition before the reset event. Never revive that list.
      owner->active_page_.reset();
      return {};
    }
    if (!owner->CanOfferActions(*ic)) return {};
    auto list = owner->active_page_->list.lock();
    // Both keyboard and native actions belong to the displayed page.
    // A host can replace the auxiliary line while retaining the same list.
    auto& active = *owner->active_page_;
    if (!list || list->toActionable() != this ||
        ic->inputPanel().candidateList() != list ||
        !active.OwnsAux(ic->inputPanel().auxDown())) {
      active.actions_retired = true;
      return {};
    }
    return owner;
  }

  // A panel can return an old integer handle with the current list and
  // word, even after the converter reuses a candidate ID. Keep native
  // handles unique across words, lists and input contexts in this process.
  // Exhaustion withdraws the operation instead of recycling an earlier ID.
  static int ReserveActionIds(int count) {
    static std::atomic<int> next{0x10000};
    static_assert(Cmd::CommandType_MAX < 0x10000);
    int id = next.load(std::memory_order_relaxed);
    while (id <= std::numeric_limits<int>::max() - count) {
      if (next.compare_exchange_weak(id, id + count, std::memory_order_relaxed)) {
        return id;
      }
    }
    return 0;
  }
  static constexpr int kShowReading = 0;
  static constexpr int kOpen = 1;
  static constexpr int kOpenIndex = 2;
  static constexpr int kFirstPage = 3;
  static constexpr int kReadingStride = 5;
  static constexpr int kPageStride = 7;
  static constexpr int kIndexStride = SenseIndex::kRows + 5;
  struct DetailChoice {
    int id;
    std::string label;
    int page;
  };

  // The same four action slots are reserved on each view. Home and End
  // add a destination only when the adjacent page would not reach it.
  static std::vector<DetailChoice> Navigation(
      int base, int page, int first, int last, MenuText prev, MenuText next,
      MenuText home, MenuText end, bool reading = false) {
    std::vector<DetailChoice> result;
    const auto add = [&](int slot, MenuText label, int destination) {
      result.push_back({base + slot, label.Get(),
                        reading ? ReadingView(destination) : destination});
    };
    if (page > first) add(0, prev, page - 1);
    if (page < last) add(1, next, page + 1);
    if (page > first + 1) add(2, home, first);
    if (page + 1 < last) add(3, end, last);
    return result;
  }

  // Local action IDs describe the page on which they were offered. Never
  // translate one to a SessionCommand, or replay Next on a later page.
  std::vector<DetailChoice> DetailChoices(const fcitx::CandidateWord& word,
                                        const ActivePage& active) const {
    if (&word != detail_word_) return {};
    const int page = active.detail_index;
    if (page <= unix_frontend::kReadingView) {
      const int offset = unix_frontend::kReadingView - page;
      const int base = reading_base_ + offset * kReadingStride;
      const int last = static_cast<int>(active.reading.size()) - 1;
      auto result = Navigation(base, offset, 0, last, kPrevReading,
                               kNextReading, kFirstReading, kLastReading,
                               /*reading=*/true);
      result.push_back(
          {base + 4, kCloseReading.Get(), unix_frontend::kPreviewView});
      return result;
    }
    const SenseIndex index(active.usage);
    if (page == unix_frontend::kPreviewView) {
      std::vector<DetailChoice> choices;
      if (!active.usage.text.empty()) {
        choices.push_back({detail_base_ + kOpen, kOpenUsage.Get(), 0});
      }
      if (index.count) {
        choices.push_back({detail_base_ + kOpenIndex, kOpenSenseIndex.Get(),
                           index.first});
      }
      if (!active.reading.empty()) {
        choices.push_back({detail_base_ + kShowReading, kOpenReading.Get(),
                           unix_frontend::kReadingView});
      }
      return choices;
    }
    if (index.Contains(page)) {
      const int base = detail_base_ + kFirstPage + index.first * kPageStride +
                       (page - index.first) * kIndexStride;
      auto result = Navigation(base, page, index.first, index.last, kPrevSenses,
                               kNextSenses, kFirstSenses, kLastSenses);
      // Shell-owned labels must not retain user dictionary text.
      for (int i = index.Begin(page); i < index.End(page); ++i) {
        result.push_back({base + 5 + i - index.Begin(page),
                          std::string(kSense.Get()) + " " + std::to_string(i + 1),
                          active.usage.headings[i]});
      }
      result.push_back({base + 4, kCloseSenseIndex.Get(),
                        unix_frontend::kPreviewView});
      return result;
    }
    const int last = index.first - 1;
    const int base = detail_base_ + kFirstPage + page * kPageStride;
    auto result = Navigation(base, page, 0, last, kPrevUsage, kNextUsage,
                             kFirstUsage, kLastUsage);
    const auto headings =
        unix_frontend::AdjacentHeadings(page, active.usage.headings);
    if (headings.previous) {
      result.push_back({base + 4, kPrevSense.Get(), *headings.previous});
    }
    if (headings.next) {
      result.push_back({base + 5, kNextSense.Get(), *headings.next});
    }
    result.push_back({base + 6, kCloseUsage.Get(), -1});
    return result;
  }

  static void ShowDetail(Bridge& owner, int page) {
    if (!owner.CheckCandidateTarget()) return;
    // Keep this list alive across a synchronous panel update. Do not touch
    // the converter, preedit, reading, cursor or delayed-command timer.
    auto* ic = owner.Current();
    if (!ic) return;
    auto& panel = ic->inputPanel();
    const auto list = panel.candidateList();
    auto& active = *owner.active_page_;
    active.detail_index = page;
    if (page == unix_frontend::kPreviewView) {
      active.overlay.reset();
      panel.setAuxDown(active.footer);
    } else {
      panel.setAuxDown(active.overlay.emplace(active.DetailText()));
    }
    ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
  }

  struct Entry {
    const fcitx::CandidateWord* word;
    int id;
    const char* label;
    Cmd command;
  };
  std::weak_ptr<Bridge> owner_;
  uint64_t generation_;
  std::vector<Entry> entries_;
  int detail_base_ = 0;
  int reading_base_ = 0;
  const fcitx::CandidateWord* detail_word_ = nullptr;
};

namespace {
// A CommonCandidateList knows only the visible rows. Keep it as storage, not
// the public interface. In particular a cursor change must update the server
// and must never just move the local selection over an unchanged preedit.
class Page final : public fcitx::CandidateList,
                   private fcitx::PageableCandidateList,
                   private fcitx::CursorMovableCandidateList,
                   private fcitx::CursorModifiableCandidateList,
                   private fcitx::BulkCandidateList,
                   private fcitx::BulkCursorCandidateList {
 public:
  Page(const commands::Output& output, std::weak_ptr<Bridge> owner,
       uint64_t generation, fcitx::InputContext& ic, bool allow_actions,
       bool has_details, uint64_t suggestion_page)
      : owner_(owner), generation_(generation),
        neighbors_(unix_frontend::Neighbors(output)) {
    const auto& window = output.candidate_window();
    visible_.setLayoutHint(window.direction() == Window::VERTICAL
                               ? fcitx::CandidateLayoutHint::Vertical
                               : fcitx::CandidateLayoutHint::Horizontal);
    visible_.setPageSize(window.candidate_size());
    auto actions = allow_actions
                       ? std::make_unique<Bridge::Actions>(owner, generation)
                       : nullptr;
    std::vector<std::string> labels;
    int current = -1;
    const bool complete =
        window.size() == static_cast<uint32_t>(window.candidate_size());
    for (const auto& item : window.candidate()) {
      if (window.has_focused_index() &&
          item.index() == window.focused_index()) {
        current = labels.size();
      }
      const auto shortcut = unix_frontend::CandidateLabel(item, UseJapaneseMenu());
      labels.push_back(shortcut.empty() ? std::string() : shortcut + " ");
      ids_.push_back(item.has_id() ? std::optional(item.id()) : std::nullopt);
      visible_.append<Word>(output, item, owner, generation, ic);
      if (actions) {
        actions->Add(candidate(size() - 1), window, item, suggestion_page);
      }
    }
    visible_.setLabels(labels);
    visible_.setGlobalCursorIndex(current);
    if (actions) {
      if (current >= 0 && has_details) actions->AddDetails(candidate(current));
      visible_.setActionableImpl(std::move(actions));
      setActionable(visible_.toActionable());
    }
    prev_ = window.candidate(0).index() > 0;
    next_ = window.size() > 0 &&
            window.candidate(window.candidate_size() - 1).index() <
                window.size() - 1;
    setPageable(this);
    setCursorMovable(this);
    setCursorModifiable(this);
    if (complete) {
      // A client may interpret Bulk offsets as absolute indices. Never
      // advertise a partial page as the whole list or expose hidden text.
      setBulk(this);
      setBulkCursor(this);
      page_ = 0;
      pages_ = 1;
    } else {
      MapFixedPages(window, output.all_candidate_words());
    }
  }

  const fcitx::Text& label(int i) const override { return visible_.label(i); }
  const fcitx::CandidateWord& candidate(int i) const override {
    return visible_.candidate(i);
  }
  int size() const override { return visible_.size(); }
  int cursorIndex() const override { return visible_.cursorIndex(); }
  fcitx::CandidateLayoutHint layoutHint() const override {
    return visible_.layoutHint();
  }

 private:
  const fcitx::CandidateWord& candidateFromAll(int i) const override {
    return candidate(i);
  }
  int totalSize() const override { return size(); }
  int globalCursorIndex() const override { return cursorIndex(); }
  void setGlobalCursorIndex(int i) override { setCursorIndex(i); }
  void setCursorIndex(int i) override {
    if (i < 0 || i >= size() || i == cursorIndex() || !ids_[i]) return;
    Move(Cmd::HIGHLIGHT_CANDIDATE, ids_[i]);
  }
  bool hasPrev() const override { return prev_; }
  bool hasNext() const override { return next_; }
  bool usedNextBefore() const override { return prev_; }
  int currentPage() const override { return page_; }
  int totalPages() const override { return pages_; }
  void setPage(int page) override {
    if (page < 0 || page >= pages_ || page == page_) return;
    Move(Cmd::HIGHLIGHT_CANDIDATE, first_ids_[page]);
  }
  void prev() override {
    if (prev_) Move(Cmd::CONVERT_PREV_PAGE);
  }
  void next() override {
    if (next_) Move(Cmd::CONVERT_NEXT_PAGE);
  }
  void prevCandidate() override {
    if (!neighbors_.previous) return prev();
    Move(Cmd::HIGHLIGHT_CANDIDATE, neighbors_.previous);
  }
  void nextCandidate() override {
    if (!neighbors_.next) return next();
    Move(Cmd::HIGHLIGHT_CANDIDATE, neighbors_.next);
  }

  // A sliding viewport has no page number. FillFooter emits a guide only
  // for fixed pages. Verify the shape and the flat-to-visible correspondence
  // before using IDs from the flat list, which may contain nested candidates.
  void MapFixedPages(const Window& window, const commands::CandidateList& all) {
    const uint32_t count = all.candidates_size();
    const uint32_t focus = window.focused_index();
    const uint32_t width = window.page_size();
    // Request.candidates_size_limit is optional. Rewriters can extend the
    // converter's initial list. Bound both indices by the actual repeated
    // field, never by an unverified size or a decoder's expansion budget.
    if (!window.has_focused_index() || focus >= count ||
        count != window.size() || !window.has_page_size() || width == 0 ||
        window.has_sub_candidate_window() || !all.has_focused_index() ||
        all.focused_index() != focus || window.category() != all.category() ||
        (window.category() != commands::CONVERSION &&
         window.category() != commands::PREDICTION)) {
      return;
    }
    const uint32_t page = focus / width;
    const uint32_t pages = 1 + (count - 1) / width;
    const uint32_t begin = page * width;
    if (std::min(width, count - begin) != static_cast<uint32_t>(size()) ||
        window.footer().page_guide() !=
            std::to_string(page + 1) + "/" + std::to_string(pages)) {
      return;
    }
    std::vector<int32_t> ids;
    ids.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
      const auto& row = all.candidates(i);
      if (!row.has_index() || row.index() != i || !row.has_id() ||
          !row.has_value()) {
        return;
      }
      ids.push_back(row.id());
      if (i < begin || i - begin >= static_cast<uint32_t>(size())) continue;
      const auto& item = window.candidate(i - begin);
      if (!item.has_index() || item.index() != i || !item.has_id() ||
          item.id() != row.id() || !item.has_value() ||
          item.value() != row.value()) {
        return;
      }
    }
    std::sort(ids.begin(), ids.end());
    if (std::adjacent_find(ids.begin(), ids.end()) != ids.end()) return;
    first_ids_.reserve(pages);
    for (uint32_t i = 0; i < pages; ++i) {
      first_ids_.push_back(all.candidates(i * width).id());
    }
    page_ = page;
    pages_ = pages;
  }

  void Move(Cmd::CommandType type, std::optional<int32_t> id = {}) {
    if (auto owner = owner_.lock()) {
      Cmd cmd;
      cmd.set_type(type);
      if (id) cmd.set_id(*id);
      owner->ChooseCandidate(generation_, cmd);
    }
  }

  std::weak_ptr<Bridge> owner_;
  uint64_t generation_;
  unix_frontend::CandidateNeighbors neighbors_;
  fcitx::CommonCandidateList visible_;
  std::vector<std::optional<int32_t>> ids_;
  std::vector<int32_t> first_ids_;
  bool prev_, next_;
  int page_ = -1;
  int pages_ = -1;
};

fcitx::Text Preedit(const commands::Output& output, bool mark_pending) {
  const auto& preedit = output.preedit();
  fcitx::Text text;
  for (const auto& segment : preedit.segment()) {
    fcitx::TextFormatFlags format;
    if (segment.annotation() == commands::Preedit::Segment::UNDERLINE) {
      format = fcitx::TextFormatFlag::Underline;
    } else if (segment.annotation() == commands::Preedit::Segment::HIGHLIGHT) {
      format = fcitx::TextFormatFlag::HighLight;
    }
    // Fcitx has no RGB or dimness channel. Use a distinct opt-in cue for
    // unresolved input without changing focus, underline or commit behavior.
    const auto role = unix_frontend::ResolvePreeditRole(output, segment);
    if (role == unix_frontend::PreeditRole::kCorrection) {
      format |= fcitx::TextFormatFlag::Bold;
    } else if (mark_pending &&
               role == unix_frontend::PreeditRole::kPendingRoman) {
      format |= fcitx::TextFormatFlag::Italic;
    }
    text.append(segment.value(), format);
  }
  // Fcitx Text uses a byte offset. Mozkey and surroundingText use code points.
  const std::string value = text.toString();
  const auto bytes = strings::Utf8Substring(value, 0, preedit.cursor()).size();
  if (bytes <= std::numeric_limits<int>::max()) text.setCursor(bytes);
  return text;
}

void Commit(fcitx::InputContext& ic, const commands::Result& result) {
  if (result.type() != commands::Result::STRING || result.value().empty())
    return;
  if (result.cursor_offset() < 0 && Has(ic, Flag::CommitStringWithCursor)) {
    const auto length = strings::CharsLen(result.value());
    const int64_t back = -static_cast<int64_t>(result.cursor_offset());
    if (back <= length) {
      ic.commitStringWithCursor(result.value(), length - back);
      return;
    }
  }
  ic.commitString(result.value());
}
}  // namespace

bool Bridge::Blocked(const fcitx::InputContext& ic) {
  return Has(ic, Flag::Password) || Has(ic, Flag::Disable);
}

Bridge::Bridge(fcitx::InputContext& ic, fcitx::EventLoop& loop,
               std::unique_ptr<client::ClientInterface> client,
               int32_t revision, bool japanese_layout,
               commands::CompositionMode mode)
    : ic_(ic.watch()),
      loop_(loop),
      client_(std::move(client)),
      revision_(revision),
      japanese_layout_(japanese_layout),
      private_(Has(ic, Flag::Sensitive)),
      surrounding_(SurroundingAccess::MayRead(ic.capabilityFlags())),
      keys_([](uint sym) {
        return fcitx::Key::keySymToUnicode(static_cast<fcitx::KeySym>(sym));
      }) {
  activated_ = mode != commands::DIRECT;
  if (activated_) display_mode_ = mode_ = mode;
  client_->set_suppress_error_dialog(true);
  // Client capability only. The profile must also opt into grouping.
  client_->EnableCascadingWindow(true);
  commands::Capability capability;
  // The client implements deletion. Authorization to actually send UNDO
  // is checked against a live grant and the matching document in Apply.
  // Like IBus, advertise support at session creation even for late grants.
  capability.set_text_deletion(commands::Capability::DELETE_PRECEDING_TEXT);
  // fcitx5-qt translates ImhNoPredictiveText into NoSpellCheck. Only
  // apply this convention to Mozkey's own tools. Both fields are untrusted:
  // this may suppress automatic work, never grant access to input or IPC.
  if (ic.program() == kMozcTool && Has(ic, Flag::NoSpellCheck)) {
    capability.set_suppress_live_conversion(true);
  }
  client_->set_client_capability(capability);
  config::Config config;
  if (Current() && client_->EnsureConnection() && client_->GetConfig(&config)) {
    menu_key_ = config.linux_candidate_menu_key();
    mode_indicator_ = unix_frontend::ModeIndicator(config);
    profile_private_ = config.incognito_mode();
    presenting_ = config.presentation_mode();
    keys_.ConfigureInputMethod(config);
    yen_ = config.yen_sign_character();
    kana_by_position_ = config::UseKanaPositions(config.linux_kana_layout());
    japanese_layout_ = config::UseJapaneseKanaLayout(
        config.linux_kana_layout(), japanese_layout);
    preedit_mode_ = config::LinuxPreeditMode(config);
    panel_reconversion_ = config.linux_panel_reconversion();
    reconversion_only_ = config::LinuxReconversionOnly(config);
    show_reading_ = config.show_live_conversion_ruby_window();
    preview_ = unix_frontend::CandidatePreview(config);
    mark_pending_ = config.dim_pending_roman_input() &&
                    config.pending_roman_dimness_percent() > 0;
    indicator_ = unix_frontend::ConversionIndicator(config);
  }
}

bool Bridge::PanelTargetCurrent() const {
  if (!panel_target_) return true;
  // A cursor-only observation cannot prove a duplicate. A new report
  // increments generation even if its two endpoints have not changed.
  const auto& target = panel_target_->target;
  if (!target.context) {
    return target.position == CaptureTextPosition();
  }
  const auto current = CaptureCandidateTarget();
  return current && target.Matches(*current);
}

void Bridge::RetireStalePanel() {
  // A fresh caret ends the operation. If a selection remains or the report
  // was lost, Enter may still belong to the retired reconversion. Preserve
  // just the refusal until the next key or a new, authorized caret.
  const auto position = CaptureTextPosition();
  interrupted_reconversion_ =
      OwnsReconversionConfirmation() &&
      (!snapshot_available_ || !position.valid || position.has_selection());
  Fail();
  // A retiring transport can keep this bridge alive. Otherwise Resolve
  // restores the refusal in the replacement bridge of this field only.
  if (Current() && std::exchange(interrupted_reconversion_, false)) {
    RestoreReconversionNotice();
  }
}

void Bridge::ReceiveSurrounding(SurroundingAccess& access) {
  quarantined_ = access.quarantined();
  SetSurroundingAvailable(access.Take());
}

void Bridge::SetSurroundingAvailable(bool available) {
  ++surrounding_generation_;
  snapshot_available_ = available && surrounding_ && !profile_private_ &&
                        !restricted_composition_;
  if (!PanelTargetCurrent()) return RetireStalePanel();
  // A public field may have a quarantined snapshot after a privacy change.
  // A selected range still vetoes an edit, even if the caret returns before
  // the reply. Without a grant, never use an apparent collapse to clear a
  // notice, approve an edit or forget an earlier selection.
  auto position = CaptureTextPosition();
  if (!available && !position.has_selection()) {
    position = TextPosition{surrounding_generation_};
  }
  if (!requests_.empty() || resume_target_) {
    const auto target = available ? CaptureEditTarget()
                                  : EditTarget{position.cursor, position.anchor,
                                               position.valid, std::nullopt};
    for (auto& request : requests_) request.Observe(target, /*report=*/true);
    if (resume_target_) resume_target_->Observe(target, /*report=*/true);
  }
  if (reconversion_notice_.ObserveCaret(position.valid,
                                        position.has_selection())) {
    if (auto* ic = Current()) {
      const auto before = surrounding_generation_;
      ic->inputPanel().setAuxUp(fcitx::Text());
      Refresh(*ic, false, false);
      if (!Current() || before != surrounding_generation_) return;
    }
  }
  if (position.valid) has_selection_ = position.has_selection();
  if (!snapshot_available_) {
    CheckCandidateTarget();
    return;
  }
  if (undo_.awaiting_undo()) undo_.Observe(Surrounding());
  if (std::exchange(awaiting_edit_, false)) {
    // Our own commit/deletion may produce a fresh cursor, never a new
    // selection for a delayed command to edit.
    if (position.valid && !position.has_selection()) {
      resume_target_ = EditWatch{CaptureEditTarget()};
    }
  }
  // Retiring a visible usage may synchronously notify the frontend. Finish
  // processing the old notification before publishing that UI change.
  if (!position.valid) return RetireCandidatePage();
  CheckCandidateTarget();
}

void Bridge::ObserveCommit() {
  // Fcitx may queue the commit event until the end of the key dispatch.
  // A second commit, even of the same word, invalidates the last undo.
  const bool expected = std::exchange(expecting_commit_, false);
  if (!expected) undo_.MarkUnverified();
  const auto generation = generation_;
  SetSurroundingAvailable(false);
  if (!expected && generation_ == generation) RetireCandidatePage();
}

bool Bridge::OwnsReconversionConfirmation() const {
  return interrupted_reconversion_ || reconversion_notice_.visible() ||
         (panel_target_ &&
          panel_target_->origin == unix_frontend::EditOrigin::kReconversion);
}

bool Bridge::RestrictComposition(fcitx::CapabilityFlags before) {
  auto* ic = ic_.get();
  if (!ic || !ic->hasFocus() || !activated_ || !has_preedit_ || has_selection_ ||
      !client_ || client_->IsRetiringSession()) {
    return false;
  }
  const auto after = ic->capabilityFlags();
  if (private_ != before.test(Flag::Sensitive) ||
      surrounding_ != SurroundingAccess::MayRead(before) ||
      !SurroundingAccess::PrivacyTransition(before, after)) {
    return false;
  }
  const auto& panel = ic->inputPanel();
  if (Has(*ic, Flag::Preedit) ? panel.clientPreedit().empty()
                              : panel.preedit().empty()) {
    return false;
  }

  // Invalidate the previous page and all pending work without delivering an
  // empty preedit. Only the server can attest that this is a typed reading.
  ClearPresentation(nullptr);
  ++surrounding_generation_;
  snapshot_available_ = false;
  private_ = after.test(Flag::Sensitive);
  surrounding_ = SurroundingAccess::MayRead(after);
  restricted_composition_ = true;
  const auto generation = generation_;
  Cmd command;
  command.set_type(Cmd::RESTRICT_COMPOSITION);
  commands::Context context;
  context.set_revision(revision_);
  context.set_input_field_type(commands::Context::NORMAL);
  context.set_is_private_input(profile_private_ || private_);
  commands::Output reply;
  if (!client_->SendCommandWithContext(command, context, &reply) ||
      !Current() || generation != generation_ ||
      !unix_frontend::IsReadingOnly(reply)) {
    return false;
  }
  commands::Output reading;
  *reading.mutable_preedit() = std::move(*reply.mutable_preedit());
  Present(reading);
  return true;
}

// A late initial grant must not interrupt the current composition.
void Bridge::GrantSurrounding() {
  auto* ic = ic_.get();
  if (!ic || !SurroundingAccess::MayRead(ic->capabilityFlags())) return;
  surrounding_ = true;
}

fcitx::InputContext* Bridge::Current() const {
  auto* ic = ic_.get();
  if (!ic || !ic->hasFocus() || Blocked(*ic) ||
      private_ != Has(*ic, Flag::Sensitive) ||
      surrounding_ != SurroundingAccess::MayRead(ic->capabilityFlags())) {
    return nullptr;
  }
  return ic;
}

// Keep ordinary candidate movement independent of optional actions. The
// context can change after a panel has retained its native action handles,
// so recheck the live purpose at use as well as at publication.
bool Bridge::CanOfferActions(const fcitx::InputContext& ic) const {
  return active_page_ && !active_page_->actions_retired && !profile_private_ &&
         !restricted_composition_ &&
         SurroundingAccess::FreeForm(ic.capabilityFlags());
}

commands::Context Bridge::Context() const {
  commands::Context context;
  context.set_revision(revision_);
  // The session protects the current reading independently of the field's
  // live bit, including the key that commits it and begins the next one.
  context.set_is_private_input(profile_private_ || private_);
  // Always send both transitions. An omitted field preserves the previous
  // direction within a composition. The session owns arrow and date rules.
  if (manual_conversion_) context.set_linux_manual_conversion(true);
  context.set_vertical_writing(vertical_writing_);
  if (const auto* ic = Current()) {
    if (Has(*ic, Flag::Dialable)) {
      context.set_input_field_type(commands::Context::TEL);
    } else if (Has(*ic, Flag::Digit) || Has(*ic, Flag::Number)) {
      context.set_input_field_type(commands::Context::NUMBER);
    }
  }
  return context;
}

Bridge::TextPosition Bridge::CaptureTextPosition() const {
  TextPosition position{surrounding_generation_};
  auto* ic = Current();
  // setCursor can change both endpoints before the next notification.
  // Metadata can veto an edit, but only Surrounding() with a fresh grant
  // can supply document text or authorize deletion.
  if (!ic || !surrounding_ || restricted_composition_) return position;
  const auto& text = ic->surroundingText();
  if (text.isValid()) {
    position.valid = true;
    position.cursor = text.cursor();
    position.anchor = text.anchor();
  }
  return position;
}

bool Bridge::ProtectSelection(const TextPosition& position) const {
  // A cached caret cannot release a selection veto while the underlying
  // buffer is quarantined. Keep ordinary cursor updates usable on reconnect.
  return reconversion_only_ || position.has_selection() ||
         (has_selection_ && (!position.valid || quarantined_));
}

std::optional<ProfileRevision> ProfileRevision::Read(const std::string& path) {
  // The server writes profiles by atomic replacement. Compare ctime as
  // well to reject in-place edits. Do not open or parse a second profile.
  struct stat info;
  if (path.empty() || path.front() != '/' || ::lstat(path.c_str(), &info) ||
      !S_ISREG(info.st_mode)) {
    return std::nullopt;
  }
  return ProfileRevision{info.st_dev, info.st_ino, info.st_ctim.tv_sec,
                         info.st_ctim.tv_nsec};
}

void ModeNotice::Reset() {
  expires_ = 0;
  label_ = nullptr;
  target_.unwatch();
  timeout_.reset();
}

void ModeNotice::Dismiss() {
  auto* ic = target_.get();
  const char* label = label_;
  Reset();
  // A filter or another input method may already own the panel.
  if (ic && label &&
      SamePanelText(fcitx::Text(label), ic->inputPanel().auxUp())) {
    ic->inputPanel().setAuxUp(fcitx::Text());
    Refresh(*ic, false, false);
  }
}

void ModeNotice::ArmFocus() {
  expires_ = fcitx::now(CLOCK_MONOTONIC) +
             1000ULL * unix_frontend::ModeIndicator::kDurationMs;
}

void ModeNotice::Observe(fcitx::InputContext& ic, fcitx::EventLoop& loop,
                         commands::CompositionMode mode,
                         const SurroundingAccess& access, bool opted_in) {
  if (!pending() && !label_) return;
  const auto flags = ic.capabilityFlags();
  if (!opted_in || !ic.hasFocus() || !SurroundingAccess::FreeForm(flags) ||
      access.quarantined()) {
    return Dismiss();
  }
  // A first update can precede the capability grant. Never inspect even
  // endpoints until we have a current, public report for this input context.
  if (!access.ready() || !SurroundingAccess::MayRead(flags)) {
    if (label_) Dismiss();
    return;
  }
  const auto& text = ic.surroundingText();
  if (!text.isValid() || text.cursor() != text.anchor()) return Dismiss();
  if (!pending()) return;
  const auto deadline = std::exchange(expires_, 0);
  if (fcitx::now(CLOCK_MONOTONIC) < deadline) {
    Show(ic, loop, mode);
    if (label_) Refresh(ic, false, false);
  }
}

void ModeNotice::Show(fcitx::InputContext& ic, fcitx::EventLoop& loop,
                      commands::CompositionMode mode) {
  using unix_frontend::ModeIndicator;
  const auto* label = ModeIndicator::Label(mode, UseJapaneseMenu());
  auto& panel = ic.inputPanel();
  if (!*label || !ic.hasFocus() ||
      !SurroundingAccess::FreeForm(ic.capabilityFlags()) ||
      !panel.empty() || !panel.clientPreedit().empty() ||
      panel.candidateList() || panel.customInputPanelCallback()) {
    return;
  }
  const uint64_t due =
      fcitx::now(CLOCK_MONOTONIC) + 1000ULL * ModeIndicator::kDurationMs;
  timeout_ = loop.addTimeEvent(CLOCK_MONOTONIC, due, 1000, [this](auto*, auto) {
    Dismiss();
    return false;
  });
  if (!timeout_) return;
  timeout_->setOneShot();
  target_ = ic.watch();
  label_ = label;
  panel.setAuxUp(fcitx::Text(label_));
}

void Bridge::ShowMode(fcitx::InputContext& ic) {
  if (mode_indicator_.enabled() && !private_ && !restricted_composition_ &&
      !has_preedit_ && !has_selection_ && !active_page_) {
    mode_notice_.Show(ic, loop_, mode());
  }
}

void Bridge::RestoreReconversionNotice() {
  auto* ic = Current();
  if (ic && !has_preedit_ && !restricted_composition_ &&
      // This fixed notice and its dismissal never use document text.
      // Sensitive fields still need to consume the panel confirmation.
      SurroundingAccess::FreeForm(ic->capabilityFlags() &
                                 ~fcitx::CapabilityFlags(Flag::Sensitive))) {
    mode_notice_.Reset();
    ic->inputPanel().setAuxUp(
        fcitx::Text(reconversion_notice_.Show(UseJapaneseMenu(), panel_reconversion_)));
    Refresh(*ic, false, false);
  }
}

std::optional<Bridge::BoundContext> Bridge::CaptureBoundContext() const {
  auto* ic = Current();
  if (!ic || !surrounding_ || !snapshot_available_) return std::nullopt;
  const auto& source = ic->surroundingText();
  if (!source.isValid()) return std::nullopt;
  auto text = unix_frontend::EditableSurroundingText(
      source.text(), source.cursor(), source.anchor());
  if (!text) return std::nullopt;
  return BoundContext{std::move(*text), source.text().size()};
}

bool Bridge::BoundContext::operator==(const BoundContext& next) const {
  // A change outside the retained window may preserve the number of bytes
  // but not the number of code points (or vice versa). Check both lengths.
  return bytes == next.bytes && text == next.text;
}

std::optional<Bridge::CandidateTarget> Bridge::CaptureCandidateTarget() const {
  if (!Current()) return std::nullopt;
  CandidateTarget target{CaptureTextPosition(), std::nullopt};
  if (!target.position.valid) return target;
  if (!snapshot_available_) {
    // Cursor metadata can veto an action before the next notification, but
    // cannot authorize reading a selection from a previous field.
    if (target.position.has_selection()) return std::nullopt;
    target.position.valid = false;
    return target;
  }
  target.context = CaptureBoundContext();
  if (!target.context) return std::nullopt;
  return target;
}

bool Bridge::CandidateTarget::Matches(const CandidateTarget& next) const {
  // Fcitx may repeat a notification or first supply an unselected caret
  // after composition starts. Never adopt a new selection for an old page.
  if (!position.valid) return !next.position.has_selection();
  if (!next.position.valid || position.cursor != next.position.cursor ||
      position.anchor != next.position.anchor) {
    return false;
  }
  return !context || context == next.context;
}

bool Bridge::ActivePage::OwnsAux(const fcitx::Text& current) const {
  return SamePanelText(overlay ? *overlay : footer, current);
}

fcitx::Text Bridge::ActivePage::DetailText() const {
  fcitx::Text line;
  if (detail_index <= unix_frontend::kReadingView) {
    const int offset = unix_frontend::kReadingView - detail_index;
    std::string label = kReading.Get();
    if (reading.size() > 1) {
      label += " " + std::to_string(offset + 1) + "/" +
               std::to_string(reading.size());
    }
    line.append(label, fcitx::TextFormatFlag::Bold);
    line.append("  " + reading[offset]);
    return line;
  }
  const SenseIndex index(usage);
  if (index.Contains(detail_index)) {
    line.append(std::string(kSense.Get()) + index.Arrows(detail_index),
                fcitx::TextFormatFlag::Bold);
    line.append(index.Slots(detail_index));
    return line;
  }
  std::string label = index.Prefix(detail_index, kSense.Get());
  label += kUsage.Get();
  label += " " + std::to_string(detail_index + 1) + "/" +
           std::to_string(usage.text.size());
  line.append(label, fcitx::TextFormatFlag::Bold);
  line.append("  " + usage.text[detail_index]);
  return line;
}

void Bridge::RetireCandidatePage() {
  // A comment can occur both in the preview and on a usage page. Revoke
  // the page before publishing any UI change. Never clear a replacement
  // list, an unrelated auxiliary line or the application's preedit.
  auto retired = std::exchange(active_page_, std::nullopt);
  if (!retired || retired->actions_retired ||
      (retired->usage.text.empty() && !retired->overlay &&
       !retired->reading_visible)) {
    return;
  }
  auto* ic = Current();
  auto list = retired->list.lock();
  if (!ic || !list || ic->inputPanel().candidateList() != list ||
      !retired->OwnsAux(ic->inputPanel().auxDown())) {
    return;
  }
  ic->inputPanel().setAuxDown(fcitx::Text());
  ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
}

bool Bridge::CheckCandidateTarget() {
  if (!active_page_) return false;
  // A frontend may replace or clear its panel without a new server reply.
  // A still-live list from the same generation must then lose authority too.
  auto* ic = Current();
  auto list = active_page_->list.lock();
  if (!ic || !list || ic->inputPanel().candidateList() != list) {
    active_page_.reset();
    return false;
  }
  auto current = CaptureCandidateTarget();
  if (!current || !active_page_->target.Matches(*current)) {
    RetireCandidatePage();
    return false;
  }
  active_page_->target = std::move(*current);
  return true;
}

void Bridge::EditWatch::Observe(const EditTarget& next, bool report) {
  // Metadata alone cannot prove that a report repeats the same selection.
  moved |= target != next || (report && next.selected() && !next.selection);
  selection_changed |= moved && (target.selected() || next.selected());
  // Once invalidated, returning to the original range cannot authorize it.
  if (selection_changed) target.selection.reset();
}

Bridge::EditWatch Bridge::EndRequest() {
  auto request = std::move(requests_.back());
  requests_.pop_back();
  return request;
}

Bridge::EditTarget Bridge::CaptureEditTarget() const {
  const auto position = CaptureTextPosition();
  EditTarget target{position.cursor, position.anchor, position.valid,
                      std::nullopt};
  if (position.has_selection()) target.selection = CaptureBoundContext();
  return target;
}

std::optional<unix_frontend::SurroundingText> Bridge::Surrounding() const {
  auto snapshot = CaptureBoundContext();
  if (!snapshot) return std::nullopt;
  return std::move(snapshot->text);
}

void Bridge::ClearPresentation(fcitx::InputContext* ic) {
  mode_notice_.Reset();
  reconversion_notice_.Clear();
  ++generation_;
  active_page_.reset();
  timer_.reset();
  resume_target_.reset();
  awaiting_edit_ = false;
  undo_ = {};
  keys_.Clear();
  panel_key_ = 0;
  has_preedit_ = false;
  cursor_addressable_ = false;
  expecting_commit_ = false;
  const bool mode_changed = mode() != persistent_mode();
  display_mode_ = mode_;
  const bool panel_only = panel_target_.has_value();
  panel_target_.reset();
  if (ic) {
    ic->inputPanel().reset();
    Refresh(*ic, mode_changed, !panel_only);
  }
}

void Bridge::Close() {
  if (ic_.isNull()) return;
  auto* ic = ic_.get();
  auto context = Context();
  ic_.unwatch();
  ClearPresentation(ic);
  // A focus change ends a learning interval. REVERT can undo a previous
  // commit, so do not simulate Escape. Never commit to the newly focused app.
  if (client_ && activated_ && !client_->IsRetiringSession()) {
    Cmd reset;
    reset.set_type(Cmd::RESET_CONTEXT);
    commands::Output ignored;
    client_->SendCommandWithContext(reset, context, &ignored);
  }
  client_.reset();
}

void Bridge::Fail() {
  if (client_ && client_->IsRetiringSession()) {
    // The transport is still waiting for the abandoned selection edit.
    // A replacement client would immediately queue behind it. Keep only
    // the connection guard and persistent mode, not permission to edit.
    snapshot_available_ = false;
    ClearPresentation(Current());
    return;
  }
  // No retry from the UI. A failed connection invalidates the replay buffer.
  client_.reset();
  Close();
}

bool Bridge::Key(fcitx::KeyEvent& event,
                 std::optional<unsigned int>* fresh_caret) {
  if (fresh_caret) fresh_caret->reset();
  auto* ic = Current();
  if (!ic || event.inputContext() != ic) return false;
  const auto raw = event.rawKey();
  // Only XKB modifier bits are shared. Do not reinterpret Fcitx Repeat,
  // Handled, Virtual or mouse state as an IBus release or a keyboard modifier.
  using State = fcitx::KeyState;
  // Repeats of a consumed action must not type into a replacement page.
  if (panel_key_ && raw.sym() == panel_key_) {
    if (event.isRelease()) {
      panel_key_ = 0;
      return false;
    }
    if (raw.states().test(State::Repeat)) return true;
  }
  if (!event.isRelease()) panel_key_ = 0;
  if (activated_ && !event.isRelease() && active_page_) {
    const auto generation = generation_;
    const auto mods =
        raw.states() & ~(fcitx::KeyStates(State::CapsLock) | State::NumLock);
    const auto sym = unix_frontend::CandidatePanelKey(
        menu_key_, raw.sym(), !mods, mods == fcitx::KeyStates(State::Shift));
    if (sym && Actions::HandleKey(*this, *ic, *sym)) {
      keys_.Clear();
      panel_key_ = raw.sym();
      return true;
    }
    if (!Current() || generation_ != generation) return false;
  }
  if (raw.states() & (fcitx::KeyStates(State::Super) | State::Super2 |
                      State::Meta | State::Hyper2)) {
    keys_.Clear();
    return false;
  }
  uint32_t mods = event.isRelease() ? IBUS_RELEASE_MASK : 0;
  if (raw.states().test(State::Shift)) mods |= IBUS_SHIFT_MASK;
  if (raw.states().test(State::CapsLock)) mods |= IBUS_LOCK_MASK;
  if (raw.states().test(State::Ctrl)) mods |= IBUS_CONTROL_MASK;
  if (raw.states().test(State::Alt)) mods |= IBUS_MOD1_MASK;
  if (raw.states().test(State::Mod3)) mods |= IBUS_MOD3_MASK;
  if (raw.states().test(State::Mod5)) mods |= IBUS_MOD5_MASK;
  commands::KeyEvent key;
  // Fcitx exposes XKB keycodes, IBus exposes evdev keycodes. Keycode 0 is
  // unavailable. Only colliding JIS symbols need this position.
  const auto code = raw.code() >= 8 ? raw.code() - 8 : 0;
  if (keys_.HandleRomajiKey(
          raw.sym(), mods, activated_ && !has_preedit_ && !panel_target_ &&
              !active_page_ && !reconversion_notice_.visible() &&
              !raw.states().test(State::Repeat), code)) {
    return true;
  }
  if (!keys_.GetKeyEvent(raw.sym(), code, mods, keys_.method(), japanese_layout_,
                         &key, kana_by_position_,
                         activated_ ? yen_ : config::Config::YEN_SIGN) ||
      (!activated_ && !client_->IsDirectModeCommand(key))) {
    return false;
  }
  if (reconversion_notice_.visible()) {
    using Action = unix_frontend::ReconversionNotice::Action;
    const auto action = reconversion_notice_.Key(key);
    if (action == Action::kKeep) return true;
    const auto generation = generation_;
    reconversion_notice_.Clear();
    ic->inputPanel().setAuxUp(fcitx::Text());
    if (action == Action::kDismiss) panel_key_ = raw.sym();
    Refresh(*ic, false, false);
    if (action == Action::kDismiss) return true;
    if (!Current() || generation != generation_) return false;
  }
  key.set_activated(activated_);
  key.set_mode(mode_);
  // setText may precede the surrounding notification. Check both typing
  // and reconversion panels before preparing a key request that could
  // commit or learn from a different document.
  using Notice = unix_frontend::ReconversionNotice;
  const auto action = Notice::ClassifyKey(key);
  const bool panel_key =
      action == Notice::Action::kKeep || action == Notice::Action::kDismiss;
  // Any key can commit through a shortcut, custom keymap or automatic
  // commit before insertion. The key class controls dismissal, never
  // permission to send to the old converter.
  if (!PanelTargetCurrent()) {
    // A nested event must not retire the client still serving its caller.
    if (!requests_.empty() || commands_in_flight_) {
      return true;
    }
    const auto position = CaptureTextPosition();
    const bool plain_text = key.has_key_code() && !key.has_special_key() &&
                            !key.modifier_keys_size() && !key.modifiers();
    // Only ordinary typing at a known, unselected caret may start over.
    // A digit can be a shortcut for a candidate no longer visible.
    if (fresh_caret && plain_text && !event.isRelease() &&
        !raw.states().test(State::Repeat) &&
        !(key.key_code() >= '0' && key.key_code() <= '9') &&
        snapshot_available_ && position.valid && !position.has_selection() &&
        SurroundingAccess::FreeForm(ic->capabilityFlags())) {
      *fresh_caret = position.cursor;
    }
    if (action == Notice::Action::kDismiss) {
      Fail();
    } else {
      RetireStalePanel();
    }
    return true;
  }
  auto context = Context();
  context.set_mitsume_context_policy(commands::Context::MITSUME_BLOCKED);
  const auto position = CaptureTextPosition();
  EditTarget target{position.cursor, position.anchor, position.valid,
                    std::nullopt};
  if (activated_) {
    if (auto snapshot = CaptureBoundContext()) {
      const auto& text = snapshot->text;
      unix_frontend::FillKeyContext(text, &context);
      context.set_local_lexicon_normal_input(text.deletion_length == 0);
      // The session independently checks consent and non-learning settings.
      // Commands cannot grant this permission, even with a focus revision.
      context.set_linux_session_feedback_eligible(
          text.deletion_length == 0 &&
          SurroundingAccess::FreeForm(ic->capabilityFlags()));
      if (target.selected()) target.selection = std::move(snapshot);
    }
  } else if (target.selected()) {
    target = CaptureEditTarget();
  }
  const auto generation = generation_;
  if (position.has_selection()) has_selection_ = true;
  ProtectSpaceFallback(*ic, position, context);
  // Confirmation belongs to the panel that received the key. A successful
  // RPC can still reach a server that has lost this composition. Passing
  // Enter through then replaces the editor's retained selection.
  const bool confirmation = OwnsReconversionConfirmation() && panel_key;
  commands::Output output;
  requests_.push_back({std::move(target)});
  const bool success = client_->SendKeyWithContext(key, context, &output);
  auto request = EndRequest();
  if (!success || (confirmation && !output.consumed())) {
    const bool protect = unix_frontend::ProtectSelectionOnKeyFailure(
        key, ProtectSelection(position) || ProtectSelection(CaptureTextPosition()));
    // Discard the entire reply and its replay buffer. A nested reset may
    // already own a different session, which must not be cleared here.
    if (Current() && generation == generation_) Fail();
    return confirmation || protect;
  }
  if (!Current() || generation != generation_) return output.consumed();
  // A single Space can enter conversion and then auto-repeat into a
  // different candidate before the client displays it. Give a consumed
  // conversion action the same press/release lifetime as a panel action.
  // Leave literal spaces, unhandled shortcuts and typing repeats alone.
  if (has_preedit_ && !event.isRelease() && raw.sym() == FcitxKey_space &&
      !(raw.states() & ~(fcitx::KeyStates(State::CapsLock) | State::NumLock)) &&
      output.consumed() && !output.has_result() &&
      !output.has_deletion_range() && output.preedit().has_highlighted_position()) {
    panel_key_ = raw.sym();
  }
  if (output.consumed() || output.has_result() || output.has_callback() ||
      output.has_preedit() || output.has_status() ||
      output.has_launch_tool_mode()) {
    Apply(output, position, std::move(request));
  }
  return output.consumed();
}

void Bridge::ProtectSpaceFallback(const fcitx::InputContext& ic,
                                  const TextPosition& position,
                                  commands::Context& context) const {
  if (activated_ && ProtectSelection(position) &&
      (reconversion_only_ || SurroundingAccess::FreeForm(ic.capabilityFlags()))) {
    context.set_suppress_selection_space_fallback(true);
  }
}

bool Bridge::Send(const Cmd& command, commands::Output* output) {
  auto* ic = Current();
  if (!ic) return false;
  const auto generation = generation_;
  auto context = Context();
  if (command.type() == Cmd::RESUME_COMMAND_SEQUENCE) {
    ProtectSpaceFallback(*ic, CaptureTextPosition(), context);
  }
  ++commands_in_flight_;
  const bool success =
      client_->SendCommandWithContext(command, context, output);
  --commands_in_flight_;
  // A stale failure must not clear a newer composition or another field's UI.
  if (!Current() || generation != generation_) return false;
  if (!success) Fail();
  return success;
}

void Bridge::SwitchMode(commands::CompositionMode mode) {
  // A temporary Latin mode may match the requested label while its comeback
  // mode is still kana. Let the server handle an explicit selection in that case.
  if ((mode == this->mode() && mode == persistent_mode()) ||
      mode < commands::DIRECT ||
      mode >= commands::NUM_OF_COMPOSITIONS)
    return;
  Cmd cmd;
  if (mode == commands::DIRECT) {
    cmd.set_type(Cmd::TURN_OFF_IME);
    cmd.set_composition_mode(mode_);
  } else {
    cmd.set_type(activated_ ? Cmd::SWITCH_COMPOSITION_MODE : Cmd::TURN_ON_IME);
    cmd.set_composition_mode(mode);
  }
  Choose(generation_, cmd);
}

void Bridge::MoveCursor(int cursor) {
  auto* ic = Current();
  if (!ic || cursor < 0 || !cursor_addressable_ || !Has(*ic, Flag::Preedit)) {
    return;
  }
  const auto& text = ic->inputPanel().clientPreedit();
  // Qt's InvokeAction sends a UCS-4 index. Text::cursor() in the opposite
  // direction is a UTF-8 byte offset. No document offset is involved.
  if (text.empty() ||
      static_cast<size_t>(cursor) > strings::CharsLen(text.toString())) {
    return;
  }
  Cmd command;
  command.set_type(Cmd::MOVE_CURSOR);
  command.set_cursor_position(cursor);
  Choose(generation_, command);
}

void Bridge::ChooseCandidate(uint64_t generation, const Cmd& command) {
  if (generation != generation_ || !CheckCandidateTarget()) return;
  if (active_page_->command_pending) return;
  // A cursor-only panel pins its position even when the list can still
  // accept its first authorized, unselected caret.
  if (!PanelTargetCurrent()) return RetireStalePanel();
  const bool submit = command.type() == Cmd::SUBMIT_CANDIDATE;
  if (submit) {
    if (!active_page_->suggestion_page || !command.has_id() ||
        command.candidate_page_generation() != active_page_->suggestion_page ||
        !CanOfferActions(*Current())) {
      return;
    }
  }
  // Any candidate RPC can synchronously reenter a selection, navigation
  // or native action. Reserve this page before IPC. Success, rejection
  // and failure retire it, so no old reply can unlock a newer page.
  active_page_->command_pending = true;
  const auto position = CaptureTextPosition();
  commands::Output output;
  if (!Send(command, &output)) return;
  // The RPC can dispatch a new selection notification synchronously.
  // Discard the client and its replay buffer if the server advanced while
  // this page lost its target. A later Enter must not replay that result.
  if (!CheckCandidateTarget()) {
    if (generation_ == generation && Current()) Fail();
    return;
  }
  if (submit) {
    auto* ic = Current();
    if (!CanOfferActions(*ic) ||
        !active_page_->OwnsAux(ic->inputPanel().auxDown())) {
      return Fail();
    }
    // A stale page can be declined without editing the composition. Never
    // apply the rejected reply or retry its ID against a new suggestion.
    if (!output.has_result() && !output.has_deletion_range() &&
        !output.has_launch_tool_mode() && !output.has_callback()) {
      active_page_.reset();
      ic->inputPanel().setCandidateList(nullptr);
      ic->inputPanel().setAuxDown(fcitx::Text());
      ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
      return;
    }
    if (!unix_frontend::IsSuggestionCommit(output)) return Fail();
    return Apply(output, position);
  }
  // A candidate operation cannot request reconversion or Undo. Only
  // generation-bound continuations may follow, e.g. after history removal.
  if (output.has_deletion_range() || output.has_launch_tool_mode() ||
      (output.has_callback() &&
       !unix_frontend::IsDelayedCommand(output.callback().session_command())) ||
      (output.has_result() && command.type() != Cmd::SELECT_CANDIDATE) ||
      (command.type() == Cmd::HIGHLIGHT_CANDIDATE &&
       (!output.consumed() || !output.has_preedit() || output.has_callback()))) {
    return Fail();
  }
  Apply(output, position);
}

void Bridge::Choose(uint64_t generation, const Cmd& command) {
  if (generation != generation_ || !Current()) return;
  const auto position = CaptureTextPosition();
  const bool resume = unix_frontend::IsDelayedCommand(command);
  if (!PanelTargetCurrent()) return RetireStalePanel();
  if (resume && resume_target_) {
    requests_.push_back(std::move(*resume_target_));
    resume_target_.reset();
    requests_.back().Observe(CaptureEditTarget());
  } else {
    // Until a post-commit report arrives, the old caret cannot authorize
    // Undo or a replacement of an editor selection.
    requests_.push_back({CaptureEditTarget(), /*moved=*/resume});
  }
  // A macro can commit or reset pending learning before we see its reply.
  // Discard a retargeted continuation before IPC. It has not advanced the
  // converter, so leave the current preedit intact. A live timer only
  // refreshes an existing reading and keeps its separate reply checks.
  if (command.type() == Cmd::RESUME_COMMAND_SEQUENCE &&
      (requests_.back().selection_changed ||
       (requests_.back().moved && position.has_selection()))) {
    requests_.pop_back();
    awaiting_edit_ = false;
    return;
  }
  commands::Output output;
  const bool success = Send(command, &output);
  auto request = EndRequest();
  if (!success) return;
  // Cursor positioning can update the composition and suggestions only.
  if (command.type() == Cmd::MOVE_CURSOR &&
      (!output.consumed() || !output.has_preedit() || output.has_result() ||
       output.has_callback() || output.has_launch_tool_mode() ||
       output.has_deletion_range())) {
    return;
  }
  Apply(output, position, std::move(request));
}

void Bridge::Schedule(const commands::Output::Callback& callback) {
  const Cmd& command = callback.session_command();
  if (!unix_frontend::IsDelayedCommand(command)) return;
  // One server continuation per output. Even zero-delay work is deferred,
  // never recursively dispatched on the current stack.
  const uint64_t due = fcitx::now(CLOCK_MONOTONIC) +
                       1000ULL * std::max(1u, callback.delay_millisec());
  timer_ =
      loop_.addTimeEvent(CLOCK_MONOTONIC, due, 1000,
                         [weak = weak_from_this(), generation = generation_,
                          command](fcitx::EventSourceTime*, uint64_t) {
                           if (auto owner = weak.lock();
                               owner && owner->generation_ == generation) {
                             // A reply may replace the timer, destroying its
                             // callback. Keep a separate command on the stack
                             // through the entire dispatch.
                             const Cmd copy = command;
                             owner->Choose(generation, copy);
                           }
                           return false;
                         });
  if (timer_) timer_->setOneShot();
}

void Bridge::ScheduleUsagePreview(uint32_t delay_ms, fcitx::Text footer) {
  // The desktop protocol delays only the automatic usage display. Keep
  // the page guide, reading and explicit dictionary actions available now.
  const uint64_t due = fcitx::now(CLOCK_MONOTONIC) + 1000ULL * delay_ms;
  auto& timer = active_page_->usage_timer;
  timer = loop_.addTimeEvent(
      CLOCK_MONOTONIC, due, 1000,
      [weak = weak_from_this(), generation = generation_,
       footer = std::move(footer)](fcitx::EventSourceTime* source,
                                  uint64_t) mutable {
        auto owner = weak.lock();
        if (!owner || owner->generation_ != generation || !owner->active_page_ ||
            owner->active_page_->usage_timer.get() != source) {
          return false;
        }
        // Target checks and UI notifications can retire this very page.
        auto keep_alive = std::move(owner->active_page_->usage_timer);
        auto* ic = owner->Current();
        if (!ic || !owner->CanOfferActions(*ic) ||
            !owner->CheckCandidateTarget()) {
          return false;
        }
        auto& page = *owner->active_page_;
        auto& panel = ic->inputPanel();
        if (!page.OwnsAux(panel.auxDown())) {
          page.actions_retired = true;
          return false;
        }
        page.footer = std::move(footer);
        // A menu, reading or full definition owns the line until dismissed.
        if (!page.overlay) {
          panel.setAuxDown(page.footer);
          ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
        }
        return false;
      });
  if (timer) timer->setOneShot();
}

void Bridge::Apply(const commands::Output& output,
                   const TextPosition& position,
                   std::optional<EditWatch> request) {
  if (!Current()) return;
  if (request) {
    const auto current = CaptureEditTarget();
    request->Observe(current);
    // Both a commit and a new inline preedit can replace a selection.
    // GTK may itself collapse a selection when preedit starts. A refresh
    // of the existing reading at an unselected caret must not discard it.
    const bool refresh = has_preedit_ && current.valid && !current.selected();
    if (request->selection_changed &&
        (!output.result().value().empty() || (output.has_preedit() && !refresh))) {
      return Fail();
    }
  }
  bool stale_target = request && request->moved;
  // Recheck even if the client has not delivered a change notification.
  if (!PanelTargetCurrent()) return RetireStalePanel();
  if (panel_target_ && unix_frontend::IsReconversionRequest(output)) return;
  // Only the server reply tells us whether a delayed step wants to edit
  // the document. Ordinary preedit updates remain valid after a cursor move.
  resume_target_.reset();
  awaiting_edit_ = false;
  if (output.has_callback() &&
      (stale_target || position != CaptureTextPosition())) {
    stale_target = true;
    if (unix_frontend::IsReconversionRequest(output)) return Fail();
    undo_.RejectStaleRequest(output);
  }
  const auto generation = ++generation_;
  active_page_.reset();
  timer_.reset();
  const auto& callback = output.callback();
  const auto& action = callback.session_command();
  if (unix_frontend::IsReconversionRequest(output) &&
      ProtectSelection(position) &&
      callback.delay_millisec() != 0) {
    return;
  }
  if (action.has_type() && callback.delay_millisec() == 0) {
    if (unix_frontend::IsReconversionRequest(output)) {
      // An explicit reconversion never means "insert a space". With the
      // retained-source panel, a missing selection must also consume the
      // subsequent confirmation even if ordinary Space has a fallback.
      if (ProtectSelection(position) ||
          (panel_reconversion_ && action.type() == Cmd::CONVERT_REVERSE)) {
        // There is no atomic delete-and-preedit operation. Refuse the
        // legacy path without extracting or submitting a selection.
        if (has_preedit_) return;
        if (!panel_reconversion_) {
          if (position.has_selection() && surrounding_ && snapshot_available_) {
            RestoreReconversionNotice();
          }
          return;
        }
        // The preference alone never authorizes a read or a conversion.
        const auto source =
            position.has_selection() ? CaptureBoundContext() : std::nullopt;
        // A real selection is never the ordinary space fallback. If it
        // cannot be converted, keep the application's selection intact.
        if (!source || !source->text.deletion_length) {
          RestoreReconversionNotice();
          return;
        }
        Cmd reverse = action;
        reverse.set_type(Cmd::CONVERT_REVERSE);
        reverse.set_text(source->text.selection_text);
        reverse.set_reconversion_source_retained(true);
        commands::Output converted;
        if (!Send(reverse, &converted)) return;
        if (position != CaptureTextPosition()) return Fail();
        using Reply = unix_frontend::ReconversionReply;
        switch (unix_frontend::ClassifyReconversionReply(converted)) {
          case Reply::kRefused:
            return RestoreReconversionNotice();
          case Reply::kInvalid:
            return Fail();
          case Reply::kReplace:
            break;
        }
        if (CaptureBoundContext() != source) return Fail();
        undo_ = {};
        // The existing panel binding invalidates a page and its delayed
        // actions on any change of selection, document or focus.
        auto target = CaptureCandidateTarget();
        if (!target || !target->context || !target->position.has_selection()) {
          return Fail();
        }
        panel_target_ = PanelTarget{std::move(*target),
                                    unix_frontend::EditOrigin::kReconversion};
        // No editor deletion will produce a new caret. Bind the resumed
        // macro to this verified range before publishing the panel.
        if (converted.has_command_sequence_resume_generation()) {
          resume_target_ = EditWatch{CaptureEditTarget()};
        }
        if (!Current() || generation != generation_) return;
        Present(converted, unix_frontend::EditOrigin::kReconversion);
        if (Current() && generation == generation_ &&
            converted.has_command_sequence_resume_generation()) {
          commands::Output::Callback resume;
          auto* cmd = resume.mutable_session_command();
          cmd->set_type(Cmd::RESUME_COMMAND_SEQUENCE);
          cmd->set_command_sequence_generation(
              converted.command_sequence_resume_generation());
          Schedule(resume);
        }
        return;
      }
      // The original Space result is only the server's fallback.
    } else if (action.type() == Cmd::UNDO) {
      // setCursor may precede the framework's next notification.
      const auto text = Surrounding();
      if (text) undo_.Observe(text);
      if (!text || !undo_.CanRequest(*text, output.has_preedit())) return;
      commands::Output undone;
      if (!Send(action, &undone)) return;
      if (undone.has_deletion_range() && position != CaptureTextPosition()) {
        return Fail();
      }
      Present(undone, unix_frontend::EditOrigin::kUndo);
      return;
    }
  }
  // Arm before Present: a commit or preedit can synchronously notify us.
  // A second Delay may not silently adopt an already stale selection.
  if (unix_frontend::IsDelayedCommand(action)) {
    if (output.has_result()) {
      awaiting_edit_ = !stale_target;
    } else if (request) {
      resume_target_ = std::move(request);
    } else if (!stale_target) {
      resume_target_ = EditWatch{CaptureEditTarget()};
    }
  }
  Present(output);
  if (generation == generation_ && Current() && action.has_type()) {
    Schedule(callback);
  }
}

void Bridge::Present(const commands::Output& output,
                     unix_frontend::EditOrigin origin) {
  auto* ic = Current();
  if (!ic) return;
  const auto generation = generation_;
  const bool was_panel = panel_target_.has_value();
  // Retire the binding before Commit can synchronously notify the IM.
  if (output.has_result() || output.has_deletion_range()) panel_target_.reset();
  if (output.has_deletion_range()) {
    const auto& range = output.deletion_range();
    const auto text = Surrounding();
    if (origin != unix_frontend::EditOrigin::kUndo || !text ||
        !undo_.CanApply(*text, range) ||
        (!Has(*ic, Flag::CommitStringWithCursor) &&
         range.offset() != -range.length())) {
      return Fail();
    }
    snapshot_available_ = false;
    undo_ = {};
    ic->deleteSurroundingText(range.offset(), range.length());
    if (!Current() || generation_ != generation) return;
  }
  if (output.has_result()) {
    undo_.Record(output.result(), Has(*ic, Flag::CommitStringWithCursor),
                 Surrounding());
    snapshot_available_ = false;
    expecting_commit_ = output.result().type() == commands::Result::STRING &&
                        !output.result().value().empty();
    Commit(*ic, output.result());
    if (!Current() || generation_ != generation) return;
  }
  const auto previous_mode = mode();
  const auto& status = output.status();
  if (status.has_activated()) activated_ = status.activated();
  if (status.has_mode() && status.mode() > commands::DIRECT &&
      status.mode() < commands::NUM_OF_COMPOSITIONS) {
    display_mode_ = status.mode();
  }
  const auto next =
      status.has_comeback_mode() ? status.comeback_mode() : status.mode();
  if (next > commands::DIRECT && next < commands::NUM_OF_COMPOSITIONS) {
    mode_ = next;
  }
  auto& panel = ic->inputPanel();
  mode_notice_.Reset();
  panel.reset();
  const bool starting = origin == unix_frontend::EditOrigin::kOrdinary &&
                        !has_preedit_ && !output.has_result() &&
                        !output.has_deletion_range();
  fcitx::Text lower;
  has_preedit_ = false;
  cursor_addressable_ = false;
  if (output.has_preedit()) {
    const auto text = Preedit(output, mark_pending_);
    has_preedit_ = !text.empty();
    if (starting && has_preedit_ && !private_ &&
        !restricted_composition_ &&
        SurroundingAccess::FreeForm(ic->capabilityFlags())) {
      // A client can suppress an identical report across Reset. Live
      // cursor metadata can veto inline preedit without re-reading text.
      const auto cursor = CaptureTextPosition();
      if (config::PreferPanel(preedit_mode_,
                              cursor.valid && cursor.has_selection())) {
        auto target =
            snapshot_available_ ? CaptureCandidateTarget() : std::nullopt;
        if (!target) target = CandidateTarget{cursor, std::nullopt};
        panel_target_ = PanelTarget{std::move(*target), origin};
      }
    }
    if (!panel_target_ && Has(*ic, Flag::Preedit)) {
      panel.setClientPreedit(text);
      // FillPreedit emits matching keys and surfaces during composition.
      // Converted and live preview surfaces can have a different reading
      // length. Never reinterpret their display offset as a composer index.
      const auto& segments = output.preedit().segment();
      cursor_addressable_ = std::all_of(
          segments.begin(), segments.end(), [](const auto& segment) {
            return segment.annotation() == commands::Preedit::Segment::UNDERLINE &&
                   segment.key() == segment.value();
          });
    } else {
      panel.setPreedit(text);
    }
    if (!private_ && !restricted_composition_) {
      const auto reading = show_reading_ ? unix_frontend::LiveReading(output)
                                         : std::string();
      const auto label = SurroundingAccess::FreeForm(ic->capabilityFlags())
                             ? indicator_.Label(output, UseJapaneseMenu())
                             : std::string();
      // Preserve the exact ruby text. The lower line can carry a status
      // alongside an unfocused suggestion. Choosing a candidate hides it.
      // A panel-owned preedit already displays the surface. Preserve a
      // distinct reading, but reserve the auxiliary row for status when
      // the two are byte-identical. Inline client preedit is independent.
      if (!reading.empty() &&
          (panel.preedit().empty() || panel.preedit().toString() != reading)) {
        panel.setAuxUp(fcitx::Text(reading));
        if (!label.empty()) lower.append(label, fcitx::TextFormatFlag::Bold);
      } else if (!label.empty()) {
        panel.setAuxUp(fcitx::Text(label, fcitx::TextFormatFlag::Bold));
      }
    }
  }
  const auto& window = output.candidate_window();
  if (unix_frontend::HasCoherentRows(window)) {
    // A commit or deletion may still be waiting for its first report.
    // Do not bind the new page to the application's pre-edit caret.
    active_page_.emplace();
    if (snapshot_available_) {
      if (auto target = CaptureCandidateTarget()) {
        active_page_->target = std::move(*target);
      } else {
        active_page_.reset();
      }
    }
    const bool actions = CanOfferActions(*ic);
    auto* usage = actions ? &active_page_->usage : nullptr;
    auto label = unix_frontend::LocalizeFooter(
        window,
        unix_frontend::CandidateFooter(window, actions, usage, preview_.usage),
        UseJapaneseMenu());
    if (actions) {
      auto& page = *active_page_;
      // A caret supplied only after the page was published cannot authorize
      // immediate submission. CheckCandidateTarget() rechecks this same
      // document snapshot before and after sending the command.
      if (has_preedit_ && !presenting_ && !quarantined_ &&
          page.target.context && !page.target.position.has_selection()) {
        page.suggestion_page = unix_frontend::PassiveSuggestionPage(window);
      }
      page.reading = unix_frontend::FocusedReadingPages(output);
      // Keep the candidate reading with the page-owned footer. It must be
      // revoked with that page even when there is no dictionary entry.
      if (preview_.reading && !page.reading.empty() && panel.auxUp().empty()) {
        if (!lower.empty()) lower.append("  ");
        lower.append(page.reading.front());
        if (page.reading.size() > 1) lower.append("…");
        page.reading_visible = true;
      }
    }
    const bool has_details =
        actions && (!usage->text.empty() || !active_page_->reading.empty());

    panel.setCandidateList(std::make_unique<Page>(
        output, weak_from_this(), generation_, *ic, actions, has_details,
        actions ? active_page_->suggestion_page : 0));
    if (active_page_) active_page_->list = panel.candidateList();
    const auto append_label = [](fcitx::Text& line, const std::string& text) {
      if (text.empty()) return;
      if (!line.empty()) line.append("  ");
      line.append(text);
    };
    if (actions && preview_.usage && !usage->text.empty() &&
        window.usages().delay() > 0) {
      fcitx::Text preview = lower;
      append_label(preview, label);
      ScheduleUsagePreview(window.usages().delay(), std::move(preview));
      label = unix_frontend::LocalizeFooter(
          window, unix_frontend::CandidateFooter(window, false),
          UseJapaneseMenu());
    }
    append_label(lower, label);
  }
  if (CanOfferActions(*ic)) active_page_->footer = lower;
  if (!lower.empty()) panel.setAuxDown(lower);
  if (!has_preedit_) panel_target_.reset();
  if (previous_mode != mode() && !output.has_callback() &&
      !output.has_candidate_window()) {
    ShowMode(*ic);
  }
  // Do not synthesize an empty client preedit on panel start or cancel.
  Refresh(*ic, previous_mode != mode(),
          !panel_target_ && (!was_panel || !panel.clientPreedit().empty()));
  if (Current() && generation == generation_ && !private_ &&
      !restricted_composition_ && output.has_launch_tool_mode()) {
    client_->LaunchToolWithProtoBuf(output);
  }
  if (generation == generation_ && !output.has_preedit() &&
      !output.has_callback() && output.consumed()) {
    restricted_composition_ = false;
  }
}

}  // namespace mozc::fcitx5
