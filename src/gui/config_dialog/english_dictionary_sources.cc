// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "gui/config_dialog/english_dictionary_sources.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QListWidget>
#include <QMessageBox>
#include <QObject>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QString>
#include <QStringList>
#include <QTableWidget>
#include <QVBoxLayout>
#include <Qt>
#include <algorithm>
#include <map>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "dictionary/english_dictionary_file.h"
#include "dictionary/english_dictionary_merge.h"
#include "dictionary/local_lexicon_file.h"
#include "protocol/commands.pb.h"

namespace mozc::gui::english_dictionary {

QString UiText(const char* japanese, const char* english) {
  return QString::fromUtf8(QLocale().language() == QLocale::Japanese
                               ? japanese : english);
}

namespace {

using Source = Config::EnglishDictionarySource;
using Entry = Config::EnglishInputException;
using Problem = dictionary::EnglishDictionaryFile::Problem;
using Decision = dictionary::EnglishMergeResult::Decision;
using Report = commands::LocalLexiconReport::EnglishSource;
using File = dictionary::LocalLexiconFile;

QLabel* Note(QWidget* parent, const QString& message) {
  auto* label = new QLabel(parent);
  label->setTextFormat(Qt::PlainText);
  label->setWordWrap(true);
  label->setText(message);
  return label;
}

QLineEdit* PathField(QWidget* parent, const QString& path = {}) {
  auto* field = new QLineEdit(path, parent);
  field->setReadOnly(true);
  field->setPlaceholderText(UiText("ファイルを選択してください", "Choose a file"));
  return field;
}

QString Path(const Source& src) {
  return QDir::fromNativeSeparators(QString::fromStdString(src.path()));
}

QString Name(const Source& src) {
  return Path(src).section(QLatin1Char('/'), -1);
}

QString ProblemText(Problem problem) {
  switch (problem) {
    case Problem::kFile:
      return UiText("ファイルが見つからないか、安全に読み込めません",
          "File not found or unsafe to read");
    case Problem::kChanged:
      return UiText("更新中", "Updating");
    case Problem::kEncoding:
      return UiText("UTF-8 ではありません", "Invalid UTF-8");
    case Problem::kFormat:
      return UiText("形式エラー", "Invalid format");
    case Problem::kLimit:
      return UiText("容量または件数の上限超過",
          "Too large or too many entries");
    case Problem::kDuplicate:
      return UiText("ファイル内に重複した打鍵列があります",
          "Duplicate input in this file");
    case Problem::kInvalid:
      return UiText("無効な規則があります", "Invalid rule");
    case Problem::kEmpty:
      return UiText("登録内容が空です", "No entries");
    default:
      return UiText("読み込みエラー", "Read error");
  }
}

QString ServerState(const Report& report) {
  switch (report.state()) {
    case Report::DISABLED:
      return UiText("無効", "Disabled");
    case Report::LOADING:
      return report.stale() ? UiText("更新中・前回分を使用中",
          "Updating, using previous version")
                            : UiText("読み込み待ち",
                                "Waiting to load");
    case Report::READY:
      return UiText("読み込み済み", "Loaded");
    case Report::READ_ERROR:
      break;
    default:
      return UiText("状態不明", "Unknown");
  }
  const std::string& code = report.problem();
  Problem problem = Problem::kNone;
  if (code == "file") problem = Problem::kFile;
  if (code == "changed") problem = Problem::kChanged;
  if (code == "encoding") problem = Problem::kEncoding;
  if (code == "format") problem = Problem::kFormat;
  if (code == "limit") problem = Problem::kLimit;
  if (code == "duplicate") problem = Problem::kDuplicate;
  if (code == "invalid") problem = Problem::kInvalid;
  if (code == "empty") problem = Problem::kEmpty;
  QString result = code == "capacity" ? UiText("統合上限超過", "Combined limit exceeded")
                                      : ProblemText(problem);
  if (report.line() != 0) {
    result += UiText("（%1行目）", " (line %1)").arg(report.line());
  }
  if (report.stale()) result += UiText("・前回分を使用中", ", using previous version");
  return result;
}

QString DecisionText(Decision decision, bool enabled) {
  if (!enabled && (decision == Decision::kAdded ||
                   decision == Decision::kReplacedPreset)) {
    return UiText("無効指定を採用", "Disabled by this rule");
  }
  switch (decision) {
    case Decision::kAdded:
      return UiText("採用", "Applied");
    case Decision::kReplacedPreset:
      return UiText("推奨より優先", "Overrides preset");
    case Decision::kInternal:
      return UiText("カスタムを優先", "Custom rule wins");
    case Decision::kSuppressed:
      return UiText("除外済み", "Excluded");
    case Decision::kEarlierFile:
      return UiText("上位のファイルを優先", "Earlier file wins");
    case Decision::kDuplicate:
      return UiText("同一規則に統合",
          "Identical rules combined");
    case Decision::kCapacity:
      return UiText("統合上限超過", "Combined limit exceeded");
  }
  return UiText("状態不明", "Unknown");
}

QString Mode(const Entry& entry) {
  return entry.behavior() == Entry::CANDIDATE_ONLY
             ? UiText("候補のみ", "Candidate only")
             : UiText("自動英字化", "Automatic");
}

QString RuleText(const QString& origin, const Entry& entry) {
  return origin + QStringLiteral(" / ") +
         QString::fromStdString(entry.preferred()) + QStringLiteral(" / ") +
         Mode(entry) +
         (entry.enabled() ? QString() : UiText("（無効）", " (disabled)"));
}

// The preview is intentionally based on the current files, not the server's
// previous good snapshots. It uses exactly the same parser and merge policy.
bool Preview(QWidget* parent, const Config& draft,
             const std::vector<Source>& sources, int selected, bool adding) {
  if (selected < 0 || selected >= static_cast<int>(sources.size()) ||
      sources.size() > dictionary::kMaxEnglishSources)
    return false;
  std::vector<std::vector<Entry>> entries(sources.size());
  std::vector<std::span<const Entry>> files(sources.size());
  int unreadable = 0;
  for (int i = 0; i < static_cast<int>(sources.size()); ++i) {
    if (i != selected && !sources[i].enabled()) continue;
    auto file = dictionary::ReadEnglishDictionaryFile(sources[i].path());
    if (file.problem != Problem::kNone) {
      if (i == selected) {
        QString message = ProblemText(file.problem);
        if (file.line) message += UiText("（%1行目）", " (line %1)").arg(file.line);
        // Untrusted paths are shown as plain text only.
        QMessageBox error(QMessageBox::Warning, UiText("外部ファイル", "External files"),
                          QString(), QMessageBox::Ok, parent);
        error.setTextFormat(Qt::PlainText);
        error.setText(message + QLatin1Char('\n') + Path(sources[i]));
        error.exec();
        return false;
      }
      ++unreadable;
      continue;
    }
    entries[i] = std::move(file.entries);
    files[i] = entries[i];
  }
  const auto result = dictionary::MergeEnglishDictionaries(draft, files);
  const auto& rows = entries[selected];
  if (result.decisions.size() != files.size() ||
      result.decisions[selected].size() != rows.size()) {
    QMessageBox::warning(parent, UiText("外部ファイル", "External files"),
                         UiText("競合を確認できませんでした。",
                             "Could not check for conflicts."));
    return false;
  }
  std::map<std::string, QStringList> others;
  for (const auto& row : rows) others.try_emplace(row.input());
  for (const auto& entry : draft.english_input_exceptions()) {
    auto it = others.find(entry.input());
    if (it != others.end()) {
      it->second << RuleText(entry.system_preset_id().empty()
                                 ? UiText("カスタム",
                                     "Custom")
                                 : UiText("推奨",
                                     "Preset"),
                             entry);
    }
  }
  for (int i = 0; i < static_cast<int>(sources.size()); ++i) {
    if (i == selected) continue;
    const QString origin = QStringLiteral("#%1 ").arg(i + 1) + Name(sources[i]);
    for (const auto& entry : entries[i]) {
      auto it = others.find(entry.input());
      if (it != others.end()) it->second << RuleText(origin, entry);
    }
  }

  QDialog dialog(parent);
  dialog.setWindowTitle(
      UiText("外部ファイルのプレビュー（読み取り専用）",
          "External file preview (read-only)"));
  dialog.resize(960, 520);
  auto* layout = new QVBoxLayout(&dialog);
  layout->addWidget(PathField(&dialog, Path(sources[selected])));
  auto* summary = Note(&dialog, {});
  layout->addWidget(summary);
  layout->addWidget(Note(
      &dialog,
      UiText("このファイルを有効にした場合の試算です。編集中の設定と現"
                     "在の原本を使います。"
                     "サーバーが使用中の前回分とは異なる場合があります。",
          "This preview uses your edits and the current files with this file "
          "enabled. The server may still be using an earlier version.")));
  auto* filter = new QHBoxLayout;
  auto* query = new QLineEdit(&dialog);
  query->setPlaceholderText(UiText("入力・優先表記・競合先を検索",
      "Search input, spelling or conflicting rules"));
  query->setClearButtonEnabled(true);
  filter->addWidget(query);
  auto* only_conflicts =
      new QCheckBox(UiText("重複・競合・除外のみ",
          "Duplicates, conflicts and exclusions only"), &dialog);
  filter->addWidget(only_conflicts);
  layout->addLayout(filter);
  auto* table = new QTableWidget(static_cast<int>(rows.size()), 6, &dialog);
  table->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table->setSelectionBehavior(QAbstractItemView::SelectRows);
  table->setAlternatingRowColors(true);
  table->setHorizontalHeaderLabels(
      {UiText("入力", "Input"), UiText("優先表記", "Preferred spelling"),
       UiText("動作", "Mode"), UiText("有効", "Enabled"), UiText("判定", "Result"),
       UiText("同じ打鍵列の規則",
           "Other rules for this input")});
  table->horizontalHeader()->setSectionResizeMode(
      QHeaderView::ResizeToContents);
  table->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Stretch);
  table->horizontalHeader()->setMaximumSectionSize(300);
  table->setWordWrap(false);
  int conflicts = 0;
  bool capacity = false;
  for (int i = 0; i < table->rowCount(); ++i) {
    const auto& entry = rows[i];
    const auto decision = result.decisions[selected][i];
    const auto& references = others.at(entry.input());
    const bool overlap =
        !references.isEmpty() || decision == Decision::kSuppressed;
    conflicts += overlap;
    capacity |= decision == Decision::kCapacity;
    const QStringList cells = {
        QString::fromStdString(entry.input()),
        QString::fromStdString(entry.preferred()),
        Mode(entry),
        entry.enabled() ? UiText("有効", "Enabled") : UiText("無効", "Disabled"),
        DecisionText(decision, entry.enabled()),
        references.join(QStringLiteral("、"))};
    for (int col = 0; col < cells.size(); ++col) {
      table->setItem(i, col, new QTableWidgetItem(cells.at(col)));
    }
    table->item(i, 0)->setData(Qt::UserRole, overlap);
  }
  layout->addWidget(table, 1);
  auto* detail = new QPlainTextEdit(&dialog);
  detail->setPlaceholderText(
      UiText("行を選択すると規則の詳細を確認できます。",
          "Select a row to see the full rules."));
  detail->setReadOnly(true);
  detail->setMaximumHeight(84);
  layout->addWidget(detail);
  QObject::connect(table, &QTableWidget::currentCellChanged, &dialog,
                   [table, detail](int row, int, int, int) {
                     QStringList cells;
                     if (row >= 0) {
                       for (int i = 0; i < table->columnCount(); ++i) {
                         if (i == 5 && table->item(row, i)->text().isEmpty())
                           break;
                         cells << table->item(row, i)->text();
                       }
                     }
                     detail->setPlainText(cells.join(QStringLiteral(" / ")));
                   });
  const auto apply_filter = [=]() {
    const QString needle = query->text().trimmed();
    for (int row = 0; row < table->rowCount(); ++row) {
      const bool match =
          (!only_conflicts->isChecked() ||
           table->item(row, 0)->data(Qt::UserRole).toBool()) &&
          (needle.isEmpty() ||
           table->item(row, 0)->text().contains(needle, Qt::CaseInsensitive) ||
           table->item(row, 1)->text().contains(needle, Qt::CaseInsensitive) ||
           table->item(row, 5)->text().contains(needle, Qt::CaseInsensitive));
      table->setRowHidden(row, !match);
    }
    table->setCurrentCell(-1, -1);
    detail->clear();
  };
  QObject::connect(query, &QLineEdit::textChanged, &dialog, apply_filter);
  QObject::connect(only_conflicts, &QCheckBox::toggled, &dialog, apply_filter);
  const bool json = Path(sources[selected])
                        .endsWith(QStringLiteral(".json"), Qt::CaseInsensitive);
  QString text =
      UiText("%1 / UTF-8　%2件　重複・競合・除外 %3件　統合後 %4 / 4096件",
          "%1 / UTF-8    Entries %2    Duplicates, conflicts or exclusions %3"
          "    Combined %4 / 4096")
          .arg(json ? QStringLiteral("JSON v1") : QStringLiteral("TSV"))
          .arg(rows.size())
          .arg(conflicts)
          .arg(result.entries.size());
  if (unreadable)
    text += UiText("　ほかの %1 ファイルは読み込めず試算対象外",
        "    Other files omitted because they could not be read (%1).")
                .arg(unreadable);
  if (result.overflow)
    text += UiText("　統合上限を超えるファイルがあります。",
        "    Some files exceed the combined limit.");
  summary->setText(text);
  auto* footer = new QDialogButtonBox(
      adding ? QDialogButtonBox::Ok | QDialogButtonBox::Cancel
             : QDialogButtonBox::Close,
      &dialog);
  if (adding) {
    auto* accept = footer->button(QDialogButtonBox::Ok);
    accept->setText(UiText("外部ファイルとして追加", "Link this file"));
    accept->setEnabled(!capacity);
    footer->button(QDialogButtonBox::Cancel)->setText(UiText("キャンセル", "Cancel"));
    QObject::connect(footer, &QDialogButtonBox::accepted, &dialog,
                     &QDialog::accept);
  } else {
    footer->button(QDialogButtonBox::Close)->setText(UiText("閉じる", "Close"));
  }
  QObject::connect(footer, &QDialogButtonBox::rejected, &dialog,
                   &QDialog::reject);
  layout->addWidget(footer);
  return dialog.exec() == QDialog::Accepted;
}

bool MatchesSource(const QString& path, const Source& source) {
  const auto normalized = [](const QString& name) {
    auto result = QDir::cleanPath(QDir::fromNativeSeparators(name));
#if defined(_WIN32) || defined(__APPLE__)
    result = result.normalized(QString::NormalizationForm_C).toCaseFolded();
#endif
    return result;
  };
  if (normalized(path) == normalized(Path(source))) return true;
  // Compare object identity too, e.g. for short paths or platform aliases.
  // Never ask Qt to resolve a path supplied by the stored configuration.
  const auto probe = [](const std::string& name) {
    return dictionary::ReadDictionaryFile(
        name, nullptr, dictionary::DictionaryFileUse::kEnglishProbe);
  };
  const auto valid = [](const File& probe) {
    return probe.state == File::kUnchanged || probe.state == File::kTooLarge;
  };
  const File target = probe(path.toStdString());
  if (!valid(target)) return false;
  const File link = probe(source.path());
#ifdef _WIN32
  constexpr int end = 4;  // Volume serial and both halves of the file ID.
#else
  constexpr int end = 3;  // Device and inode.
#endif
  return valid(link) &&
         std::equal(target.stamp.begin() + 1, target.stamp.begin() + end,
                    link.stamp.begin() + 1);
}

}  // namespace

