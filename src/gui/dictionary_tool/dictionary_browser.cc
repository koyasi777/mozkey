// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "gui/dictionary_tool/dictionary_tool.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"

#include <QAbstractTableModel>
#include <QAction>
#include <QKeySequence>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QActionGroup>
#include <QCheckBox>
#include <QDateTime>
#include <QDir>
#include <QKeyEvent>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QProcess>
#include <QShortcut>
#include <QStyle>
#include <QTableWidget>
#include <QStyledItemDelegate>
#include <QToolBar>
#include <QToolButton>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>

#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
#include <QPersistentModelIndex>
#include <QThread>

#include "client/client.h"
#endif

#include "base/system_util.h"
#include "config/local_lexicon_config.h"
#include "dictionary/dictionary_text.h"
#include "dictionary/lexicon_tsv.h"
#include "dictionary/local_lexicon_file.h"
#include "engine/pinned_candidate_store.h"
#include "gui/base/entry_behavior.h"
#include "gui/config_dialog/combobox_delegate.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace mozc::gui {
namespace {
using entry_behavior::Label;
using Policy = user_dictionary::EntryPolicy;
using Word = user_dictionary::UserDictionary::Entry;
using Pins = engine::PinnedCandidateStore;

QString Fold(QString s) {
  if (s.isEmpty()) return s;
  s = s.normalized(QString::NormalizationForm_KC).toCaseFolded();
  for (int i = 0; i < s.size(); ++i) {
    const auto c = s.at(i).unicode();
    if (c >= 0x30a1 && c <= 0x30f6) s[i] = QChar(static_cast<ushort>(c - 0x60));
  }
  return s;
}

template <typename Cell>
bool MatchText(const QString& query, const Cell& cell, int comment) {
  return query.isEmpty() || Fold(cell(0)).contains(query) ||
         Fold(cell(1)).contains(query) || Fold(cell(comment)).contains(query);
}

struct Row {
  const Word* entry;
  int source;
  int index;
  Policy policy;
};
struct Source {
  QString name;
  QString details;
  uint64_t local_id = 0;
  std::string file_id;
  bool active = true;
};

// The table borrows the open editor's proto and the selected file snapshots.
// No table items or normalized search strings are retained per cell.
class WordModel final : public QAbstractTableModel {
 public:
  std::vector<Source> sources;
  std::vector<dictionary::DictionaryText> files;
  std::vector<Row> rows;
  QStringList titles = {Label("Reading", "よみ"), Label("Word", "単語"),
      Label("POS", "品詞"), Label("Behavior", "変換時の扱い"),
      Label("Comment", "コメント"), Label("Dictionary", "辞書")};
  void clear() {
    beginResetModel();
    rows.clear();
    files.clear();
    sources.clear();
  }
  bool all = false;
  void publish() { endResetModel(); }
  int rowCount(const QModelIndex& p = {}) const override {
    return p.isValid() ? 0 : static_cast<int>(rows.size());
  }
  int columnCount(const QModelIndex& p = {}) const override {
    return p.isValid() ? 0 : (all ? 6 : 5);
  }
  QVariant headerData(int i, Qt::Orientation o, int role) const override {
    if (role == Qt::DisplayRole && o == Qt::Horizontal && i >= 0 && i < columnCount()) return titles.at(i);
    return QAbstractTableModel::headerData(i, o, role);
  }
  QVariant data(const QModelIndex& i, int role) const override {
    if (!i.isValid() || i.row() >= rowCount()) return {};
    const Row& r = rows[i.row()];
    const auto& e = *r.entry;
    if (role == Qt::ToolTipRole) {
      const auto value = i.data(Qt::DisplayRole).toString().toHtmlEscaped();
      return value + QStringLiteral("\n") + sources[r.source].details.toHtmlEscaped() +
             Label("  Row ", "  行 ") + QString::number(r.index + 1);
    }
    if (role != Qt::DisplayRole) return {};
    switch (i.column()) {
      case 0: return QString::fromStdString(e.key());
      case 1: return QString::fromStdString(e.value());
      case 2: {
        const auto pos = dictionary::UserPos::GetStringPosType(user_dictionary::GrammarOf(e));
        return QString::fromUtf8(pos.data(), static_cast<int>(pos.size()));
      }
      case 3: return entry_behavior::Policies().at(static_cast<int>(r.policy));
      case 4: return QString::fromStdString(e.comment());
      case 5: return sources[r.source].name;
      default: return {};
    }
  }
};

class Search final : public QSortFilterProxyModel {
 public:
  explicit Search(WordModel* words) : words_(words) { setSourceModel(words); }
  void apply(QString q, QString grammar, int behavior) {
    // A search in one dictionary only highlights matches. Do not rebuild
    // the entire proxy mapping on each keystroke while its filters are equal.
    q = Fold(q.trimmed());
    if (query_ == q && grammar_ == grammar && behavior_ == behavior) return;
    query_ = std::move(q);
    grammar_ = std::move(grammar);
    behavior_ = behavior;
    invalidate();
  }
 protected:
  bool filterAcceptsRow(int r, const QModelIndex&) const override {
    if (behavior_ >= 0 && static_cast<int>(words_->rows[r].policy) != behavior_) return false;
    const auto cell = [&](int c) { return words_->index(r, c).data().toString(); };
    if (!grammar_.isEmpty() && grammar_ != cell(2)) return false;
    return MatchText(query_, cell, 4);
  }
 private:
  const WordModel* words_;
  QString query_, grammar_;
  int behavior_ = -1;
};

using Report = commands::LocalLexiconReport;
using Change = config::LexiconChange;
QString StatusText(const Report::Entry& entry) {
  QString text;
  switch (entry.state()) {
    case Report::PENDING_READ: return Label("Loading…", "読み込み中");
    case Report::LOADED: return Label("Loaded", "読み込み済み");
    case Report::EMPTY_SOURCE: return Label("Empty dictionary", "空の辞書");
    case Report::UNAVAILABLE_SOURCE:
      return Label("Missing or unsafe to open", "ファイルなし・安全に開けません");
    case Report::RETRY_READ: text = Label("Retrying read", "再読み込み待ち"); break;
    case Report::OVER_LIMIT: text = Label("File exceeds 8 MiB", "ファイルが8 MiB超"); break;
    case Report::TOTAL_LIMIT:
      return Label("Reduce enabled files to 8 MiB, 100,000 rows and 100,000 forms combined.",
                  "外部ファイルを全休止中。合計8 MiB・10万行・10万語形以内に減らしてください");
    case Report::INVALID_DATA:
      text = Label("Check TSV, POS or limits", "列数・品詞・扱い・上限を確認");
      break;
    case Report::PAUSED_BY_CONFIG: return Label("Paused by settings", "設定により休止中");
    default: return Label("Unknown", "状態不明");
  }
  if (entry.using_previous()) text += Label(" (using previous)", "（旧版を使用中）");
  return text;
}

// Like the Roman table editor: retain selection semantics, paint a frame
// around the current hit only. POS and policy keep their original editors.
template <typename Base>
class ResultDelegate final : public Base {
 public:
  ResultDelegate(QTableView* table, QLineEdit* query)
      : Base(table), table_(table), query_(query) {}

