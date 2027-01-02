// Copyright 2027 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_UNIX_FCITX5_CANDIDATE_COMPAT_H_
#define MOZC_UNIX_FCITX5_CANDIDATE_COMPAT_H_

#include <fcitx/candidatelist.h>
#include <fcitx/text.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace mozc::fcitx5::compat {

// Candidate actions were added in 5.1.10. Keep the keyboard menu and
// generation checks on older panels without adding anything to namespace
// fcitx or advertising unsupported interfaces to the host.
#if __has_include(<fcitx/candidateaction.h>)
using Action = fcitx::CandidateAction;
using Actions = fcitx::ActionableCandidateList;
using Cursor = fcitx::CursorModifiableCandidateList;
using BulkCursor = fcitx::BulkCursorCandidateList;
using List = fcitx::CandidateList;
#else
class Action {
 public:
  int id() const { return id_; }
  void setId(int id) { id_ = id; }
  const std::string& text() const { return text_; }
  void setText(std::string text) { text_ = std::move(text); }

 private:
  int id_ = 0;
  std::string text_;
};

struct Actions {
  virtual ~Actions() = default;
  virtual bool hasAction(const fcitx::CandidateWord&) const = 0;
  virtual std::vector<Action> candidateActions(
      const fcitx::CandidateWord&) const = 0;
  virtual void triggerAction(const fcitx::CandidateWord&, int) = 0;
};

struct Cursor {
  virtual void setCursorIndex(int) = 0;
};
struct BulkCursor {
  virtual int globalCursorIndex() const = 0;
  virtual void setGlobalCursorIndex(int) = 0;
};

class List : public fcitx::CandidateList {
 public:
  Actions* toActionable() const { return actions_; }
  Cursor* toCursorModifiable() const { return cursor_; }
  BulkCursor* toBulkCursor() const { return bulk_; }

 protected:
  void setActionable(Actions* actions) { actions_ = actions; }
  void setCursorModifiable(Cursor* cursor) { cursor_ = cursor; }
  void setBulkCursor(BulkCursor* bulk) { bulk_ = bulk; }

 private:
  Actions* actions_ = nullptr;
  Cursor* cursor_ = nullptr;
  BulkCursor* bulk_ = nullptr;
};
#endif

// The host can replace the panel with a foreign list at any time.
inline Actions* ActionsFor(fcitx::CandidateList& list) {
  auto* page = dynamic_cast<List*>(&list);
  return page ? page->toActionable() : nullptr;
}

// A description belongs to the display only. Never append it to the
// server's value or send it back on selection.
template <typename Base = fcitx::CandidateWord>
class AnnotatedWord : public Base {
 protected:
  void SetDisplay(std::string text, const std::string& description) {
    if constexpr (requires { this->setComment(fcitx::Text()); }) {
      if (!description.empty()) this->setComment(fcitx::Text(description));
    } else if (!description.empty()) {
      text += "  " + description;
    }
    this->setText(fcitx::Text(text));
  }
};

}  // namespace mozc::fcitx5::compat

#endif  // MOZC_UNIX_FCITX5_CANDIDATE_COMPAT_H_
