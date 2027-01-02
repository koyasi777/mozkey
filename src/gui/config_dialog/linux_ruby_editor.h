// Copyright 2027 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_GUI_CONFIG_DIALOG_LINUX_RUBY_EDITOR_H_
#define MOZC_GUI_CONFIG_DIALOG_LINUX_RUBY_EDITOR_H_

#include <QWidget>
#include <cstdint>
#include <functional>
#include <vector>

#include "protocol/config.pb.h"

class QCheckBox;
class QComboBox;
class QSpinBox;

namespace mozc::gui {

// Settings owned by the IBus Qt reading window. Framework panel text,
// selected-clause readings and usage previews have separate lifetimes.
class LinuxRubyEditor final : public QWidget {
 public:
  LinuxRubyEditor(QWidget* parent, const QString& help,
                  const std::function<void()>& changed);
  void Load(const config::Config& config);
  void Save(config::Config* config) const;

 private:
  struct Field {
    QSpinBox* spin;
    uint32_t (config::Config::*get)() const;
    void (config::Config::*set)(uint32_t);
    uint32_t DisplayValue(const config::Config& config) const;
  };
  QCheckBox* enabled_;
  QCheckBox* fixed_;
  QComboBox* font_;
  QComboBox* weight_;
  std::vector<Field> fields_;
};

}  // namespace mozc::gui
#endif  // MOZC_GUI_CONFIG_DIALOG_LINUX_RUBY_EDITOR_H_