bool IsExportTargetProtected(const QString& destination, const Config& initial,
                             const DictionaryChanges& changes,
                             const Config& saved) {
  if (initial.english_dictionary_sources().empty() && changes.sources.empty() &&
      saved.english_dictionary_sources().empty())
    return false;
  const QFileInfo target(destination);
  const QString canonical = target.canonicalFilePath();
  const auto matches = [&](const Source& source) {
    return MatchesSource(destination, source) ||
           (!canonical.isEmpty() && canonical != destination &&
            MatchesSource(canonical, source));
  };
  const auto listed = [&](const auto& sources) {
    return std::any_of(sources.begin(), sources.end(), matches);
  };
  return target.isSymLink() || listed(initial.english_dictionary_sources()) ||
         listed(changes.sources) || listed(saved.english_dictionary_sources());
}

void EditSources(QWidget* parent, const FetchReport& fetch_report,
                 const Config& draft, DictionaryChanges* changes) {
  std::vector<Source> sources = changes->sources;
  QDialog dialog(parent);
  dialog.setWindowTitle(UiText("英字表記辞書の外部ファイル",
      "External spelling dictionaries"));
  dialog.resize(980, 490);
  auto* layout = new QVBoxLayout(&dialog);
  layout->addWidget(Note(&dialog, UiText("原本は読み取り専用です。変更を確認した後、次の入力から自動反映します。"
      "内部辞書にコピーするには［インポート］を使います。\n"
      "同じ打鍵列はカスタム・除外が最優先です。次に有効なファイルを上から順に使い、"
      "最後に推奨語彙を使います。語ごとの無効指定も優先します。",
      "Mozkey reads the original files and applies verified updates from the "
      "next input. Use Import to copy rules instead.\nCustom rules and "
      "exclusions take priority, followed by enabled files in order, then "
      "presets. Disabled entries also take precedence.")));
  layout->addWidget(Note(&dialog, UiText("UTF-8 の TSV / JSON v1、最大8ファイル、各2 MiB、内部と統合して4096件まで。",
      "Use UTF-8 TSV or JSON v1. Link up to 8 files of 2 MiB each, with up to "
      "4096 entries in total including internal rules.")));
  auto* body = new QHBoxLayout;
  auto* table = new QTableWidget(0, 6, &dialog);
  table->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table->setSelectionBehavior(QAbstractItemView::SelectRows);
  table->setSelectionMode(QAbstractItemView::SingleSelection);
  table->setHorizontalHeaderLabels(
      {UiText("有効", "Enabled"), UiText("ファイル", "File"),
       UiText("件数", "Entries"), UiText("競合", "Conflicts"), UiText("状態", "Status"),
       UiText("最終反映日時", "Last applied")});
  table->horizontalHeader()->setSectionResizeMode(
      QHeaderView::ResizeToContents);
  table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
  table->horizontalHeaderItem(3)->setToolTip(UiText("保存済みの辞書で、他の規則と内容が異なる場合や除外に該当する件数です。"
      "同一の規則は含みません。",
      "Saved rules that differ from another rule for the same input or are "
      "excluded. Identical rules do not count."));
  table->setAlternatingRowColors(true);
  body->addWidget(table, 1);
  auto* buttons = new QVBoxLayout;
  auto* add = new QPushButton(UiText("追加…", "Add…"), &dialog);
  auto* preview = new QPushButton(UiText("内容・競合…", "Preview and conflicts…"), &dialog);
  auto* remove = new QPushButton(UiText("登録解除", "Unlink"), &dialog);
  auto* up = new QPushButton(UiText("上へ", "Move up"), &dialog);
  auto* down = new QPushButton(UiText("下へ", "Move down"), &dialog);
  auto* refresh = new QPushButton(UiText("状態を更新", "Refresh status"), &dialog);
  for (auto* button : {add, preview, remove, up, down, refresh}) {
    button->setAutoDefault(false);
    buttons->addWidget(button);
  }
  buttons->addStretch();
  body->addLayout(buttons);
  layout->addLayout(body, 1);
  auto* path = PathField(&dialog);
  layout->addWidget(path);
  layout->addWidget(Note(
      &dialog,
      UiText("件数・状態は保存済みの辞書についてサーバーに確認します。"
                     "［内容・競合］は現在のファイルを使った試算です。\n"
                     "登録解除しても原本は残ります。［決定］後、管理画面の［OK"
                     "］で保存してください。",
          "The server reports counts and status for saved links. Preview uses "
          "the current files.\nUnlinking keeps the original. Click Done, then "
          "OK in the editor to save.")));
  auto* footer = new QDialogButtonBox(
      QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
  footer->button(QDialogButtonBox::Ok)->setText(UiText("決定", "Done"));
  footer->button(QDialogButtonBox::Cancel)->setText(UiText("キャンセル", "Cancel"));
  layout->addWidget(footer);
  QObject::connect(footer, &QDialogButtonBox::accepted, &dialog,
                   &QDialog::accept);
  QObject::connect(footer, &QDialogButtonBox::rejected, &dialog,
                   &QDialog::reject);

  const auto selection = [&]() {
    const int i = table->currentRow();
    const int n = static_cast<int>(sources.size());
    const bool valid = i >= 0 && i < n;
    path->setText(valid ? Path(sources[i]) : QString());
    add->setEnabled(n < dictionary::kMaxEnglishSources);
    remove->setEnabled(valid);
    preview->setEnabled(valid);
    up->setEnabled(valid && i > 0);
    down->setEnabled(valid && i + 1 < n);
  };
  const auto status = [&]() {
    // A report is positional. Do not pair a stale list with new paths, order,
    // activation flags or internal conflicts.
    const QSignalBlocker block(table);
    Config saved;
    commands::LocalLexiconReport report;
    const bool received = !sources.empty() && fetch_report(&saved, &report);
    Config edited = draft;
    edited.clear_english_dictionary_sources();
    for (const auto& src : sources)
      *edited.add_english_dictionary_sources() = src;
    const bool pending =
        received && (!SameDictionary(saved, edited) ||
                     saved.enable_english_input_exceptions() !=
                         edited.enable_english_input_exceptions());
    for (int i = 0; i < table->rowCount(); ++i) {
      QString count = QStringLiteral("—"), conflicts = count, date = count;
      QString state = UiText("状態不明", "Unknown");
      if (pending) {
        state = UiText("保存後に反映", "Applies after saving");
      } else if (!draft.enable_english_input_exceptions() ||
                 !sources[i].enabled()) {
        state = UiText("無効", "Disabled");
      } else if (received &&
                 (saved.incognito_mode() || saved.presentation_mode())) {
        state = UiText("シークレット・プレゼン中は休止",
            "Paused in incognito or presentation mode");
      } else if (received &&
                 report.english_sources_size() == table->rowCount()) {
        const auto& row = report.english_sources(i);
        state = ServerState(row);
        if (row.state() == Report::READY || row.stale()) {
          count = QString::number(row.count());
          conflicts = QString::number(row.conflicts());
        }
        if (row.last_success_unix_seconds() > 0 &&
            row.last_success_unix_seconds() < 253402300800LL) {
          date = QDateTime::fromSecsSinceEpoch(row.last_success_unix_seconds())
                     .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        }
      }
      table->setItem(i, 2, new QTableWidgetItem(count));
      table->setItem(i, 3, new QTableWidgetItem(conflicts));
      table->setItem(i, 4, new QTableWidgetItem(state));
      table->setItem(i, 5, new QTableWidgetItem(date));
    }
  };
  const auto rebuild = [&](int selected) {
    const QSignalBlocker block(table);
    table->setRowCount(0);
    table->setRowCount(static_cast<int>(sources.size()));
    for (int i = 0; i < table->rowCount(); ++i) {
      auto* check = new QTableWidgetItem;
      check->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable |
                      Qt::ItemIsUserCheckable);
      check->setCheckState(sources[i].enabled() ? Qt::Checked : Qt::Unchecked);
      table->setItem(i, 0, check);
      table->setItem(i, 1, new QTableWidgetItem(Name(sources[i])));
    }
    if (!sources.empty())
      table->setCurrentCell(std::min(selected, table->rowCount() - 1), 1);
    selection();
    status();
  };
  QObject::connect(table, &QTableWidget::currentCellChanged, &dialog,
                   selection);
  QObject::connect(
      table, &QTableWidget::itemChanged, &dialog, [&](QTableWidgetItem* item) {
        const int i = item->row();
        if (item->column() != 0 || i < 0 ||
            i >= static_cast<int>(sources.size()))
          return;
        const bool enabled = item->checkState() == Qt::Checked;
        if (!enabled) {
          sources[i].set_enabled(false);
        } else {
          sources[i].clear_enabled();
          // Restore proto2 presence as well when undoing an activation change.
          for (const auto& original : draft.english_dictionary_sources()) {
            if (original.path() == sources[i].path() &&
                original.has_enabled() && original.enabled())
              sources[i].set_enabled(true);
          }
        }
        status();
      });
  QObject::connect(refresh, &QPushButton::clicked, &dialog, status);
  const auto show = [&]() {
    Preview(&dialog, draft, sources, table->currentRow(), false);
  };
  QObject::connect(preview, &QPushButton::clicked, &dialog, show);
  QObject::connect(table, &QTableWidget::cellDoubleClicked, &dialog,
                   [&](int, int col) {
                     if (col != 0) show();
                   });
  QObject::connect(add, &QPushButton::clicked, &dialog, [&]() {
    const auto paths = QFileDialog::getOpenFileNames(
        &dialog, UiText("参照する外部ファイルを選択",
            "Choose external spelling files"), {},
        QStringLiteral("TSV / JSON (*.tsv *.json *.TSV *.JSON)"), nullptr,
        QFileDialog::DontResolveSymlinks);
    for (const auto& file : paths) {
      if (sources.size() >= dictionary::kMaxEnglishSources) {
        QMessageBox::warning(
            &dialog, dialog.windowTitle(),
            UiText("登録できるファイルは最大8個です。",
                "You can link up to 8 files."));
        break;
      }
      const QString selected = QDir::fromNativeSeparators(file);
      if (std::any_of(sources.begin(), sources.end(), [&](const Source& src) {
            return MatchesSource(selected, src);
          })) {
        QMessageBox::information(
            &dialog, dialog.windowTitle(),
            UiText("登録済みのファイルをスキップしました。",
                "Skipped files already linked."));
        continue;
      }
      sources.emplace_back().set_path(selected.toStdString());
      if (!Preview(&dialog, draft, sources,
                   static_cast<int>(sources.size()) - 1, true)) {
        sources.pop_back();
      }
    }
    if (!paths.isEmpty()) rebuild(static_cast<int>(sources.size()) - 1);
  });
  QObject::connect(remove, &QPushButton::clicked, &dialog, [&]() {
    const int i = table->currentRow();
    if (i < 0 || i >= static_cast<int>(sources.size())) return;
    sources.erase(sources.begin() + i);
    rebuild(i);
  });
  const auto move = [&](int step) {
    const int i = table->currentRow();
    const int to = i + step;
    if (i < 0 || i >= static_cast<int>(sources.size()) || to < 0 ||
        to >= static_cast<int>(sources.size()))
      return;
    std::swap(sources[i], sources[to]);
    rebuild(to);
  };
  QObject::connect(up, &QPushButton::clicked, &dialog, [&]() { move(-1); });
  QObject::connect(down, &QPushButton::clicked, &dialog, [&]() { move(1); });
  rebuild(0);
  if (dialog.exec() == QDialog::Accepted) changes->sources = std::move(sources);
}

