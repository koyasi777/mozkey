// Copyright 2027 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QResource>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTranslator>
#include <iostream>

#include "base/system_util.h"
#include "gui/config_dialog/linux_ruby_editor.h"
#include "protocol/config.pb.h"

namespace mozc::gui {
namespace {
bool RoundTrip() {
  using config::Config;
  int changes = 0;
  LinuxRubyEditor editor(nullptr, {}, [&] { ++changes; });
  const auto spin = [&](const char* id) {
    return editor.findChild<QSpinBox*>(QString::fromLatin1(id));
  };
  auto* enable = editor.findChild<QCheckBox*>("linuxIbusRubyWindowCheckBox");
  auto* fixed = editor.findChild<QCheckBox*>("linuxRubyFixedCheckBox");
  auto* font = editor.findChild<QComboBox*>("linuxRubyFont");
  auto* weight = editor.findChild<QComboBox*>("linuxRubyWeight");
  if (!enable || !fixed || !font || !weight) return false;

  Config c;
  editor.Load(c);
  editor.Save(&c);
  if (c.ByteSizeLong() || font->isEnabled() || weight->currentData().toInt() != 600)
    return false;

  // An imported profile may use an unavailable family, nonstandard weight
  // and values beyond the editor's range. A no-op save must be byte exact.
  c.set_candidate_ruby_font_name("UnavailableLegacyFamily");
  c.set_ruby_window_font_weight(650);
  c.set_ruby_window_horizontal_padding(0xffffffffu);
  c.set_ruby_window_opacity_percent(5);
  c.set_ruby_window_fixed_offset_x(-40);
  c.set_suggest_window_font_name("Different");
  Config expected = c;
  editor.Load(c);
  editor.Save(&c);
  if (c.SerializeAsString() != expected.SerializeAsString() ||
      font->currentData().toString() != QStringLiteral("UnavailableLegacyFamily") ||
      weight->currentData().toInt() != 700 ||
      spin("linuxRubyHorizontalPadding")->value() != 40 ||
      spin("linuxRubyOpacity")->value() != 20) return false;

  changes = 0;
  enable->setChecked(true);
  if (!font->isEnabled() || !spin("linuxRubyGap")->isEnabled() ||
      spin("linuxRubyX")->isEnabled()) return false;
  font->setCurrentIndex(font->findData(QString()));
  weight->setCurrentIndex(weight->findData(800));
  spin("linuxRubyHorizontalPadding")->setValue(23);
  spin("linuxRubyVerticalPadding")->setValue(9);
  spin("linuxRubyRadius")->setValue(12);
  spin("linuxRubyGap")->setValue(27);
  spin("linuxRubyOpacity")->setValue(72);
  spin("linuxRubySize")->setValue(160);
  fixed->setChecked(true);
  if (!spin("linuxRubyX")->isEnabled() || spin("linuxRubyGap")->isEnabled())
    return false;
  spin("linuxRubyX")->setValue(7);
  spin("linuxRubyY")->setValue(93);
  spin("linuxRubyWrap")->setValue(44);
  if (changes != 13) return false;
  expected.set_linux_ibus_ruby_window(true);
  expected.set_ruby_window_font_name("");
  expected.set_ruby_window_font_weight(800);
  expected.set_ruby_window_horizontal_padding(23);
  expected.set_ruby_window_vertical_padding(9);
  expected.set_ruby_window_custom_corner_radius(12);
  expected.set_ruby_window_composition_gap(27);
  expected.set_ruby_window_opacity_percent(72);
  expected.set_ruby_window_size_percent(160);
  expected.set_ruby_window_placement_mode(Config::RUBY_WINDOW_FIXED_SCREEN);
  expected.set_ruby_window_fixed_x_percent(7);
  expected.set_ruby_window_fixed_y_percent(93);
  expected.set_ruby_window_fixed_wrap_width_percent(44);
  editor.Save(&c);
  if (c.SerializeAsString() != expected.SerializeAsString()) return false;
  editor.Load(Config{});
  editor.Load(c);
  editor.Save(&c);
  return font->currentData().toString().isEmpty() &&
         c.SerializeAsString() == expected.SerializeAsString();
}
}  // namespace
}  // namespace mozc::gui
int main(int argc, char** argv) {
  QTemporaryDir profile;
  if (!profile.isValid()) return 2;
  mozc::SystemUtil::SetUserProfileDirectory(profile.path().toStdString());
  QApplication app(argc, argv);
  Q_INIT_RESOURCE(qrc_config_dialog);
  for (const auto& path : {QStringLiteral(":/config_dialog_en.qm"),
                           QStringLiteral(":/config_dialog_ja.qm")}) {
    QTranslator translator;
    if (!translator.load(path) || !app.installTranslator(&translator)) return 2;
    const bool ok = mozc::gui::RoundTrip();
    app.removeTranslator(&translator);
    std::cout << path.toStdString() << (ok ? " PASS" : " FAIL") << std::endl;
    if (!ok) return 1;
  }
  return 0;
}