  void paint(QPainter* painter, const QStyleOptionViewItem& option,
             const QModelIndex& index) const override {
    if (query_->text().isEmpty() || index.row() != table_->currentIndex().row() ||
        !table_->property("currentSearchHit").toBool()) {
      Base::paint(painter, option, index);
      return;
    }
    QStyleOptionViewItem plain(option);
    plain.state &= ~QStyle::State_Selected;
    Base::paint(painter, plain, index);
    QColor accent = option.palette.color(QPalette::Highlight);
    if (option.palette.color(QPalette::Base).lightness() < 128)
      accent = accent.lighter(200);
    painter->save();
    QPen pen(accent);
    pen.setWidth(2);
    pen.setCosmetic(true);
    painter->setPen(pen);
    const auto r = option.rect;
    const int top = r.top() + 1;
    const int bottom = r.bottom() - 1;
    painter->drawLine(r.left(), top, r.right(), top);
    painter->drawLine(r.left(), bottom, r.right(), bottom);
    // Behavior is moved before Comment in the editable table.
    const int visual = table_->horizontalHeader()->visualIndex(index.column());
    if (visual == 0)
      painter->drawLine(r.left() + 1, top, r.left() + 1, bottom);
    if (visual == index.model()->columnCount() - 1)
      painter->drawLine(r.right() - 1, top, r.right() - 1, bottom);
    painter->restore();
  }

 private:
  QTableView* table_;
  QLineEdit* query_;
};

QString FilePath(const config::Config& cfg, const std::string& id) {
  const auto* rule = config::LexiconRule(cfg, id);
  if (rule && !rule->file_path().empty())
    return QString::fromStdString(rule->file_path());
  const QDir profile(QString::fromStdString(SystemUtil::GetUserProfileDirectory()));
  return QDir::toNativeSeparators(profile.filePath(
      QString::fromStdString("lexicon-" + id + ".tsv")));
}

// Called only from an explicit click. Revalidate the local file before
// revealing its directory, and never open a URL or execute the file.
[[maybe_unused]] bool RevealFolder(const QString& path) {
  if (dictionary::ReadDictionaryFile(path.toStdString()).state !=
      dictionary::LocalLexiconFile::kRead) return false;
#ifdef _WIN32
  wchar_t windows[MAX_PATH];
  const auto size = ::GetSystemWindowsDirectoryW(windows, MAX_PATH);
  if (!size || size >= MAX_PATH) return false;
  const auto folder = QDir::toNativeSeparators(
      QDir::fromNativeSeparators(path).section('/', 0, -2) + '/');
  return QProcess::startDetached(QString::fromWCharArray(windows) +
      QStringLiteral("\\explorer.exe"), QStringList{folder});
#elif defined(__APPLE__)
  return QProcess::startDetached(QStringLiteral("/usr/bin/open"),
                                 QStringList{QStringLiteral("-R"), path});
#else
  return false;
#endif
}
}  // namespace

