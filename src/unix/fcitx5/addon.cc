// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <fcitx-config/configuration.h>
#include <fcitx-config/option.h>
#include <fcitx/action.h>
#include <fcitx/addonfactory.h>
#include <fcitx/addoninstance.h>
#include <fcitx/addonmanager.h>
#include <fcitx/event.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/inputcontextproperty.h>
#include <fcitx/inputmethodengine.h>
#include <fcitx/inputmethodmanager.h>
#include <fcitx/instance.h>
#include <fcitx/menu.h>
#include <fcitx/statusarea.h>
#include <fcitx/userinterface.h>
#include <fcitx/userinterfacemanager.h>

#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/run_level.h"
#include "base/system_util.h"
#include "client/client.h"
#include "config/config_handler.h"
#include "config/linux_kana_layout.h"
#include "protocol/commands.pb.h"
#include "unix/fcitx5/bridge.h"
#include "unix/fcitx5/menu.h"
#include "unix/fcitx5/surrounding_access.h"

namespace mozc::fcitx5 {
namespace {

// Fcitx's settings UI can open the same installed tools as the status
// menu. This is a read-only description, not another store for IME settings.
// No input context, model output or user-supplied RawConfig supplies a URI.
class ToolConfiguration final : public fcitx::Configuration {
 public:
  ToolConfiguration() {
    const std::string executable = SystemUtil::GetToolPath();
    if (!executable.starts_with('/')) return;
    for (const auto& item : kToolItems) {
      options_.push_back(std::make_unique<fcitx::ExternalOption>(
          this, item.name, item.text.Get(), executable + " --mode=" + item.mode));
    }
  }
  const char* typeName() const override { return "MozkeyTools"; }

 private:
  std::vector<std::unique_ptr<fcitx::ExternalOption>> options_;
};

class MenuAction final : public fcitx::SimpleAction {
 public:
  using Handler = std::function<void(fcitx::InputContext*)>;
  using Checked = std::function<bool(fcitx::InputContext*)>;
  explicit MenuAction(Handler handler, Checked checked)
      : handler_(std::move(handler)), checked_(std::move(checked)) {
    setCheckable(static_cast<bool>(checked_));
  }
  bool isChecked(fcitx::InputContext* ic) const override {
    return checked_ && checked_(ic);
  }
  void activate(fcitx::InputContext* ic) override { handler_(ic); }