void RestoreSuppressed(QWidget* parent, const Config& draft,
                       DictionaryChanges* changes) {
  std::set<std::string> blocked(draft.suppressed_english_inputs().begin(),
                                draft.suppressed_english_inputs().end());
  blocked.insert(draft.suppressed_english_preset_ids().begin(),
                 draft.suppressed_english_preset_ids().end());
  for (const auto& row : draft.english_input_exceptions())
    blocked.erase(row.input());
  if (blocked.empty()) {
    QMessageBox::information(
        parent, UiText("除外した打鍵列", "Excluded inputs"),
        UiText("除外を解除できる打鍵列はありません。",
            "There are no excluded inputs to restore."));
    return;
  }
  QDialog dialog(parent);
  dialog.setWindowTitle(UiText("除外した打鍵列", "Excluded inputs"));
  dialog.resize(440, 420);
  auto* layout = new QVBoxLayout(&dialog);
  layout->addWidget(Note(
      &dialog, UiText("内部辞書で削除または変更した打鍵列です。除外を解除すると、"
                   "同じ打鍵列の外部ファイルや自動更新対象の推奨語彙が再び使わ"
                   "れます。",
          "These inputs were deleted or changed in the internal dictionary. "
          "Restoring them allows rules from linked files and automatically "
          "updated presets to apply again.")));
  auto* query = new QLineEdit(&dialog);
  query->setPlaceholderText(UiText("打鍵列を検索", "Search inputs"));
  layout->addWidget(query);
  auto* list = new QListWidget(&dialog);
  list->setSelectionMode(QAbstractItemView::ExtendedSelection);
  for (const auto& input : blocked)
    list->addItem(QString::fromStdString(input));
  layout->addWidget(list);
  auto* footer = new QDialogButtonBox(
      QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
  auto* accept = footer->button(QDialogButtonBox::Ok);
  accept->setText(UiText("選択した除外を解除", "Restore selected inputs"));
  footer->button(QDialogButtonBox::Cancel)->setText(UiText("キャンセル", "Cancel"));
  accept->setEnabled(false);
  layout->addWidget(footer);
  QObject::connect(list, &QListWidget::itemSelectionChanged, &dialog, [=]() {
    accept->setEnabled(!list->selectedItems().isEmpty());
  });
  QObject::connect(
      query, &QLineEdit::textChanged, &dialog, [=](const QString& text) {
        list->clearSelection();
        for (int i = 0; i < list->count(); ++i) {
          auto* item = list->item(i);
          item->setHidden(
              !item->text().contains(text.trimmed(), Qt::CaseInsensitive));
        }
      });
  QObject::connect(footer, &QDialogButtonBox::accepted, &dialog,
                   &QDialog::accept);
  QObject::connect(footer, &QDialogButtonBox::rejected, &dialog,
                   &QDialog::reject);
  if (dialog.exec() == QDialog::Accepted) {
    for (auto* item : list->selectedItems()) {
      if (!item->isHidden())
        changes->restored_inputs.insert(item->text().toStdString());
    }
  }
}

}  // namespace mozc::gui::english_dictionary