// The left lists are deliberately separate. Only internal rows have numeric
// IDs, can be MoveTo targets, or count towards the user dictionary limit.
class DictionaryTool::Browser final : public QObject {
 public:
  explicit Browser(DictionaryTool* tool, const QStringList& grammars)
      : QObject(tool), owner(tool), editor(tool->dic_content_),
        files(new QListWidget(tool->sidebar)), view(new QTableView(tool->wordPanel)),
        query(new QLineEdit(tool->wordPanel)), search(&model) {
    auto* left = tool->sourceLayout;
    left->setContentsMargins(4, 6, 4, 4);
    left->insertWidget(0, new QLabel(Label("User dictionaries", "ユーザー辞書")));
    left->addWidget(new QLabel(Label("Linked files", "外部ファイル")));
    left->addWidget(files, 1);
    left->setStretch(1, 2);
    files->setAccessibleName(Label("Linked files", "外部ファイル"));
    files->setContextMenuPolicy(Qt::CustomContextMenu);
    auto* add = new QPushButton(Label("Link a file…", "外部ファイルを追加…"));
    left->addWidget(add);
    connect(add, &QPushButton::clicked, this,
            [this] { owner->OpenDictionaryFile(FileUse::kLink); });
    connect(files, &QListWidget::currentRowChanged, this, [this](int row) {
      if (row >= 0 && available && files->item(row)) {
        const auto id = files->item(row)->data(Qt::UserRole).toString().toStdString();
        // Never delete the list item from inside its own selection signal.
        config::Config latest;
        Report updated;
        const bool ok = owner->client_->GetLocalLexiconReport(&latest, &updated);
        if (!ok || latest.SerializeAsString() != cfg.SerializeAsString()) {
          QTimer::singleShot(0, this, [this, id] {
            const auto* item = files->currentItem();
            if (item && item->data(Qt::UserRole).toString().toStdString() == id) Show(id);
          });
          return;
        }
        reported = ok;
        report = std::move(updated);
        Show(id, false);
      }
    });
    connect(files, &QListWidget::customContextMenuRequested, this, [this](QPoint pos) {
      auto* item = files->itemAt(pos);
      if (!item || !available) return;
      const auto id = item->data(Qt::UserRole).toString().toStdString();
      files->setCurrentItem(item);
      if (current != id) return;
      QMenu menu(owner);
      auto* use = menu.addAction(enabled->text());
      use->setCheckable(true);
      use->setChecked(enabled->isChecked());
      auto* remove = menu.addAction(unlink->text());
      auto* choice = menu.exec(files->viewport()->mapToGlobal(pos));
      if (choice == use) enabled->click();
      if (choice == remove) unlink->click();
    });

    all = new QPushButton(Label("Search all", "一括検索"), tool);
    all->setFlat(true);
    all->setCheckable(true);
    all->setToolTip(Label("Search internal dictionaries and enabled files",
                          "内部辞書と有効な外部ファイルをまとめて検索します"));
    tool->toolbar_->addWidget(all);
    connect(all, &QPushButton::clicked, this, [this](bool on) {
      if (on) Show({});
      else ReturnToSource();
      FocusQuery();
    });
    auto* find = new QShortcut(QKeySequence(QKeySequence::Find), tool);
    connect(find, &QShortcut::activated, this, [this] {
      if (all->isChecked()) ReturnToSource();
      FocusQuery();
    });
    auto* across = new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_F), tool);
    connect(across, &QShortcut::activated, this, [this] {
      if (!all->isChecked()) Show({});
      FocusQuery();
    });
    auto* menu = tool->dic_menu_;
    menu->addSeparator();
    connect(menu->addAction(add->text()), &QAction::triggered, add, &QPushButton::click);
    connect(menu->addAction(Label("Refresh linked files", "外部ファイルの一覧を更新")),
            &QAction::triggered, this, [this] {
      if (browsing) Show(current);
      else ReadCatalog();
    });
#if !defined(_WIN32) && !defined(__APPLE__) && \
    !(defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS))
    add->setEnabled(false);