 private:
  Handler handler_;
  Checked checked_;
};

std::optional<ProfileRevision> CurrentProfile() {
  const auto directory = SystemUtil::GetUserProfileDirectory();
  if (directory.empty()) return std::nullopt;
  return ProfileRevision::Read(
      directory + "/config" + std::to_string(config::kConfigVersion) + ".db");
}

struct State final : fcitx::InputContextProperty {
  bool active = false;
  // Fcitx5 has no document direction hint. The candidate layout and the
  // keymap are independent of the user's choice for this input context.
  bool vertical_writing = false;
  bool manual_conversion = false;
  SurroundingAccess access;
  ModeNotice focus_notice;
  commands::CompositionMode mode = commands::HIRAGANA;
  std::shared_ptr<Bridge> bridge;
  void Deliver() {
    if (auto owner = bridge; owner && owner->valid()) {
      owner->ReceiveSurrounding(access);
    }
  }
  // This bit belongs to the focused input context, never to the engine.
  // A reset, a focus handoff or a purpose change clears it unconditionally.
  bool interrupted_reconversion = false;
  void Clear(bool interrupted = false) {
    interrupted_reconversion = interrupted;
    if (auto old = std::exchange(bridge, {})) {
      mode = old->persistent_mode();
      old->Close();
    } else {
      focus_notice.Dismiss();
    }
  }
};

class Engine final : public fcitx::InputMethodEngineV3 {
 public:
  explicit Engine(fcitx::Instance& instance) : instance_(instance) {
    if (!instance.inputContextManager().registerProperty("mozkeyState",
                                                         &states_)) {
      return;
    }
    RegisterMenu();
    updates_ = instance.watchEvent(
        fcitx::EventType::InputContextSurroundingTextUpdated,
        fcitx::EventWatcherPhase::PreInputMethod, [this](fcitx::Event& event) {
          auto& update = static_cast<fcitx::InputContextEvent&>(event);
          auto* state = Get(update);
          if (!state) return;
          state->access.Update(*update.inputContext(), state->active);
          DeliverOrAnnounce(*state, *update.inputContext());
        });
    changes_ = instance.watchEvent(
        fcitx::EventType::InputContextCapabilityChanged,
        fcitx::EventWatcherPhase::PreInputMethod, [this](fcitx::Event& event) {
          auto& change = static_cast<fcitx::CapabilityChangedEvent&>(event);
          auto* state = Get(change);
          if (!state) return;
          const auto* ic = change.inputContext();
          // newFlags() may contain requested rather than effective Preedit.
          const auto action = state->access.Capabilities(
              change.oldFlags(), *ic, state->active);
          if (action == SurroundingAccess::Change::kReset) {
            // Retain the owner across synchronous frontend notifications.
            auto ref = change.inputContext()->watch();
            auto bridge = state->bridge;
            if (state->active && bridge &&
                bridge->RestrictComposition(change.oldFlags())) {
              return;
            }
            if (ref.isValid() && state->bridge == bridge) {
              // Tear down the old session even if its panel was visible.
              // Only the confirmation belongs to the interrupted operation.
              const bool interrupted =
                  state->active && ic->hasFocus() &&
                  SurroundingAccess::PrivacyTransition(
                      change.oldFlags(), ic->capabilityFlags()) &&
                  (bridge ? bridge->OwnsReconversionConfirmation()
                          : state->interrupted_reconversion);
              state->Clear(interrupted);
            }
          } else if (action == SurroundingAccess::Change::kGrant) {
            if (state->bridge) state->bridge->GrantSurrounding();
            DeliverOrAnnounce(*state, *change.inputContext());
          }
        });
    // Key filters and other commit sources can bypass Engine::keyEvent.
    using Type = fcitx::EventType;
    for (auto type : {Type::InputContextKeyEvent,
                      Type::InputContextVirtualKeyboardEvent,
                      Type::InputContextInvokeAction,
                      Type::InputContextCommitString,
                      Type::InputContextCommitStringWithCursor}) {
      boundaries_.push_back(instance.watchEvent(
          type, fcitx::EventWatcherPhase::PreInputMethod,
          [this, type](fcitx::Event& event) {
            auto* state = Get(static_cast<fcitx::InputContextEvent&>(event));
            if (!state) return;
            if (type == Type::InputContextCommitString ||
                type == Type::InputContextCommitStringWithCursor) {
              state->access.Discard();
              if (auto bridge = state->bridge) return bridge->ObserveCommit();
            } else {
              state->access.CancelPending();
            }
            if (!state->bridge) state->focus_notice.Dismiss();
          }));
    }
  }

  const fcitx::Configuration* getConfig() const override {
    return RunLevel::GetRunLevel(RunLevel::CLIENT) == RunLevel::NORMAL
               ? &tools_
               : nullptr;
  }

  void reloadConfig() override { announce_profile_.reset(); }

  void activate(const fcitx::InputMethodEntry&,
                fcitx::InputContextEvent& event) override {
    if (auto* state = Get(event)) {
      auto ref = event.inputContext()->watch();
      state->Clear();
      if (!ref.isValid()) return;
      state->active = true;
      if (menu_action_.id()) {
        event.inputContext()->statusArea().addAction(
            fcitx::StatusGroup::InputMethod, &menu_action_);
      }
      // Never create a client or start the converter just to display a label.
      if (ref.isValid() && state->active && !state->bridge &&
          announce_profile_) {
        state->focus_notice.ArmFocus();
        DeliverOrAnnounce(*state, *event.inputContext());
      }
    }
  }
  void deactivate(const fcitx::InputMethodEntry&,
                  fcitx::InputContextEvent& event) override {
    if (auto* state = Get(event)) {
      state->active = false;
      state->manual_conversion = false;
      state->access.Discard();
      state->Clear();
    }
  }
  void reset(const fcitx::InputMethodEntry&,
             fcitx::InputContextEvent& event) override {
    if (auto* state = Get(event)) {
      state->access.Discard();
      state->Clear();
    }
  }

  void keyEvent(const fcitx::InputMethodEntry&,
                fcitx::KeyEvent& event) override {
    auto* ic = event.inputContext();
    if (!ic) return;
    const auto dispatch = ++key_dispatch_;
    auto ref = ic->watch();
    auto bridge = Resolve(ic, !event.isRelease());
    std::optional<unsigned int> fresh_caret;
    if (!bridge || !bridge->Key(event, &fresh_caret)) return;
    event.filterAndAccept();
    if (!fresh_caret || bridge->valid()) return;

    // This key was never sent. Closing the old panel and creating a new
    // session can each dispatch another event. A different owner, purpose,
    // selection or focus must never inherit this key.
    const auto owns_caret = [&](const std::shared_ptr<Bridge>& owner) {
      if (dispatch != key_dispatch_ || !ref.isValid() || !ic->hasFocus()) {
        return false;
      }
      const auto* state = ActiveState(ic);
      if (!state || state->bridge != owner ||
          !SurroundingAccess::FreeForm(ic->capabilityFlags()) ||
          !SurroundingAccess::MayRead(ic->capabilityFlags())) {
        return false;
      }
      const auto& text = ic->surroundingText();
      return text.isValid() && text.cursor() == *fresh_caret &&
             text.anchor() == *fresh_caret;
    };
    if (!owns_caret(bridge)) return;
    auto fresh = Resolve(ic, true);
    if (fresh && fresh != bridge && owns_caret(fresh)) {
      // Never forward a second time, even on transport failure.
      fresh->Key(event);
    }
  }

  void invokeActionImpl(const fcitx::InputMethodEntry&,
                        fcitx::InvokeActionEvent& event) override {
    // Fcitx's default action commits clientPreedit, even on a context menu
    // request. Only the active Mozkey session may change this composition.
    if (auto bridge = Resolve(event.inputContext(), false)) {
      event.filter();
      if (event.action() == fcitx::InvokeActionEvent::Action::LeftClick) {
        bridge->MoveCursor(event.cursor());
      }
    }
  }

  std::string subMode(const fcitx::InputMethodEntry&,
                      fcitx::InputContext& ic) override {
    const auto* item = CurrentMode(&ic);
    return item ? item->text.Get() : "";
  }
  std::string subModeLabelImpl(const fcitx::InputMethodEntry&,
                               fcitx::InputContext& ic) override {
    const auto* item = CurrentMode(&ic);
    return item ? item->label : "";
  }

 private:
  void DeliverOrAnnounce(State& state, fcitx::InputContext& ic) {
    if (state.bridge) return state.Deliver();
    if (!state.active) return;
    if (state.focus_notice.pending() && state.access.ready() &&
        announce_profile_ && announce_profile_ != CurrentProfile()) {
      announce_profile_.reset();
    }
    state.focus_notice.Observe(ic, instance_.eventLoop(), state.mode,
                               state.access, announce_profile_.has_value());
  }