#endif

    auto* layout = tool->wordLayout;
    layout->setContentsMargins(5, 6, 6, 4);
    auto* bar = new QHBoxLayout;
    query->setClearButtonEnabled(true);
    query->setToolTip(Label("Reading, word or comment. Enter / Shift+Enter to move. Esc to clear.",
                            "よみ・単語・コメントを検索します。Enter で次へ、Shift+Enter で前へ、Esc で条件を解除します。"));
    query->setMinimumWidth(100);
    query->installEventFilter(this);
    query->setAccessibleName(Label("Search words", "単語を検索"));
    bar->addWidget(query, 1);
    auto* filters = new QToolButton;
    filters->setText(Label("Filter", "絞り込み"));
    auto* filter_menu = new QMenu(filters);
    filters->setMenu(filter_menu);
    filters->setPopupMode(QToolButton::InstantPopup);
    filters->setCheckable(true);
    auto* grammar = filter_menu->addMenu(Label("POS", "品詞"));
    auto* behavior = filter_menu->addMenu(Label("Behavior", "変換時の扱い"));
    const auto choices = [this, filters](QMenu* parent, const QStringList& labels, bool pos) {
      auto* actions = new QActionGroup(parent);
      for (int i = -1; i < labels.size(); ++i) {
        auto* a = parent->addAction(i < 0 ? Label("All", "すべて") : labels.at(i));
        actions->addAction(a);
        a->setCheckable(true);
        a->setChecked(i < 0);
        if (i < 0) (pos ? reset_pos : reset_policy) = a;
        connect(a, &QAction::triggered, this, [this, filters, a, pos, i] {
          if (pos) pos_filter = i < 0 ? QString() : a->text();
          else policy_filter = i;
          filters->setChecked(!pos_filter.isEmpty() || policy_filter >= 0);
          Filter(true);
        });
      }
    };
    choices(grammar, grammars, true);
    choices(behavior, entry_behavior::Policies(), false);
    filter_button = filters;
    bar->addWidget(filters);
    previous = new QPushButton(Label("Previous", "前へ"));
    next_hit = new QPushButton(Label("Next", "次へ"));
    bar->addWidget(previous);
    bar->addWidget(next_hit);
    counter = new QLabel;
    bar->addWidget(counter);
    connect(previous, &QPushButton::clicked, this, [this] { Navigate(-1); });
    connect(next_hit, &QPushButton::clicked, this, [this] { Navigate(1); });
    connect(query, &QLineEdit::returnPressed, this, [this] { Navigate(1); });
    delay.setSingleShot(true);
    connect(query, &QLineEdit::textChanged, this, [this] {
      locate_first = true;
      delay.start(160);
    });
    connect(&delay, &QTimer::timeout, this, [this] { Filter(locate_first); });
    bar->addWidget(tool->new_word_button_);
    bar->addWidget(tool->delete_word_button_);
    copy = new QPushButton(Label("Copy rows", "選択行をコピー"));
    bar->addWidget(copy);
    connect(copy, &QPushButton::clicked, this, [this] { CopyRows(); });
    layout->insertLayout(0, bar);

    editor->setItemDelegate(new ResultDelegate<QStyledItemDelegate>(editor, query));
    for (int col : {2, 4}) {
      auto* delegate = new ResultDelegate<ComboBoxDelegate>(editor, query);
      delegate->SetItemList(col == 2 ? grammars : entry_behavior::Policies());
      editor->setItemDelegateForColumn(col, delegate);
    }
    view->setModel(&search);
    view->setItemDelegate(new ResultDelegate<QStyledItemDelegate>(view, query));
    view->setSelectionBehavior(QAbstractItemView::SelectRows);
    view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view->setAlternatingRowColors(true);
    view->setWordWrap(false);
    view->verticalHeader()->hide();
    view->horizontalHeader()->setDefaultSectionSize(128);
    view->horizontalHeader()->setMinimumSectionSize(78);
    view->setColumnWidth(2, 110);
    view->setColumnWidth(3, 144);
    view->horizontalHeader()->setStretchLastSection(true);
    view->horizontalHeader()->setSortIndicator(-1, Qt::AscendingOrder);
    view->setSortingEnabled(true);
    connect(view->horizontalHeader(), &QHeaderView::sortIndicatorChanged, this, [this] {
      if (browsing && !model.all && Filtered()) {
        IndexFile();
        Count();
      }
    });
    layout->addWidget(view, 1);
    connect(view->selectionModel(), &QItemSelectionModel::selectionChanged,
            this, [this] { UpdateButtons(); });
    for (QTableView* table : {static_cast<QTableView*>(editor), view}) {
      connect(table->selectionModel(), &QItemSelectionModel::currentRowChanged,
              this, [this] { Count(); });
      table->installEventFilter(this);
    }
    SetupFooter();
    ReadCatalog(/*initial=*/true);
    Edit();
  }

  void ResetSearch() {
    delay.stop();
    QSignalBlocker blocked(query);
    query->clear();
    pos_filter.clear();
    policy_filter = -1;
    reset_pos->setChecked(true);
    reset_policy->setChecked(true);
    filter_button->setChecked(false);
    Filter(false);
  }

  void Edited() {
    if (browsing) return;
    if (Filtered() || hidden_rows) delay.start(160);
    else Count();
  }

  void Edit() {
    pending.stop();
    browsing = false;
    current.clear();
    QSignalBlocker block(files);
    files->setCurrentRow(-1);
    if (!model.sources.empty()) {
      model.clear();
      model.publish();
    }
    pins.reset();
    all->setChecked(false);
    view->hide();
    footer->hide();
    copy->hide();
    editor->show();
    owner->new_word_button_->show();
    owner->delete_word_button_->show();
    query->setPlaceholderText(Label("Search this dictionary", "この辞書を検索"));
    ResetSearch();
  }

  void Show(std::string id, bool refresh = true) {
    pending.stop();
    const bool across = id.empty();
    const bool keep = browsing && current == id;
    const auto text = query->text();
    if (across && !keep) {
      last_internal = owner->current_dic_id_;
      last_file = current;
    }
    if (!browsing) {
      if (editor->isAncestorOf(QApplication::focusWidget())) query->setFocus();
      const QSignalBlocker block(owner->dic_list_);
      owner->dic_list_->setCurrentRow(-1);
      owner->OnDictionarySelectionChanged();
    }
    if (refresh) ReadCatalog();
    const QSignalBlocker block(files);
    int selected = -1;
    if (!across) {
      for (int i = 0; i < files->count(); ++i) {
        if (files->item(i)->data(Qt::UserRole).toString().toStdString() == id) {
          selected = i;
          break;
        }
      }
      if (selected < 0) {
        Edit();
        if (owner->dic_list_->count()) owner->dic_list_->setCurrentRow(0);
        if (!available) Warn();
        return;
      }
    }
    files->setCurrentRow(selected);
    browsing = true;
    current = std::move(id);
    all->setChecked(across);
    editor->hide();
    owner->new_word_button_->hide();
    owner->delete_word_button_->hide();
    copy->show();
    view->show();
    footer->show();
    file_controls->setVisible(!across);
    normal->setVisible(across);
    prefer->setVisible(across);
    query->setPlaceholderText(across
        ? Label("Search across dictionaries", "内部辞書と有効な外部ファイルを一括検索")
        : Label("Search this file", "この外部ファイルを検索"));
    if (!keep) {
      QSignalBlocker blocked(view->horizontalHeader());
      view->horizontalHeader()->setSortIndicator(-1, Qt::AscendingOrder);
      search.sort(-1);
      ResetSearch();
      if (across) query->setText(text);
    }
    LoadRows();
    Filter(true);
    UpdateButtons();
  }

 private:
  void SetupFooter() {
    footer = new QWidget(owner->wordPanel);
    auto* stack = new QVBoxLayout(footer);
    stack->setContentsMargins(0, 0, 0, 0);
    owner->wordLayout->addWidget(footer);
    file_controls = new QWidget(footer);
    stack->addWidget(file_controls);
    auto* file_layout = new QVBoxLayout(file_controls);
    file_layout->setContentsMargins(0, 0, 0, 0);
    auto* row = new QHBoxLayout;
    file_layout->addLayout(row);
    row->addWidget(new QLabel(Label("Read-only", "外部ファイル（読み取り専用）")));
    path = new QLineEdit;
    path->setReadOnly(true);
    row->addWidget(path, 1);
    auto* copy_path = new QPushButton(Label("Copy path", "パスをコピー"));
    row->addWidget(copy_path);
    connect(copy_path, &QPushButton::clicked, this, [this] {
      QApplication::clipboard()->setText(path->text());
    });
#if defined(_WIN32) || defined(__APPLE__)
    auto* folder = new QPushButton(Label("Show in folder", "フォルダーを開く"));
    row->addWidget(folder);
    connect(folder, &QPushButton::clicked, this, [this] {
      if (!RevealFolder(path->text())) QMessageBox::warning(owner, owner->windowTitle(),
          Label("Could not reveal file.", "原本の場所を開けませんでした。"));
    });
#endif
    auto* actions = new QHBoxLayout;
    file_layout->addLayout(actions);
    enabled = new QCheckBox(Label("Enabled", "有効"));
    actions->addWidget(enabled);
    actions->addSpacing(10);
    actions->addWidget(new QLabel(Label("Default", "既定の扱い")));
    mode = new QComboBox;
    mode->addItems(entry_behavior::LexiconPolicyLabels());
    mode->setToolTip(Label("Applies to entries without their own behavior.",
        "行ごとの指定がある単語には適用されません。"));
    actions->addWidget(mode);
    actions->addStretch();
    sync = new QLabel;
    actions->addWidget(sync);
    actions->addSpacing(10);
    unlink = new QPushButton(Label("Unlink…", "登録解除…"));
    actions->addWidget(unlink);
    connect(enabled, &QCheckBox::clicked, this, [this](bool checked) {
      ChangeFile(checked ? Change::kEnable : Change::kDisable);
    });
    connect(mode, qOverload<int>(&QComboBox::activated), this, [this](int index) {
      const auto value = config::kLexiconModes.at(index);
      if (value == config::LexiconMode(cfg, current)) return;
      if ((value == "pin" || value == "suppress") &&
          QMessageBox::question(owner, owner->windowTitle(),
              Label("This can affect candidates from other dictionaries. Apply the default?",
                    "他の辞書の候補にも影響する場合があります。既定の扱いを変更しますか？"),
              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        ShowMode();
        return;
      }
      ChangeFile(Change::kDefault, value);
    });
    connect(unlink, &QPushButton::clicked, this, [this] {
      if (QMessageBox::question(owner, owner->windowTitle(),
          Label("Unlink this file? The original, personal pins and history are kept.",
                "このファイルの登録を解除しますか？ 原本・個人の固定・学習履歴は残ります。"),
          QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes)
        ChangeFile(Change::kUnlink);
    });
    auto* tools = new QHBoxLayout;
    stack->addLayout(tools);
    note = new QLabel;
    note->setTextFormat(Qt::PlainText);
    note->setWordWrap(true);
    tools->addWidget(note, 1);
    normal = new QPushButton(Label("Set normal…", "通常に変更…"));
    prefer = new QPushButton(Label("Set prefer…", "優先に変更…"));
    tools->addWidget(normal);
    tools->addWidget(prefer);
    connect(normal, &QPushButton::clicked, this, [this] { ChangeRows(Policy::kContext); });
    connect(prefer, &QPushButton::clicked, this, [this] { ChangeRows(Policy::kPersonal); });
    auto* reload = new QPushButton(Label("Refresh", "表示と状態を更新"));
    tools->addWidget(reload);
    connect(reload, &QPushButton::clicked, this, [this] { Show(current); });
    pending.setSingleShot(true);
    connect(&pending, &QTimer::timeout, this, [this] {
      config::Config latest;
      Report updated;
      if (browsing && !current.empty() &&
          owner->client_->GetLocalLexiconReport(&latest, &updated) &&
          latest.SerializeAsString() == cfg.SerializeAsString()) {
        report = std::move(updated);
        reported = true;
        Describe(false);
      }
    });
  }

  void Warn() {
    QMessageBox::warning(owner, owner->windowTitle(),
        Label("Could not confirm settings. Check the latest values and retry.",
              "設定を確認できませんでした。現在の設定を確認してから、もう一度操作してください。"));
  }

  void ReadCatalog([[maybe_unused]] bool initial = false) {
    cfg.Clear();
    report.Clear();
    reported = owner->client_->GetLocalLexiconReport(&cfg, &report);
    const bool fetched = reported || owner->client_->GetConfig(&cfg);
    available = fetched && config::ValidLocalLexicons(cfg);
#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
    // Standalone launch need not be preceded by an active input method.
    // Only retry a missing initial response, never a rejected catalog.
    if (initial && !fetched) {
      auto* item = new QListWidgetItem(Label("Loading…", "読み込み中…"), files);
      item->setFlags(Qt::NoItemFlags);
      const QPersistentModelIndex placeholder(files->model()->index(0, 0));
      struct Catalog {
        config::Config settings;
        Report report;
        bool reported = false;
        bool available = false;
      };
      const auto result = std::make_shared<Catalog>();
      // No GUI objects or shared Client state cross into the worker.
      auto* worker = QThread::create([result] {
        auto* thread = QThread::currentThread();
        if (thread->isInterruptionRequested()) return;
        auto reader = client::ClientFactory::NewClient();
        reader->set_suppress_error_dialog(true);
        if (!reader->EnsureConnection() || thread->isInterruptionRequested()) return;
        result->reported = reader->GetLocalLexiconReport(
            &result->settings, &result->report);
        if (!thread->isInterruptionRequested()) {
          result->available =
              (result->reported || reader->GetConfig(&result->settings)) &&
              config::ValidLocalLexicons(result->settings);
        }
      });
      worker->setParent(this);
      // A standalone tool can close while the server is still loading. Join
      // before QObject destroys its children and process-wide IPC state exits.
      connect(this, &QObject::destroyed, worker, [worker] {
        worker->requestInterruption();
        worker->wait();
      });
      connect(worker, &QThread::finished, this, [this, placeholder, result] {
        // An explicit refresh clears the list and invalidates this index.
        if (!placeholder.isValid()) return;
        cfg = std::move(result->settings);
        report = std::move(result->report);
        reported = result->reported;
        available = result->available;
        PopulateCatalog();
      }, Qt::QueuedConnection);
      connect(worker, &QThread::finished, worker, &QObject::deleteLater);
      worker->start();
      return;
    }
#endif
    PopulateCatalog();
  }

  void PopulateCatalog() {
    QSignalBlocker blocked(files);
    files->clear();
    if (!available) {
      auto* item = new QListWidgetItem(Label("List unavailable", "一覧の取得に失敗"), files);
      item->setFlags(Qt::NoItemFlags);
      return;
    }
    const auto add = [&](const std::string& id, bool active) {
      const auto* rule = config::LexiconRule(cfg, id);
      const auto name = rule && !rule->display_name().empty()
          ? QString::fromStdString(rule->display_name())
          : QString::fromStdString("lexicon-" + id + ".tsv");
      auto* item = new QListWidgetItem(name + (active ? QString() : Label(" (off)", "（無効）")), files);
      item->setData(Qt::UserRole, QString::fromStdString(id));
      item->setData(Qt::UserRole + 1, active);
      item->setToolTip(FilePath(cfg, id).toHtmlEscaped());
    };
    for (const auto& id : cfg.local_lexicon_ids()) add(id, true);
    for (const auto& id : cfg.disabled_local_lexicon_ids()) add(id, false);
  }

  void SaveConfig(const config::Config& next) {
    config::Config applied;
    if (!available || !owner->client_->CheckVersionOrRestartServer() ||
        owner->client_->CompareAndSetConfig(cfg, next, &applied) !=
        commands::Output::CONFIG_UPDATE_SUCCESS) Warn();
    if (browsing) Show(current);
    else ReadCatalog();
  }

  void ChangeFile(Change what, std::string_view value = {}) {
    auto next = cfg;
    if (!config::ChangeLexicon(&next, current, what, value)) {
      Warn();
      Show(current);
      return;
    }
    SaveConfig(next);
  }

  void ShowMode() {
    const auto& modes = config::kLexiconModes;
    mode->setCurrentIndex(static_cast<int>(
        std::find(modes.begin(), modes.end(), config::LexiconMode(cfg, current)) - modes.begin()));
  }

  void Describe(bool poll) {
    QString message;
    if (model.all) {
      message = Label("File rows are read-only.", "外部ファイルは読み取り専用です。");
      if (!available) message += Label(" File list unavailable.", " 外部一覧の取得失敗。");
      if (config::LocalLexiconsPaused(cfg)) message += entry_behavior::LocalLexiconPauseReason(cfg);
      if (!pins) message += Label(" Pins unavailable.", " 固定の取得失敗。");
    } else {
      const int i = files->currentRow();
      const bool active = i >= 0 && i < cfg.local_lexicon_ids_size();
      enabled->setChecked(active);
      ShowMode();
      const auto file = FilePath(cfg, current);
      path->setText(file);
      path->setToolTip(file.toHtmlEscaped());
      path->setCursorPosition(file.size());
      const auto* rule = config::LexiconRule(cfg, current);
      QString stamp = QStringLiteral("—");
      message = !active ? Label("Disabled", "無効") : Label("Status unknown", "状態不明");
      if (active && reported && i < report.entries_size()) {
        const auto& entry = report.entries(i);
        message = StatusText(entry);
        if (entry.has_loaded_rows()) {
          message += Label(" (%1 loaded)", "（反映 %1 行）").arg(entry.loaded_rows());
        }
        if (entry.has_last_sync_unix_ms() && entry.last_sync_unix_ms() > 0) {
          stamp = QDateTime::fromMSecsSinceEpoch(entry.last_sync_unix_ms())
                      .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        }
        if (poll && entry.state() == Report::PENDING_READ) pending.start(2400);
      }
      sync->setText(Label("Last sync %1", "最終同期 %1").arg(stamp));
      sync->setToolTip(Label("Last successful full read in this engine session.",
                            "現在のエンジンで原本の読み込みや再確認に成功した時刻です。"));
      const auto detail = rule && !rule->file_path().empty()
          ? QString::fromStdString(rule->text_format() + " / " + rule->charset())
          : QStringLiteral("legacy / utf8");
      message += QStringLiteral("  ·  ") + detail;
      if (rule && !rule->missing_pos().empty())
        message += Label("  ·  Missing POS: %1", "  ·  未指定時 %1")
                       .arg(QString::fromStdString(rule->missing_pos()));
      message += Label("  ·  Viewing original", "  ·  表示は原本の内容");
    }
    if (skipped) {
      message += Label("  ·  Unreadable or over limit: %1", "  ·  読込不可・上限超過 %1 件").arg(skipped);
      if (bad_line) message += Label(" (line %1)", "（%1 行目）").arg(bad_line);
    }
    note->setText(message);
  }

  void LoadRows() {
    QSignalBlocker blocker(view->selectionModel());
    model.clear();
    model.all = current.empty();
    model.files.reserve(config::kMaxLocalLexicons);
    pins.reset();
    if (model.all) {
      pins = Pins::Instance().Snapshot();
      for (const auto& d : owner->storage_->GetProto().dictionaries()) {
        const auto name = QString::fromStdString(d.name()) +
            (d.disabled() ? Label(" (off)", "（無効）") : QString());
        model.sources.push_back({name, name, d.id(), {}, !d.disabled()});
      }
    }
    if (available) {
      for (int i = 0; i < files->count(); ++i) {
        const auto* item = files->item(i);
        const auto id = item->data(Qt::UserRole).toString().toStdString();
        if (!model.all && id != current) continue;
        model.sources.push_back({item->text() + Label(" [File]", "［外部］"), FilePath(cfg, id), 0, id,
                                 item->data(Qt::UserRole + 1).toBool()});
      }
    }
    skipped = 0;
    bad_line = 0;
    size_t bytes = 0, count = 0;
    for (int i = 0; i < static_cast<int>(model.sources.size()); ++i) {
      const auto& s = model.sources[i];
      if (s.file_id.empty()) {
        const auto* dic = owner->storage_->GetUserDictionary(s.local_id);
        if (!dic) continue;
        for (int j = 0; j < dic->entries_size(); ++j) {
          const auto& e = dic->entries(j);
          auto policy = user_dictionary::PolicyOf(e);
          if (pins && entry_behavior::CanUsePin(policy)) {
            const auto it = pins->find(user_dictionary::NormalizeReading(e.key()));
            if (it != pins->end() && it->second == e.value()) policy = Policy::kPin;
          }
          model.rows.push_back({&e, i, j, policy});
        }
        continue;
      }
      if (model.all && (!s.active || config::LocalLexiconsPaused(cfg))) continue;
      const auto* rule = config::LexiconRule(cfg, s.file_id);
      const bool path = rule && !rule->file_path().empty();
      const auto file = path ? dictionary::ReadDictionaryFile(rule->file_path()) :
          dictionary::ReadLocalLexicon(SystemUtil::GetUserProfileDirectory(), s.file_id, nullptr);
      if (file.state != dictionary::LocalLexiconFile::kRead ||
          bytes + file.bytes.size() > dictionary::LexiconTsv::kMaxBytes) {
        ++skipped;
        continue;
      }
      const auto behavior = config::LexiconMode(cfg, s.file_id);
      auto data = path ? dictionary::ParseDictionaryText(
                             file.bytes, rule->text_format(), rule->charset(),
                             behavior, {}, rule->missing_pos())
                       : dictionary::PreviewProfileLexicon(file.bytes, behavior);
      if (!data.complete() || count + data.words.size() > dictionary::LexiconTsv::kMaxRows) {
        if (!model.all) bad_line = data.first_bad_line;
        ++skipped;
        continue;
      }
      bytes += file.bytes.size();
      count += data.words.size();
      model.files.push_back(std::move(data));
      for (const auto& w : model.files.back().words)
        model.rows.push_back({&w.entry, i, static_cast<int>(w.line - 1),
                              w.pin ? Policy::kPin : user_dictionary::PolicyOf(w.entry)});
    }
    model.publish();
    Describe(true);
  }

  void UpdateButtons() {
    if (!browsing) return;
    const bool has = view->selectionModel()->hasSelection();
    copy->setEnabled(has);
    bool editable = false;
    if (has && pins && model.all) {
      for (const auto& index : view->selectionModel()->selectedRows()) {
        const auto mapped = search.mapToSource(index);
        if (!mapped.isValid() || mapped.row() >= model.rowCount()) continue;
        const auto& row = model.rows[mapped.row()];
        if (model.sources[row.source].file_id.empty() &&
            entry_behavior::CanUsePin(row.policy)) {
          editable = true;
          break;
        }
      }
    }
    normal->setEnabled(editable);
    prefer->setEnabled(editable);
  }

  void CopyRows() {
    if (delay.isActive()) { Filter(true); return; }
    QStringList lines;
    for (const auto& index : view->selectionModel()->selectedRows()) {
      QStringList cells;
      for (int c = 0; c < search.columnCount(); ++c)
        cells.append(search.index(index.row(), c).data().toString());
      lines.append(cells.join(QChar('\t')));
    }
    if (!lines.empty()) QApplication::clipboard()->setText(lines.join(QChar('\n')));
  }

  void ChangeRows(Policy policy) {
    if (delay.isActive()) { Filter(true); return; }
    const QScopedValueRollback<bool> busy(owner->editing_policy_, true);
    const auto selected = view->selectionModel()->selectedRows();
    if (selected.empty() || !pins) return;
    std::vector<Row> targets;
    for (const auto& idx : selected) {
      const auto& r = model.rows[search.mapToSource(idx).row()];
      if (model.sources[r.source].file_id.empty() && entry_behavior::CanUsePin(r.policy) &&
          r.policy != policy) targets.push_back(r);
    }
    if (targets.empty()) {
      QMessageBox::information(owner, owner->windowTitle(),
          Label("No eligible entries.", "変更できる行がありません。内部辞書の「通常」「優先」を選んでください。"));
      return;
    }
    const QString message = Label("Save the dictionary and set %1 of %2 selected rows to %3? Files, pins and special entries are excluded.",
        "辞書を保存し、選択 %2 行のうち %1 行を「%3」に変更しますか？ 外部ファイル・固定・特殊な扱いの行は除きます。")
        .arg(static_cast<qulonglong>(targets.size())).arg(selected.size())
        .arg(entry_behavior::Policies().at(static_cast<int>(policy)));
    if (QMessageBox::question(owner, owner->windowTitle(), message,
           QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
    if (Pins::Instance().Snapshot() != pins) {
      QMessageBox::warning(owner, owner->windowTitle(), Label("Reopen to refresh pins.", "固定が変わりました。開き直してください。"));
      return;
    }
    for (const auto& r : targets) {
      auto* d = owner->storage_->GetUserDictionary(model.sources[r.source].local_id);
      if (!d || r.index >= d->entries_size() || &d->entries(r.index) != r.entry) return;
    }
    for (const auto& r : targets) {
      auto* d = owner->storage_->GetUserDictionary(model.sources[r.source].local_id);
      user_dictionary::SetPolicy(policy, user_dictionary::GrammarOf(*r.entry), d->mutable_entries(r.index));
    }
    const auto status = owner->SaveAndReloadServer();
    if (!status.ok()) {
      // Only ordinary/preferred rows entered targets. The size warning
      // follows a successful atomic save, so roll back hard failures only.
      if (!absl::IsResourceExhausted(status)) {
        for (const auto& r : targets) {
          auto* d = owner->storage_->GetUserDictionary(model.sources[r.source].local_id);
          user_dictionary::SetPolicy(r.policy, user_dictionary::GrammarOf(*r.entry),
                                     d->mutable_entries(r.index));
        }
      }
      owner->ReportError(status);
    }
    Show({});
  }

  void FocusQuery() {
    query->setFocus();
    query->selectAll();
  }

  void ReturnToSource() {
    if (!last_file.empty()) {
      Show(last_file);
      return;
    }
    auto* list = owner->dic_list_;
    for (int i = 0; i < list->count(); ++i) {
      if (list->item(i)->data(Qt::UserRole).toULongLong() == last_internal) {
        list->setCurrentRow(i);
        return;
      }
    }
    if (list->count()) list->setCurrentRow(0);
    else Edit();
  }

  bool Filtered() const {
    return !query->text().trimmed().isEmpty() || !pos_filter.isEmpty() || policy_filter >= 0;
  }

  // Single-dictionary text search keeps the neighbouring rows visible.
  // Only explicit POS/behavior filters or Search all narrow the displayed list.
  void IndexFile() {
    const auto q = Fold(query->text().trimmed());
    matches.clear();
    if (q.isEmpty()) return;
    for (int i = 0; i < search.rowCount(); ++i) {
      const auto text = [&](int c) { return search.index(i, c).data().toString(); };
      if (MatchText(q, text, 4)) matches.push_back(i);
    }
  }

  void Filter(bool select_first) {
    delay.stop();
    locate_first = false;
    matches.clear();
    if (browsing) {
      view->clearSelection();
      search.apply(model.all ? query->text() : QString(), pos_filter, policy_filter);
      if (!model.all) IndexFile();
    } else if (hidden_rows || Filtered()) {
      const QString q = Fold(query->text().trimmed());
      const bool limit = !pos_filter.isEmpty() || policy_filter >= 0;
      editor->setUpdatesEnabled(false);
      if (select_first && (limit || hidden_rows)) editor->clearSelection();
      for (int i = 0; i < editor->rowCount(); ++i) {
        const auto text = [&](int c) {
          const auto* item = editor->item(i, c);
          if (!item) return QString();
          if (c == 2 && item->data(Qt::UserRole).isValid())
            return item->data(Qt::UserRole).toString();
          return item->text();
        };
        const bool visible = (pos_filter.isEmpty() || text(2) == pos_filter) &&
            (policy_filter < 0 || text(4) == entry_behavior::Policies().at(policy_filter));
        if (visible && (limit || !q.isEmpty()) && MatchText(q, text, 3))
          matches.push_back(i);
        if ((limit || hidden_rows) && editor->isRowHidden(i) == visible)
          editor->setRowHidden(i, !visible);
      }
      hidden_rows = limit;
      editor->setUpdatesEnabled(true);
    }
    if (select_first && Filtered()) {
      if (Total() > 0) Select(0);
      else Table()->clearSelection();
    }
    Count();
    Table()->viewport()->update();
  }

  QTableView* Table() const { return browsing ? view : editor; }

  bool Indexed() const {
    return browsing ? !model.all && !query->text().trimmed().isEmpty() : Filtered();
  }

  int Total() const {
    if (Indexed()) return static_cast<int>(matches.size());
    return browsing ? search.rowCount() : editor->rowCount();
  }

  int Position() const {
    const int row = Table()->currentIndex().row();
    if (!Indexed()) return row;
    const auto it = std::lower_bound(matches.begin(), matches.end(), row);
    return it == matches.end() || *it != row ? -1 : static_cast<int>(it - matches.begin());
  }

  void Select(int position) {
    const int row = Indexed() ? matches[position] : position;
    auto* table = Table();
    const auto index = table->model()->index(row, 0);
    if (!index.isValid()) return;
    table->selectionModel()->setCurrentIndex(index, QItemSelectionModel::ClearAndSelect |
                                                    QItemSelectionModel::Rows);
    table->scrollTo(index, QAbstractItemView::PositionAtCenter);
  }

  void Count() {
    const int n = Total();
    const bool active = Filtered();
    const int position = active ? Position() : -1;
    Table()->setProperty("currentSearchHit", position >= 0 && position < n);
    counter->setText(active ? QStringLiteral("%1 / %2").arg(position + 1).arg(n)
                             : Label("%1 rows", "%1 件").arg(n));
    previous->setEnabled(active && n > 0);
    next_hit->setEnabled(active && n > 0);
  }

  void Navigate(int direction) {
    if (delay.isActive()) {
      Filter(true);
      if (direction > 0) return;
    }
    const int n = Total();
    if (!n || !Filtered()) return;
    const int position = Position();
    if (position < 0 && Indexed()) {
      const auto it = std::lower_bound(matches.begin(), matches.end(), Table()->currentIndex().row());
      const int insertion = static_cast<int>(it - matches.begin());
      Select((insertion + n - (direction < 0 ? 1 : 0)) % n);
      return;
    }
    Select(position < 0 ? (direction > 0 ? 0 : n - 1) : (position + n + direction) % n);
  }

  bool eventFilter(QObject* obj, QEvent* event) override {
    if (event->type() != QEvent::KeyPress) return false;
    const auto* key = static_cast<QKeyEvent*>(event);
    if (key->key() == Qt::Key_Escape && obj == query) {
      ResetSearch();
      return true;
    }
    const bool back = key->modifiers().testFlag(Qt::ShiftModifier);
    if (key->key() == Qt::Key_F3 ||
        (obj == query && back && (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter))) {
      Navigate(back ? -1 : 1);
      return true;
    }
    return false;
  }

  DictionaryTool* owner;
  QTableWidget* editor;
  QListWidget* files;
  QTableView* view;
  QLineEdit* query;
  QLineEdit* path;
  QWidget *footer, *file_controls;
  QCheckBox* enabled;
  QComboBox* mode;
  QLabel *note, *counter, *sync;
  QPushButton *previous, *next_hit, *all, *copy, *normal, *prefer, *unlink;
  QToolButton* filter_button;
  QAction *reset_pos, *reset_policy;
  WordModel model;
  Search search;
  QTimer delay, pending;
  std::vector<int> matches;
  std::string current, last_file;
  uint64_t last_internal = 0;
  QString pos_filter;
  int policy_filter = -1;
  bool browsing = false;
  bool hidden_rows = false;
  bool locate_first = false;
  bool available = false;
  bool reported = false;
  int skipped = 0;
  qulonglong bad_line = 0;
  config::Config cfg;
  Report report;
  std::optional<Pins::Entries> pins;
};

void DictionaryTool::SetupBrowser(const QStringList& grammar) {
  browser_ = new Browser(this, grammar);
}
void DictionaryTool::ShowEditor() { browser_->Edit(); }
void DictionaryTool::RefreshSearch() { if (browser_) browser_->Edited(); }
void DictionaryTool::ClearSearch() { browser_->ResetSearch(); }
void DictionaryTool::SelectLinkedFile(const std::string& id) { browser_->Show(id); }
}  // namespace mozc::gui