  // A UI query must never resolve a new client or consume surrounding access.
  State* ActiveState(fcitx::InputContext* ic) {
    if (!ic || !states_.registered() || Bridge::Blocked(*ic)) return nullptr;
    auto* state = ic->propertyFor(&states_);
    return state && state->active ? state : nullptr;
  }
  const ModeItem* CurrentMode(fcitx::InputContext* ic) {
    const auto* state = ActiveState(ic);
    if (!state) return nullptr;
    return FindMode(state->bridge ? state->bridge->mode() : state->mode);
  }
  std::shared_ptr<Bridge> Resolve(fcitx::InputContext* ic, bool create) {
    if (!ic || !ic->hasFocus()) return {};
    auto* state = ActiveState(ic);
    if (!state) return {};
    state->access.CancelPending();
    if (!state->bridge || !state->bridge->valid()) {
      if (!create) return {};
      if (!state->bridge) {
        auto ref = ic->watch();
        state->focus_notice.Dismiss();
        if (!ref.isValid() || !ic->hasFocus() || ActiveState(ic) != state ||
            state->bridge) {
          return {};
        }
      }
      // A failed RPC or a stale panel can retire this bridge without an
      // Engine::reset. Carry the acknowledged mode and at most a refusal
      // for an interrupted reconversion. State::Clear drops both the old
      // bridge and the refusal on reset or loss of focus.
      if (state->bridge) {
        state->mode = state->bridge->persistent_mode();
        state->interrupted_reconversion =
            state->bridge->OwnsReconversionConfirmation();
      }
      const auto& group = instance_.inputMethodManager().currentGroup();
      auto layout = group.layoutFor("mozkey");
      if (layout.empty() || layout == "default") layout = group.defaultLayout();
      if (revision_ == std::numeric_limits<int32_t>::max()) revision_ = 0;
      // Keep only the revision of a profile which opted in. Never retain
      // input, the previous context's mode, or a copy of the profile here.
      announce_profile_.reset();
      const auto profile = CurrentProfile();
      state->bridge = std::make_shared<Bridge>(
          *ic, instance_.eventLoop(), client::ClientFactory::NewClient(),
          ++revision_, config::IsJapaneseKanaLayout(layout),
          state->mode);
      if (profile && state->bridge->announce_on_focus() &&
          profile == CurrentProfile()) {
        announce_profile_ = profile;
      }
      state->bridge->SetVerticalWriting(state->vertical_writing);
      state->bridge->SetManualConversion(state->manual_conversion);
      // Do not create a client just for the notice. The first subsequent
      // request restores the fixed refusal before delivering a new report.
      // An authorized, unselected caret can thus dismiss it immediately.
      if (std::exchange(state->interrupted_reconversion, false)) {
        auto ref = ic->watch();
        auto bridge = state->bridge;
        bridge->RestoreReconversionNotice();
        if (!ref.isValid() || state->bridge != bridge) return {};
      }
      state->Deliver();
    }
    return state->bridge;
  }
  void RegisterMenu() {
    auto& ui = instance_.userInterfaceManager();
    if (!ui.registerAction("mozkey-menu", &menu_action_)) return;
    menu_action_.setShortText("Mozkey");
    menu_action_.setMenu(&menu_);
    auto add = [&](const char* name, MenuText text, MenuAction::Handler handler,
                   MenuAction::Checked checked = {}) {
      auto action = std::make_unique<MenuAction>(std::move(handler),
                                                 std::move(checked));
      action->setShortText(text.Get());
      if (ui.registerAction(name, action.get())) {
        menu_.addAction(action.get());
        actions_.push_back(std::move(action));
      }
    };
    for (const auto& item : kModeItems) {
      add(item.name, item.text,
          [this, target = item.mode](fcitx::InputContext* ic) {
            if (auto bridge = Resolve(ic, true)) bridge->SwitchMode(target);
          },
          [this, target = item.mode](fcitx::InputContext* ic) {
            const auto* current = CurrentMode(ic);
            return current && current->mode == target;
          });
    }
    add("mozkey-manual-conversion", kManualConversion,
        [this](fcitx::InputContext* ic) {
          auto* state = ActiveState(ic);
          if (!state || !ic->hasFocus()) return;
          state->manual_conversion = !state->manual_conversion;
          if (state->bridge) {
            state->bridge->SetManualConversion(state->manual_conversion);
          }
          ic->updateUserInterface(fcitx::UserInterfaceComponent::StatusArea);
        },
        [this](fcitx::InputContext* ic) {
          const auto* state = ActiveState(ic);
          return state && state->manual_conversion;
        });
    add("mozkey-vertical-writing", kVerticalWriting,
        [this](fcitx::InputContext* ic) {
          auto* state = ActiveState(ic);
          if (!state || !ic->hasFocus()) return;
          state->vertical_writing = !state->vertical_writing;
          if (state->bridge) {
            state->bridge->SetVerticalWriting(state->vertical_writing);
          }
          ic->updateUserInterface(fcitx::UserInterfaceComponent::StatusArea);
        },
        [this](fcitx::InputContext* ic) {
          const auto* state = ActiveState(ic);
          return state && state->vertical_writing;
        });
    for (const auto& item : kToolItems) {
      add(item.name, item.text,
          [this, mode = item.mode](fcitx::InputContext* ic) {
            const auto* state = ActiveState(ic);
            if (!state || !ic->hasFocus() ||
                (state->bridge && state->bridge->restricted_composition()) ||
                ic->capabilityFlags().test(fcitx::CapabilityFlag::Sensitive)) {
              return;
            }
            // A tool launch must not resolve a bridge, start a conversion
            // server or consume an outstanding surrounding-text grant.
            client::ClientFactory::NewClient()->LaunchTool(mode, "");
          });
    }
  }
  State* Get(fcitx::InputContextEvent& event) {
    if (!states_.registered() || !event.inputContext()) return nullptr;
    return event.inputContext()->propertyFor(&states_);
  }
  fcitx::Instance& instance_;
  ToolConfiguration tools_;
  fcitx::SimpleInputContextPropertyFactory<State> states_;
  using Watch = std::unique_ptr<fcitx::HandlerTableEntry<fcitx::EventHandler>>;
  Watch changes_;
  Watch updates_;
  std::vector<Watch> boundaries_;
  std::vector<std::unique_ptr<MenuAction>> actions_;
  fcitx::Menu menu_;
  fcitx::SimpleAction menu_action_;
  std::optional<ProfileRevision> announce_profile_;
  uint64_t key_dispatch_ = 0;
  int32_t revision_ = 0;
};
}  // namespace

class Factory final : public fcitx::AddonFactory {
 public:
  fcitx::AddonInstance* create(fcitx::AddonManager* manager) override {
    return new Engine(*manager->instance());
  }
};
}  // namespace mozc::fcitx5

#ifdef FCITX_ADDON_FACTORY_V2
FCITX_ADDON_FACTORY_V2(mozkey, mozc::fcitx5::Factory)
#else
FCITX_ADDON_FACTORY(mozc::fcitx5::Factory)
#endif
