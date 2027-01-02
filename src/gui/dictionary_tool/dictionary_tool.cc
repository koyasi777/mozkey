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

#include "gui/dictionary_tool/dictionary_tool.h"

#include <QApplication>
#include <QFileDialog>
#include <QInputDialog>
#include <QHeaderView>
#include <QHelpEvent>
#include <QScreen>
#include <QToolTip>
#include <QLocale>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QStringList>
#include <QFile>
#include <QFileInfo>
#include <QVariant>
#include <QMenu>
#include <QMessageBox>
#include <QProgressDialog>
#include <QShortcut>
#include <QStyle>
#include <QSizePolicy>
#include <QTimer>
#include <QtGui>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <ios>
#include <iosfwd>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "base/file_stream.h"
#include "base/util.h"
#include "base/vlog.h"
#include "client/client.h"
#include "dictionary/dictionary_text.h"
#include "dictionary/user_dictionary_importer.h"
#include "dictionary/user_dictionary_storage.h"
#include "dictionary/user_dictionary_util.h"
#include "dictionary/user_pos.h"
#include "engine/pinned_candidate_store.h"
#include "gui/base/entry_behavior.h"
#include "gui/base/encoding_util.h"
#include "protocol/commands.pb.h"
#include "gui/base/util.h"
#include "config/external_dictionary_config.h"
#include "gui/base/external_dictionary_settings_dialog.h"
#include "protocol/config.pb.h"
#include "gui/dictionary_tool/import_dialog.h"
#include "protocol/user_dictionary_storage.pb.h"

#ifdef _WIN32
#include <windows.h>

#include "base/run_level.h"
#include "gui/base/msime_user_dictionary_importer.h"
#include "gui/base/win_util.h"
#endif  // _WIN32

#if defined(__ANDROID__) || defined(__wasm__)
#error "This platform is not supported."
#endif  // __ANDROID__ || __wasm__

namespace mozc {
namespace gui {
namespace {

using ::mozc::user_dictionary::UserDictionary;

using user_dictionary::EntryPolicy;
constexpr int kBehavior = 4;  // Comment remains at logical index 3.
constexpr int kSourceRow = Qt::UserRole + 1;

using entry_behavior::CanUsePin;
using entry_behavior::GrammarChoices;
using entry_behavior::Label;
using entry_behavior::LocalLexiconPauseReason;
using entry_behavior::PinReading;
using entry_behavior::Policies;

inline QString QUtf8(absl::string_view str) {
  return QString::fromUtf8(str.data(), static_cast<int>(str.size()));
}

// set longer timeout because it takes longer time
// to reload all user dictionary.
constexpr absl::Duration kSessionTimeout = absl::Milliseconds(100000);

int GetTableHeight(QTableWidget* widget) {
  // Dragon Hack:
  // Here we use "龍" to calc font size, as it looks almsot square
  const QRect rect =
      QFontMetrics(widget->font()).boundingRect(QStringLiteral("龍"));
  return static_cast<int>(rect.height() * 1.4);
}

std::unique_ptr<QProgressDialog> CreateProgressDialog(const QString& message,
                                                      QWidget* parent,
                                                      int size) {
  auto progress =
      std::make_unique<QProgressDialog>(message, QString(), 0, size, parent);
  CHECK(progress);
  progress->setWindowFlags(Qt::Window | Qt::CustomizeWindowHint |
                           Qt::WindowCloseButtonHint);
  progress->setWindowModality(Qt::WindowModal);
  // This cancel button is invisible to users.
  // We don't accept any cancel operation
  QPushButton* cancel_button = new QPushButton;
  CHECK(cancel_button);
  progress->setAutoClose(true);
  progress->setCancelButton(cancel_button);
  progress->setFixedSize(QSize(400, 100));
  cancel_button->setVisible(false);

  return progress;
}

// Use QTextStream to read UTF16 text -- we can't use ifstream,
// since ifstream cannot handle Wide character.
class UTF16TextLineIterator
    : public user_dictionary::TextLineIteratorInterface {
 public:
  UTF16TextLineIterator(user_dictionary::EncodingType encoding_type,
                        const std::string& filename, const QString& message,
                        QWidget* parent)
      : stream_(std::make_unique<QTextStream>()) {
    CHECK_EQ(user_dictionary::UTF16, encoding_type);
    file_.setFileName(QUtf8(filename));
    if (!file_.open(QIODevice::ReadOnly)) {
      LOG(ERROR) << "Cannot open: " << filename;
    }
    stream_->setDevice(&file_);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    stream_->setEncoding(QStringConverter::Utf16);
#else   // Qt5 or lower
    stream_->setCodec("UTF-16");
#endif  // QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    progress_ = CreateProgressDialog(message, parent, file_.size());
  }

  bool IsAvailable() const override { return file_.error() == QFile::NoError; }

  bool Next(std::string* line) override {
    if (stream_->atEnd()) {
      return false;
    }

    // Can't use ReadLine as ReadLine doesn't support CR only text.
    QChar ch;
    QString output_line;
    while (!stream_->atEnd()) {
      *stream_ >> ch;
      if (output_line.isEmpty() && ch == QLatin1Char('\n')) {
        // no harm to skip empty line
        continue;
      }
      if (ch == QLatin1Char('\n') || ch == QLatin1Char('\r')) {
        break;
      } else {
        output_line += ch;
      }
    }

    progress_->setValue(file_.pos());

    *line = output_line.toStdString();
    return true;
  }

  void Reset() override {
    file_.seek(0);
    stream_ = std::make_unique<QTextStream>();
    stream_->setDevice(&file_);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    stream_->setEncoding(QStringConverter::Utf16);
#else   // Qt5 or lower
    stream_->setCodec("UTF-16");
#endif  // QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
  }

 private:
  QFile file_;
  std::unique_ptr<QTextStream> stream_;
  std::unique_ptr<QProgressDialog> progress_;
};

class MultiByteTextLineIterator
    : public user_dictionary::TextLineIteratorInterface {
 public:
  MultiByteTextLineIterator(user_dictionary::EncodingType encoding_type,
                            const std::string& filename, const QString& message,
                            QWidget* parent)
      : encoding_type_(encoding_type),
        ifs_(std::make_unique<InputFileStream>(filename)),
        first_line_(true) {
    const std::streampos begin = ifs_->tellg();
    ifs_->seekg(0, std::ios::end);
    const size_t size = static_cast<size_t>(ifs_->tellg() - begin);
    ifs_->seekg(0, std::ios::beg);
    progress_ = CreateProgressDialog(message, parent, size);
  }

  bool IsAvailable() const override {
    // This means that neither failbit nor badbit is set.
    // TODO(yukawa): Consider to remove |ifs_->eof()|. Furthermore, we should
    // replace IsAvailable() with something easier to understand, e.g.,
    // Done() or HasNext().
    return ifs_->good() || ifs_->eof();
  }

  bool Next(std::string* line) override {
    if (!ifs_->good()) {
      return false;
    }

    // Process bytes only after a successful read. A final failed get()
    // leaves ch unchanged and must not duplicate the last byte of a word.
    // Consume CRLF as one terminator, also accepting lone CR and LF.
    line->clear();
    char ch;
    while (ifs_->get(ch)) {
      if (ch == '\n') break;
      if (ch == '\r') {
        if (ifs_->peek() == '\n') ifs_->get();
        break;
      }
      line->push_back(ch);
    }
    if (ifs_->bad() || (ifs_->fail() && (!ifs_->eof() || line->empty()))) {
      return false;
    }
    if (ifs_->eof()) {
      progress_->setValue(progress_->maximum());
    } else {
      progress_->setValue(ifs_->tellg());
    }

    // We can't use QTextCodec as QTextCodec is not enabled by default.
    // We won't enable it as it increases the binary size.
    if (encoding_type_ == user_dictionary::SHIFT_JIS) {
      *line = EncodingUtil::SjisToUtf8(*line);
    }

    // strip UTF8 BOM
    if (first_line_ && encoding_type_ == user_dictionary::UTF8) {
      *line = Util::StripUtf8Bom(*line);
    }

    Util::ChopReturns(line);

    first_line_ = false;
    return true;
  }

  void Reset() override {
    // Clear state bit (eofbit, failbit, badbit).
    ifs_->clear();
    ifs_->seekg(0, std::ios_base::beg);
    first_line_ = true;
  }

 private:
  user_dictionary::EncodingType encoding_type_;
  std::unique_ptr<InputFileStream> ifs_;
  std::unique_ptr<QProgressDialog> progress_;
  bool first_line_;
};

std::unique_ptr<user_dictionary::TextLineIteratorInterface>
CreateTextLineIterator(user_dictionary::EncodingType encoding_type,
                       const std::string& filename, QWidget* parent) {
  if (encoding_type == user_dictionary::ENCODING_AUTO_DETECT) {
    encoding_type = user_dictionary::GuessFileEncodingType(filename);
  }

  if (encoding_type == user_dictionary::NUM_ENCODINGS) {
    LOG(ERROR) << "GuessFileEncodingType() returns UNKNOWN encoding.";
    // set default encoding
#ifdef _WIN32
    encoding_type = user_dictionary::SHIFT_JIS;
#else   // _WIN32
    encoding_type = user_dictionary::UTF16;
#endif  // _WIN32
  }

  MOZC_VLOG(1) << "Setting Encoding to: " << static_cast<int>(encoding_type);

  const QString message = QObject::tr("Importing new words...");

  switch (encoding_type) {
    case user_dictionary::UTF8:
    case user_dictionary::SHIFT_JIS:
      return std::make_unique<MultiByteTextLineIterator>(
          encoding_type, filename, message, parent);
      break;
    case user_dictionary::UTF16:
      return std::make_unique<UTF16TextLineIterator>(encoding_type, filename,
                                                     message, parent);
      break;
    default:
      return nullptr;
  }

  return nullptr;
}
}  // namespace

DictionaryTool::DictionaryTool(QWidget* parent)
    : QMainWindow(parent),
      import_dialog_(nullptr),
      storage_(std::make_unique<UserDictionaryStorage>()),
      current_dic_id_(0),
      window_title_(GuiUtil::ProductName()),
      dic_menu_(new QMenu(this)),
      new_action_(nullptr),
      rename_action_(nullptr),
      delete_action_(nullptr),
      import_create_action_(nullptr),
      import_append_action_(nullptr),
      export_action_(nullptr),
      import_default_ime_action_(nullptr),
      client_(client::ClientFactory::NewClient()),
      max_entry_size_(mozc::UserDictionaryStorage::max_entry_size()),
      modified_(false),
      monitoring_user_edit_(false),
      is_available_(true) {
  setupUi(this);

  // Create and set up ImportDialog object.
  import_dialog_ = new ImportDialog(this);

  client_->set_timeout(kSessionTimeout);

  if (!storage_->Lock()) {
    QMessageBox::information(
        this, window_title_,
        tr("Another process is accessing the user dictionary file."));
    is_available_ = false;
    return;
  }

  const auto loaded = storage_->Load();
  if (!loaded.ok() && !absl::IsNotFound(loaded)) {
    is_available_ = false;
    QMessageBox::critical(this, window_title_,
        Label("Cannot safely load the dictionary. Editing disabled.",
              "辞書を読み込めないため、上書きを防ぐために編集を中止します。"));
    return;
  }

  // main window
#ifndef __linux__
  // For some reason setCentralWidget crashes the dictionary_tool on Linux
  // TODO(taku): investigate the cause of the crashes
  setCentralWidget(splitter_);
#endif  // __linux__

  setContextMenuPolicy(Qt::NoContextMenu);

  // toolbar
  toolbar_->setFloatable(false);
  toolbar_->setMovable(false);
  dic_menu_button_ = new QPushButton(Label("Dictionaries", "辞書の管理"), this);
  dic_menu_button_->setFlat(true);
  toolbar_->addWidget(dic_menu_button_);
  auto* transfer = new QPushButton(Label("Import / Export", "インポート / エクスポート"), this);
  transfer->setFlat(true);
  auto* files = new QMenu(transfer);
  transfer->setMenu(files);
  toolbar_->addWidget(transfer);
  new_word_button_ = new QPushButton(Label("Add word", "単語を追加"), wordPanel);
  delete_word_button_ = new QPushButton(Label("Delete word", "単語を削除"), wordPanel);

  auto* external_settings_button =
      new QPushButton(Label("Conversion candidate dictionaries…", "変換候補辞書…"), this);
  external_settings_button->setFlat(true);
  external_settings_button->setToolTip(Label("Extra candidates for matching readings",
      "入力した読みに対応する文字列を候補に追加します。文章の変換に使う語彙はユーザー辞書に登録してください。"));
  connect(external_settings_button, &QPushButton::clicked, this, [this] {
    config::Config config;
    if (!client_->CheckVersionOrRestartServer() ||
        !client_->GetConfig(&config)) {
      QMessageBox::warning(this, windowTitle(),
                           QStringLiteral("Mozkey の設定を取得できませんでした。"));
      return;
    }
    bool enabled = config.enable_external_dictionary();
    auto sources = config::GetExternalDictionarySources(config);
    if (!ExternalDictionarySettingsDialog::Edit(this, &enabled, &sources, client_.get())) return;
    // The modal editor can remain open while ConfigDialog (or another tool)
    // updates the global configuration.  Re-read immediately before saving,
    // reject conflicting external-dictionary edits, and preserve all other
    // settings from the freshest available Config.
    config::Config latest_config;
    if (!client_->CheckVersionOrRestartServer() ||
        !client_->GetConfig(&latest_config)) {
      QMessageBox::warning(this, windowTitle(),
                           QStringLiteral("現在の設定を再取得できませんでした。保存は行われていません。"));
      return;
    }
    bool external_changed =
        latest_config.enable_external_dictionary() !=
            config.enable_external_dictionary() ||
        latest_config.external_dictionary_path() !=
            config.external_dictionary_path() ||
        latest_config.external_dictionary_paths_size() !=
            config.external_dictionary_paths_size();
    if (!external_changed) {
      for (int i = 0; i < config.external_dictionary_paths_size(); ++i) {
        if (latest_config.external_dictionary_paths(i) !=
            config.external_dictionary_paths(i)) {
          external_changed = true;
          break;
        }
      }
    }
    if (!external_changed) {
      external_changed = latest_config.external_dictionary_source_options_size() !=
                         config.external_dictionary_source_options_size();
      for (int i = 0; !external_changed &&
                      i < config.external_dictionary_source_options_size(); ++i) {
        external_changed =
            latest_config.external_dictionary_source_options(i).SerializeAsString() !=
            config.external_dictionary_source_options(i).SerializeAsString();
      }
    }
    if (external_changed) {
      QMessageBox::warning(
          this, windowTitle(),
          QStringLiteral("編集中に変換候補辞書の設定が更新されました。"
                         "\n上書きを防ぐため、もう一度開いて設定してください。"));
      return;
    }
    config::Config pending = latest_config;
    pending.set_enable_external_dictionary(enabled);
    config::SetExternalDictionarySources(sources, &pending);
    config::Config committed;
    const auto result = client_->CompareAndSetConfig(latest_config, pending,
                                                     &committed);
    if (result == commands::Output::CONFIG_UPDATE_CONFLICT) {
      QMessageBox::warning(
          this, windowTitle(),
          QStringLiteral("編集中に Mozkey の設定が更新されました。"
                         "\n上書きを防ぐため、もう一度開いて設定してください。"));
    } else if (result == commands::Output::CONFIG_UPDATE_UNKNOWN) {
      QMessageBox::warning(
          this, windowTitle(),
          QStringLiteral("変換候補辞書の設定の保存結果を確認できませんでした。"
                         "\nもう一度開いて現在の設定を確認してください。"));
    } else if (result != commands::Output::CONFIG_UPDATE_SUCCESS) {
      QMessageBox::warning(this, windowTitle(),
                           QStringLiteral("変換候補辞書の設定を保存できませんでした。"));
    }
  });

  // Cosmetic tweaks for Mac.
#ifdef __APPLE__
  dic_list_->setAttribute(Qt::WA_MacShowFocusRect, false);
  dic_list_->setAutoFillBackground(true);
  dic_list_->setFrameStyle(QFrame::NoFrame);

  dic_content_->setFrameStyle(QFrame::NoFrame);
  dic_content_->setShowGrid(false);
#endif  // __APPLE__

  dic_content_->setWordWrap(false);
  dic_content_->verticalHeader()->hide();
  dic_content_->horizontalHeader()->setStretchLastSection(true);
  dic_content_->horizontalHeader()->setSortIndicatorShown(true);
  dic_content_->horizontalHeader()->setHighlightSections(false);
  dic_content_->setAlternatingRowColors(true);

  // We fix the row height so that paint() is executed faster.
  // This changes allows DictionaryTool handle about 1M words.
  dic_content_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
  dic_content_->verticalHeader()->setDefaultSectionSize(
      GetTableHeight(dic_content_));

  // Get a list of POS and set a custom delagate that holds the list.
  const std::vector<std::string> tmp_pos_vec = pos_list_provider_.GetPosList();
  QStringList pos_list;
  for (const auto& pos : GrammarChoices(tmp_pos_vec)) pos_list.append(QUtf8(pos));
  dic_content_->setColumnCount(5);
  // Set the default POS. It should be "名詞".
  default_pos_ = QUtf8(tmp_pos_vec[pos_list_provider_.GetPosListDefaultIndex()]);
  DCHECK(default_pos_ == "名詞") << "The default POS is not 名詞";

  // Set up the main table widget for dictionary contents.
  QStringList header_labels;
  header_labels << tr("Reading") << tr("Word") << tr("Category")
                << tr("Comment") << Label("Conversion behavior", "変換時の扱い");
  dic_content_->setHorizontalHeaderLabels(header_labels);
  dic_content_->horizontalHeader()->moveSection(kBehavior, 3);
  dic_content_->horizontalHeaderItem(kBehavior)->setToolTip(Label(
      "Normal uses context. Prefer promotes a word. Pins apply to one matching segment across dictionaries.",
      "通常は文脈に応じて変換し、優先は上位に出しやすくします。固定は辞書をまたいで同じ読みと表記の単一文節に適用します。"));

#ifdef __APPLE__
  // This is a workaround for MacOSX.
  // QKeysequence::Delete doesn't work on Mac,
  // so we set the key sequence directly.
  QShortcut* shortcut1 =
      new QShortcut(QKeySequence(Qt::Key_Backspace), dic_content_);
  // Qt::CTRL = Command key
  // Command+Backspace = delete
  QShortcut* shortcut2 =
      new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Backspace), dic_content_);
  shortcut1->setContext(Qt::WidgetShortcut);
  connect(shortcut1, SIGNAL(activated()), this, SLOT(DeleteWord()));
  shortcut2->setContext(Qt::WidgetShortcut);
  connect(shortcut2, SIGNAL(activated()), this, SLOT(DeleteWord()));
#else   // __APPLE__
  QShortcut* shortcut =
      new QShortcut(QKeySequence(QKeySequence::Delete), dic_content_);
  shortcut->setContext(Qt::WidgetShortcut);
  connect(shortcut, SIGNAL(activated()), this, SLOT(DeleteWord()));
#endif  // __APPLE__

  dic_content_->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(dic_content_, SIGNAL(customContextMenuRequested(const QPoint&)), this,
          SLOT(OnContextMenuRequestedForContent(const QPoint&)));
  connect(dic_content_->horizontalHeader(), SIGNAL(sectionClicked(int)), this,
          SLOT(OnHeaderClicked(int)));

  dic_list_->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(dic_list_, SIGNAL(customContextMenuRequested(const QPoint&)), this,
          SLOT(OnContextMenuRequestedForList(const QPoint&)));

  // Set up the menu for dictionary related operations.
  new_action_ = dic_menu_->addAction(tr("New dictionary..."));
  rename_action_ = dic_menu_->addAction(tr("Rename dictionary..."));
  delete_action_ = dic_menu_->addAction(tr("Delete dictionary"));
  use_dictionary_ = dic_menu_->addAction(Label("Use in conversion", "この辞書を変換に使う"));
  use_dictionary_->setCheckable(true);
  connect(use_dictionary_, &QAction::triggered, this, &DictionaryTool::SetInternalEnabled);
  import_create_action_ =
      files->addAction(tr("Import as new dictionary..."));
  import_append_action_ =
      files->addAction(tr("Import to current dictionary..."));
#if defined(_WIN32) || defined(__APPLE__) || \
    (defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS))
  auto* link_file = files->addAction(Label("Link an external file…", "外部ファイルとして追加…"));
  connect(link_file, &QAction::triggered, this,
          [this] { OpenDictionaryFile(FileUse::kLink); });
#endif  // desktop local lexicon reader
  export_action_ = new QAction(tr("Export current dictionary..."), files);

  // add Import from MS-IME's dictionary
#ifdef _WIN32
  files->addSeparator();
  import_default_ime_action_ = files->addAction(
      tr("Import from %1's user dictionary...").arg("Microsoft IME"));
#endif  // _WIN32

  dic_menu_button_->setMenu(dic_menu_);
  connect(new_action_, SIGNAL(triggered()), this, SLOT(CreateDictionary()));
  connect(rename_action_, SIGNAL(triggered()), this, SLOT(RenameDictionary()));
  connect(delete_action_, SIGNAL(triggered()), this, SLOT(DeleteDictionary()));
#if defined(_WIN32) || defined(__APPLE__) || \
    (defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS))
  import_create_action_->setText(Label("Import into a new dictionary…", "新しい辞書にインポート…"));
  import_append_action_->setText(Label("Import into this dictionary…", "選択中の辞書にインポート…"));
  export_action_->setText(Label("Export this dictionary…", "選択中の辞書をエクスポート…"));
  connect(import_create_action_, &QAction::triggered, this,
          [this] { OpenDictionaryFile(FileUse::kCreate); });
  connect(import_append_action_, &QAction::triggered, this,
          [this] { OpenDictionaryFile(FileUse::kAppend); });
  // Preserve the original streaming import for files above the preview limit.
  auto* legacy = files->addMenu(Label("Classic import", "従来のインポート（大容量・優先）"));
  connect(legacy->addAction(tr("Import as new dictionary...")), &QAction::triggered,
          this, &DictionaryTool::ImportAndCreateDictionary);
  legacy_append_ = legacy->addAction(tr("Import to current dictionary..."));
  connect(legacy_append_, &QAction::triggered,
          this, &DictionaryTool::ImportAndAppendDictionary);
#else
  connect(import_create_action_, SIGNAL(triggered()), this,
          SLOT(ImportAndCreateDictionary()));
  connect(import_append_action_, SIGNAL(triggered()), this,
          SLOT(ImportAndAppendDictionary()));
#endif
  files->addSeparator();
  files->addAction(export_action_);
  connect(export_action_, SIGNAL(triggered()), this, SLOT(ExportDictionary()));

#ifdef _WIN32
  connect(import_default_ime_action_, SIGNAL(triggered()), this,
          SLOT(ImportFromDefaultIME()));
#endif  // _WIN32

  SetupBrowser(pos_list);
  auto* spacer = new QWidget(this);
  spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  toolbar_->addWidget(spacer);
  toolbar_->addWidget(external_settings_button);

  // Signals and slots to connect buttons to actions.
  connect(new_word_button_, SIGNAL(clicked()), this, SLOT(AddWord()));
  connect(delete_word_button_, SIGNAL(clicked()), this, SLOT(DeleteWord()));

  // When empty area of Dictionary Table is clicked,
  // insert a new word. This is only enabled on Mac
  connect(dic_content_, SIGNAL(emptyAreaClicked()), this, SLOT(AddWord()));

  // Signals and slots to update state of objects on the window in
  // response to change of selection/data of items.
  connect(dic_list_, SIGNAL(itemSelectionChanged()), this,
          SLOT(OnDictionarySelectionChanged()));

  connect(dic_content_, &QTableWidget::itemSelectionChanged, this, [this] {
    delete_word_button_->setEnabled(current_dic_id_ && dic_content_->selectionModel()->hasSelection());
  });

  // Initialize the list widget for a list of dictionaries.
  InitDictionaryList();
  if (dic_list_->count() != 0) {
    dic_list_->setCurrentRow(0);
  } else {
    // Make sure that the table widget is initialized when there is no
    // dictionary.
    OnDictionarySelectionChanged();
  }

  // Measure the table itself, not the whole window (which includes the tree).
  const int em = dic_content_->fontMetrics().height();
  const int available = screen() ? screen()->availableGeometry().width() : width();
  resize(std::min(available * 19 / 20,
                  std::max({width(), 63 * em, toolbar_->sizeHint().width() + em})), height());
  splitter_->setSizes({width() / 5, width() * 4 / 5});
  splitter_->setStretchFactor(1, 1);
  auto* header = dic_content_->horizontalHeader();
  header->setStretchLastSection(false);
  header->setMinimumSectionSize(3 * em);
  dic_content_->setColumnWidth(2, 6 * em);
  int behavior_width = header->fontMetrics().horizontalAdvance(
      dic_content_->horizontalHeaderItem(kBehavior)->text());
  for (const auto& label : Policies()) {
    behavior_width = std::max(behavior_width,
        dic_content_->fontMetrics().horizontalAdvance(label));
  }
  dic_content_->setColumnWidth(kBehavior, behavior_width + 2 * em);
  for (int col : {0, 1, 3}) header->setSectionResizeMode(col, QHeaderView::Stretch);

  sort_state_.sorted = false;

  // If this is the first time for the user dictionary is used, create
  // a default dictionary.
  if (absl::Status s = storage_->Exists(); !s.ok()) {
    LOG_IF(ERROR, !absl::IsNotFound(s))
        << "Cannot check if the storage file exists: " << s;
    CreateDictionaryHelper(tr("User Dictionary 1"));
  }

  // for Mac-like style
#ifdef __APPLE__
  setUnifiedTitleAndToolBarOnMac(true);
#endif  // __APPLE__

  StartMonitoringUserEdit();
  UpdateUIStatus();

  GuiUtil::ReplaceWidgetLabels(this);
  qApp->installEventFilter(this);
}

void DictionaryTool::closeEvent(QCloseEvent* event) {
  if (!is_available_) return;
  if (editing_policy_) {
    event->ignore();
    return;
  }
  // QEvent::ApplicationDeactivate is not emitted here.

  // Change the focus so that the last incomplete itmes on
  // TableView is submitted to the model
  dic_menu_button_->setFocus(Qt::MouseFocusReason);

  SyncToStorage();

  absl::Status status = SaveAndReloadServer();

  if (!status.ok() && !absl::IsResourceExhausted(status)) {
    event->ignore();
    QMessageBox::critical(this, window_title_,
        Label("Save failed. Please retry.", "保存できません。辞書を開いたままにします。"));
    return;
  }
  if (absl::IsResourceExhausted(status)) {
    QMessageBox::warning(
        this, window_title_,
        tr("Making dangerously large user dictionary file. "
           "If the dictionary file turns out to be larger than 256Mbyte, "
           "the dictionary loader skips to handle all the words to prevent "
           "the converter from being halted."));
  }
}

void DictionaryTool::OnDeactivate() {
  if (!is_available_ || editing_policy_ || !monitoring_user_edit_) return;
  SyncToStorage();
  SaveAndReloadServer().IgnoreError();
}

bool DictionaryTool::eventFilter(QObject* obj, QEvent* event) {
  if (event->type() == QEvent::ToolTip && obj == dic_content_->viewport()) {
    auto* help = static_cast<QHelpEvent*>(event);
    auto* cell = dic_content_->itemAt(help->pos());
    if (cell && cell->column() == 3 &&
        dic_content_->fontMetrics().horizontalAdvance(cell->text()) + 8 >
            dic_content_->columnWidth(3)) {
      QToolTip::showText(help->globalPos(), cell->text().toHtmlEscaped(),
                         dic_content_->viewport(), dic_content_->visualItemRect(cell));
      return true;
    }
  }
  // When application focus leaves, reload the server so
  // that new dictionary can be loaded.
  // This is an approximation of dynamic relading.
  //
  // We cannot call OnDeactivate() inside event filter,
  // as pending changes are not correctly synced to the disk.
  // Seems that all pending changes are committed to the UI
  // AFTER DictionaryTool receives ApplicationDeactivate event.
  // Here we delayed the execution of OnDeactivate() using QTimer.
  // This is a workaround for http://b/2190275.
  // TODO(taku): Find out a better way.
  if (event->type() == QEvent::ApplicationDeactivate) {
    constexpr int kDelayOnDeactivateTime = 200;
    QTimer::singleShot(kDelayOnDeactivateTime, this, SLOT(OnDeactivate()));
  }
  return QWidget::eventFilter(obj, event);
}

void DictionaryTool::OnDictionarySelectionChanged() {
  SyncToStorage();

  DictionaryInfo dic_info = current_dictionary();
  ShowEditor();
  if (dic_info.item == nullptr) {
    current_dic_id_ = 0;
    StopMonitoringUserEdit();
    dic_content_->clearContents();
    dic_content_->setRowCount(0);
    dic_content_->setEnabled(false);
    StartMonitoringUserEdit();
    new_word_button_->setEnabled(false);
    delete_word_button_->setEnabled(false);
    rename_action_->setEnabled(false);
    delete_action_->setEnabled(false);
    import_append_action_->setEnabled(false);
    export_action_->setEnabled(false);
    UpdateUIStatus();
  } else {
    current_dic_id_ = dic_info.id;
    max_entry_size_ = mozc::UserDictionaryStorage::max_entry_size();
    SetupDicContentEditor(dic_info);
  }
}

void DictionaryTool::SetupDicContentEditor(const DictionaryInfo& dic_info) {
  UserDictionary* dic = storage_->GetUserDictionary(dic_info.id);

  if (dic == nullptr) {
    LOG(ERROR) << "Failed to load the dictionary: " << dic_info.id;
    ReportError();
    return;
  }

  ClearSearch();
  // Update the main table widget for dictionary contents.
  StopMonitoringUserEdit();

  rename_action_->setEnabled(true);
  delete_action_->setEnabled(true);
  import_append_action_->setEnabled(true);
  export_action_->setEnabled(true);

  setUpdatesEnabled(false);

  dic_content_->clearContents();
  pins_ = engine::PinnedCandidateStore::Instance().Snapshot();
  // Status is a snapshot taken when switching dictionaries, never per row.
  lexicon_status_.clear();
  if (std::any_of(dic->entries().begin(), dic->entries().end(),
                  [](const auto& e) { return e.contextual(); })) {
    config::Config settings;
    commands::LocalLexiconReport report;
    if (!client_->GetLocalLexiconReport(&settings, &report)) {
      lexicon_status_ = Label("Context status unknown", "通常登録語の状態不明");
    } else {
      lexicon_status_ = LocalLexiconPauseReason(settings);
      if (lexicon_status_.isEmpty()) {
        lexicon_status_ = Label("Context entries available",
                                "通常の語彙として変換できます");
      }
      if (report.context_entries_skipped()) {
        lexicon_status_ += Label(" Some context entries skipped", " 未反映の通常登録語あり");
      }
    }
  }
  dic_content_->setRowCount(dic->entries_size());

  {
    std::unique_ptr<QProgressDialog> progress(CreateProgressDialog(
        tr("Updating the current view data..."), this, dic->entries_size()));

    for (size_t i = 0; i < dic->entries_size(); ++i) {
      const UserDictionary::Entry& entry = dic->entries(i);
      dic_content_->setItem(i, 0, new QTableWidgetItem(QUtf8(entry.key())));
      dic_content_->setItem(i, 1, new QTableWidgetItem(QUtf8(entry.value())));
      dic_content_->setItem(
          i, 2,
          new QTableWidgetItem(
              QUtf8(dictionary::UserPos::GetStringPosType(user_dictionary::GrammarOf(entry)))));
      dic_content_->setItem(i, 3, new QTableWidgetItem(QUtf8(entry.comment())));
      SetupPolicy(i, user_dictionary::PolicyOf(entry), i);
      progress->setValue(i);
    }
  }

  setUpdatesEnabled(true);
  dic_content_->repaint();
  dic_content_->setEnabled(true);

  StartMonitoringUserEdit();

  // Update state of other GUI components.
  UpdateUIStatus();

  const bool dictionary_is_full = dic_content_->rowCount() >= max_entry_size_;
  new_word_button_->setEnabled(!dictionary_is_full);

  modified_ = false;
}

void DictionaryTool::CreateDictionary() {
  const int max_size =
      static_cast<int>(mozc::UserDictionaryStorage::max_dictionary_size());
  if (dic_list_->count() >= max_size) {
    QMessageBox::critical(
        this, window_title_,
        tr("You can't have more than %1 dictionaries.").arg(max_size));
    return;
  }

  const QString dic_name =
      PromptForDictionaryName(QString(), tr("Name of the new dictionary"));
  if (dic_name.isEmpty()) {
    return;  // canceld by user
  }

  SyncToStorage();

  CreateDictionaryHelper(dic_name);
}

void DictionaryTool::DeleteDictionary() {
  DictionaryInfo dic_info = current_dictionary();
  if (dic_info.item == nullptr) {
    QMessageBox::information(this, window_title_,
                             tr("No dictionary is selected."));
    return;
  }

  if (QMessageBox::question(
          this, window_title_,
          tr("Do you want to delete %1?").arg(dic_info.item->text()) +
              Label(" Pins are kept.", " 候補の固定は残ります。"),
          QMessageBox::Yes | QMessageBox::No,
          QMessageBox::No) != QMessageBox::Yes) {
    return;
  }

  if (absl::Status s = storage_->DeleteDictionary(dic_info.id); !s.ok()) {
    LOG(ERROR) << "Failed to delete the dictionary. " << s;
    ReportError(s);
    return;
  }

  modified_ = false;
  QListWidgetItem* item = dic_list_->takeItem(dic_info.row);
  delete item;

  UpdateUIStatus();
}

void DictionaryTool::RenameDictionary() {
  DictionaryInfo dic_info = current_dictionary();
  if (dic_info.item == nullptr) {
    QMessageBox::information(this, window_title_,
                             tr("No dictionary is selected."));
    return;
  }

  const QString dic_name = PromptForDictionaryName(
      dic_info.item->text(), tr("New name of the dictionary"));
  if (dic_name.isEmpty()) {
    return;
  }

  if (entry_behavior::ReservedName(this, dic_name)) return;
  if (absl::Status s =
          storage_->RenameDictionary(dic_info.id, dic_name.toStdString());
      !s.ok()) {
    LOG(ERROR) << "Failed to rename the dictionary. " << s;
    ReportError(s);
    return;
  }

  dic_info.item->setText(dic_name);

  UpdateUIStatus();
}

void DictionaryTool::ImportAndCreateDictionary() {
  const int max_size =
      static_cast<int>(mozc::UserDictionaryStorage::max_dictionary_size());
  if (dic_list_->count() >= max_size) {
    QMessageBox::critical(
        this, window_title_,
        tr("You can't have more than %1 dictionaries.").arg(max_size));
    return;
  }

  // Get necessary information from the user.
  if (import_dialog_->ExecInCreateMode() != QDialog::Accepted) {
    LOG(WARNING) << "Cancele by the user.";
    return;
  }

  ImportHelper(0,  // dic_id == 0 means that "CreateNewDictionary" mode
               import_dialog_->dic_name(), import_dialog_->file_name(),
               import_dialog_->ime_type(), import_dialog_->encoding_type());
}

void DictionaryTool::ImportAndAppendDictionary() {
  DictionaryInfo dic_info = current_dictionary();
  if (dic_info.item == nullptr) {
    LOG(WARNING) << "No dictionary to import is selected";
    QMessageBox::information(this, window_title_,
                             tr("No dictionary is selected."));
    return;
  }

  if (dic_content_->rowCount() >= max_entry_size_) {
    QMessageBox::critical(this, window_title_,
                          tr("You can't have more than %1 "
                             "words in one dictionary.")
                              .arg(max_entry_size_));
    return;
  }

  if (import_dialog_->ExecInAppendMode() != QDialog::Accepted) {
    LOG(WARNING) << "Cancele by the user.";
    return;
  }

  ImportHelper(dic_info.id, dic_info.item->text(), import_dialog_->file_name(),
               import_dialog_->ime_type(), import_dialog_->encoding_type());
}

void DictionaryTool::ReportImportError(absl::Status status,
                                       const QString& dic_name,
                                       int added_entries_size) {
  switch (status.raw_code()) {
    case user_dictionary::OK:
      QMessageBox::information(this, window_title_,
                               tr("%1 entries are imported to %2.")
                                   .arg(added_entries_size)
                                   .arg(dic_name));
      break;
    case user_dictionary::IMPORT_NOT_SUPPORTED:
      QMessageBox::information(this, window_title_,
                               tr("You have imported a file in an invalid or "
                                  "unsupported file format.\n\n"
                                  "Please check the file format. "
                                  "ATOK11 or older format is not supported by "
                                  "%1.")
                                   .arg(GuiUtil::ProductName()));
      break;
    case user_dictionary::IMPORT_TOO_MANY_WORDS:
      QMessageBox::information(
          this, window_title_,
          tr("%1 doesn't have enough space to import all words in "
             "the file. First %2 entries "
             "are imported.")
              .arg(dic_name)
              .arg(added_entries_size));
      break;
    case user_dictionary::IMPORT_INVALID_ENTRIES:
      QMessageBox::information(
          this, window_title_,
          tr("%1 entries are imported to %2.\n\nSome imported "
             "words were not recognized by %3. "
             "Please check the original import file.")
              .arg(added_entries_size)
              .arg(dic_name)
              .arg(window_title_));
      break;
    case user_dictionary::IMPORT_FATAL:
      QMessageBox::critical(this, window_title_,
                            tr("Failed to open user dictionary"));
      break;
    default:
      break;
  }
}

void DictionaryTool::ImportHelper(uint64_t dic_id, const QString& dic_name,
                                  const QString& file_name,
                                  user_dictionary::IMEType ime_type,
                                  user_dictionary::EncodingType encoding_type) {
  if (!IsReadableToImport(file_name)) {
    LOG(ERROR) << "File is not readable to import.";
    QMessageBox::critical(this, window_title_,
                          tr("Can't open %1.").arg(file_name));
    return;
  }

  const std::string dic_name_str = dic_name.toStdString();
  if (dic_id == 0) {
    if (entry_behavior::ReservedName(this, dic_name)) return;
    absl::StatusOr<uint64_t> s = storage_->CreateDictionary(dic_name_str);
    if (!s.status().ok()) {
      LOG(ERROR) << "Failed to create the dictionary.";
      ReportError(s.status());
      return;
    }
    dic_id = s.value();
  }

  UserDictionary* dic = storage_->GetUserDictionary(dic_id);

  if (dic == nullptr) {
    LOG(ERROR) << "Cannot find dictionary id: " << dic_id;
    ReportError();
    return;
  }

  if (dic->name() != dic_name_str) {
    LOG(ERROR) << "Dictionary name is inconsistent";
    ReportError();
    return;
  }

  // Everything looks Okey so far. Now starting import operation.
  SyncToStorage();

  // Open dictionary
  std::unique_ptr<user_dictionary::TextLineIteratorInterface> iter(
      CreateTextLineIterator(encoding_type, file_name.toStdString(), this));
  if (iter == nullptr) {
    LOG(ERROR) << "CreateTextLineIterator returns nullptr";
    return;
  }

  const int old_size = dic->entries_size();
  const absl::Status status =
      user_dictionary::ImportFromTextLineIterator(ime_type, iter.get(), dic);

  const int added_entries_size = dic->entries_size() - old_size;

  // Update window state.
  InitDictionaryList();
  for (int row = 0; row < dic_list_->count(); ++row) {
    if (dic_id == dic_list_->item(row)->data(Qt::UserRole).toULongLong()) {
      dic_list_->setCurrentRow(row);
    }
  }

  UpdateUIStatus();

  ReportImportError(status, dic_name, added_entries_size);
}

void DictionaryTool::ImportFromDefaultIME() {
#ifdef _WIN32
  if (RunLevel::IsElevatedByUAC()) {
    // MS-IME's dictionary importer doesn't work if the current
    // process is already elevated by UAC. If user disables UAC<
    // it's not the case. Here we simply remove the MS-IME import function
    // if dictionary tool is UAC-elevated
    QMessageBox::warning(this, window_title_,
                         tr("Microsoft IME dictionary import function doesn't "
                            "work on UAC-elevated process."));
    return;
  }

  DictionaryInfo dic_info = current_dictionary();
  if (dic_info.item == nullptr) {
    LOG(WARNING) << "No dictionary to import is selected";
    QMessageBox::information(this, window_title_,
                             tr("No dictionary is selected."));
    return;
  }

  const QMessageBox::StandardButton answer = QMessageBox::information(
      this, window_title_,
      tr("All user-registered words in %1 "
         "are migrated into the "
         "current dictionary.")
          .arg("Microsoft IME"),
      QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel);
  if (answer != QMessageBox::Ok) {
    LOG(WARNING) << "Cancele by the user.";
    return;
  }

  SyncToStorage();

  UserDictionary* dic = storage_->GetUserDictionary(dic_info.id);
  DCHECK(dic);

  const int old_size = dic->entries_size();

  absl::Status status = absl::OkStatus();
  {
    std::unique_ptr<user_dictionary::InputIteratorInterface> iter(
        MSIMEUserDictionarImporter::Create());
    if (iter) {
      status = user_dictionary::ImportFromIterator(iter.get(), dic);
    }
  }

  const int added_entries_size = dic->entries_size() - old_size;

  OnDictionarySelectionChanged();
  UpdateUIStatus();

  ReportImportError(status, dic_info.item->text(), added_entries_size);
#endif  // _WIN32
}

void DictionaryTool::ExportDictionary() {
  DictionaryInfo dic_info = current_dictionary();
  if (dic_info.item == nullptr) {
    LOG(WARNING) << "No dictionary to export is selected";
    QMessageBox::information(this, window_title_,
                             tr("No dictionary is selected."));
    return;
  }

  const QString native = Label("Mozkey TSV v1 (*.tsv)", "Mozkey 拡張TSV v1（扱いを保持） (*.tsv)");
  const QString compat = Label("Legacy text (*.txt)", "従来のテキスト (*.txt)");
  QString selected = native;
  const QString file_name = QFileDialog::getSaveFileName(
      this, tr("Export dictionary"), QDir::homePath(),
      native + ";;" + compat, &selected, QFileDialog::DontConfirmOverwrite);
  const bool preserve = selected != compat;
  if (file_name.isEmpty()) {
    return;
  }

  SyncToStorage();
  const UserDictionary* dic = storage_->GetUserDictionary(dic_info.id);
  if (!dic) return;
#ifdef _WIN32
  constexpr bool crlf = true;
#else
  constexpr bool crlf = false;
#endif
  if (preserve && !dictionary::CanRestoreExport(*dic, crlf)) {
    QMessageBox::warning(this, window_title_, Label(
        "Cannot restore this export. Check rows, encoding and size (1–1,000,000 rows, 64 MiB).",
        "復元できないため出力しません。文字・品詞と上限（1～100万行、64 MiB）を確認してください。"));
    return;
  }
  const auto note = preserve
      ? Label("Save word behavior and comments? Shared pins are excluded.",
              "単語の扱いとコメントを保存します。共有の先頭固定は含みません。")
      : Label("Legacy text can lose preferences, locale and the original POS. Pins are excluded.",
              "従来形式では優先・言語・特殊な扱いの元の品詞を失うことがあります。固定は含みません。");
  if (QMessageBox::question(this, window_title_, note,
          QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes) != QMessageBox::Yes) return;
  QFile output(file_name);
  // NewOnly is the final authority even if an alias appears after validation.
  if (!IsWritableToExport(file_name) ||
      !output.open(QIODevice::WriteOnly | QIODevice::NewOnly | QIODevice::Text)) {
    QMessageBox::warning(this, window_title_, Label(
        "Choose a new, unregistered file. Check permissions and server settings.",
        "未登録で存在しないファイル名を指定してください。権限と設定の取得状況も確認してください。"));
    return;
  }
  const std::string header = std::string(dictionary::kMozkeyHeader) + "\n";
  bool ok = !preserve || output.write(header.data(), static_cast<qint64>(header.size())) ==
                             static_cast<qint64>(header.size());
  for (const auto& entry : dic->entries()) {
    if (!ok) break;
    const std::string line = preserve ? dictionary::MozkeyLine(entry)
                                      : UserDictionaryStorage::ExportLine(entry);
    if (line.empty()) { ok = false; break; }
    const auto length = static_cast<qint64>(line.size());
    if (output.write(line.data(), length) != length) {
      ok = false;
      break;
    }
  }
  ok = ok && output.flush();
  output.close();
  if (!ok || output.error() != QFileDevice::NoError) {
    QMessageBox::critical(this, window_title_, Label(
        "Export failed. The new file may be incomplete.",
        "出力できませんでした。新しいファイルが不完全な可能性があります。"));
    return;
  }

  QMessageBox::information(this, window_title_,
                           tr("Dictionary export finished."));
}

void DictionaryTool::AddWord() {
  if (!current_dic_id_) return;
  ClearSearch();
  const int row = dic_content_->rowCount();
  if (row >= max_entry_size_) {
    QMessageBox::information(
        this, window_title_,
        tr("You can't have more than %1 words in one dictionary.")
            .arg(max_entry_size_));
    return;
  }

  dic_content_->insertRow(row);
  dic_content_->setItem(row, 0, new QTableWidgetItem(QString()));
  dic_content_->setItem(row, 1, new QTableWidgetItem(QString()));
  dic_content_->setItem(row, 2, new QTableWidgetItem(default_pos_));
  dic_content_->setItem(row, 3, new QTableWidgetItem(QString()));
  SetupPolicy(row, EntryPolicy::kPersonal, -1);
  modified_ = true;

  if (row + 1 >= max_entry_size_) {
    new_word_button_->setEnabled(false);
  }

  QTableWidgetItem* item = dic_content_->item(row, 0);
  dic_content_->setCurrentItem(item);
  dic_content_->editItem(item);

  UpdateUIStatus();
}

void DictionaryTool::GetSortedSelectedRows(std::vector<int>* rows) const {
  DCHECK(rows);
  rows->clear();

  const QList<QTableWidgetItem*> items = dic_content_->selectedItems();
  if (items.empty()) {
    return;
  }
  rows->reserve(items.count());
  for (int i = 0; i < items.size(); ++i) {
    if (!dic_content_->isRowHidden(items[i]->row())) rows->push_back(items[i]->row());
  }

  std::sort(rows->begin(), rows->end(), std::greater<int>());
  std::vector<int>::const_iterator end =
      std::unique(rows->begin(), rows->end());

  rows->resize(end - rows->begin());
}

QListWidgetItem* DictionaryTool::GetFirstSelectedDictionary() const {
  QList<QListWidgetItem*> selected_dicts = dic_list_->selectedItems();
  if (selected_dicts.isEmpty()) {
    return nullptr;
  }
  if (selected_dicts.size() > 1) {
    LOG(WARNING) << "Multiple items are selected.";
  }
  return selected_dicts[0];
}

void DictionaryTool::DeleteWord() {
  if (!current_dic_id_) return;
  std::vector<int> rows;
  GetSortedSelectedRows(&rows);
  if (rows.empty()) {
    return;
  }

  QString message;
  if (rows.size() == 1) {
    message = tr("Do you want to delete this word?");
  } else {
    message = tr("Do you want to delete the selected words?");
  }
  message += Label(" Pins are kept.", " 候補の固定は残ります。");
  if (QMessageBox::question(this, window_title_, message,
                            QMessageBox::Yes | QMessageBox::No,
                            QMessageBox::No) != QMessageBox::Yes) {
    return;
  }

  setUpdatesEnabled(false);

  {
    std::unique_ptr<QProgressDialog> progress(CreateProgressDialog(
        tr("Deleting the selected words..."), this, rows.size()));

    for (size_t i = 0; i < rows.size(); ++i) {
      dic_content_->removeRow(rows[i]);
      progress->setValue(i);
    }
  }

  setUpdatesEnabled(true);
  dic_content_->setEnabled(true);

  if (dic_content_->rowCount() < max_entry_size_) {
    new_word_button_->setEnabled(true);
  }

  UpdateUIStatus();
  dic_content_->repaint();

  modified_ = true;
}

void DictionaryTool::EditPos(const absl::string_view pos) {
  std::vector<int> rows;
  GetSortedSelectedRows(&rows);
  for (const int row : rows) {
    auto* item = dic_content_->item(row, 2);
    if (item->flags() & Qt::ItemIsEditable) item->setText(QUtf8(pos));
  }
}

void DictionaryTool::MoveTo(int dictionary_row) {
  UserDictionary* target_dict = nullptr;
  {
    const QListWidgetItem* selected_dict = GetFirstSelectedDictionary();
    if (selected_dict == nullptr) {
      return;
    }
    QListWidgetItem* target_dict_item = dic_list_->item(dictionary_row);
    DCHECK(target_dict_item);
    if (target_dict_item == selected_dict) {
      LOG(WARNING) << "Target dictionary is the current dictionary.";
      return;
    }

    target_dict = storage_->GetUserDictionary(
        target_dict_item->data(Qt::UserRole).toULongLong());
  }

  std::vector<int> rows;
  GetSortedSelectedRows(&rows);
  if (rows.empty()) {
    return;
  }

  const size_t target_max_entry_size =
      mozc::UserDictionaryStorage::max_entry_size();

  if (!target_dict) {
    ReportError();
    return;
  }
  if (target_dict->entries_size() + rows.size() > target_max_entry_size) {
    QMessageBox::critical(this, window_title_,
                          tr("Cannot move all the selected items.\n"
                             "The target dictionary can have maximum "
                             "%1 entries.")
                              .arg(target_max_entry_size));
    return;
  }

  setUpdatesEnabled(false);

  {
    // add |rows.size()| items and remove |rows.size()| items
    const int progress_max = rows.size() * 2;
    std::unique_ptr<QProgressDialog> progress(CreateProgressDialog(
        tr("Moving the selected words..."), this, progress_max));

    int progress_index = 0;
    if (target_dict) {
      for (size_t i = 0; i < rows.size(); ++i) {
        UserDictionary::Entry* entry = target_dict->add_entries();
        const int row = rows[i];
        ReadRow(row, entry);
        progress->setValue(progress_index);
        ++progress_index;
      }
    }
    for (size_t i = 0; i < rows.size(); ++i) {
      dic_content_->removeRow(rows[i]);
      progress->setValue(progress_index);
      ++progress_index;
    }
  }

  setUpdatesEnabled(true);
  dic_content_->setEnabled(true);

  UpdateUIStatus();
  dic_content_->repaint();

  modified_ = true;
}

void DictionaryTool::EditComment() {
  const QList<QTableWidgetItem*> items = dic_content_->selectedItems();
  if (items.empty()) {
    return;
  }

  bool ok = false;
  const QString new_comment = QInputDialog::getText(
      this, window_title_, tr("New comment"), QLineEdit::Normal, QString(), &ok,
      Qt::WindowTitleHint | Qt::WindowSystemMenuHint);

  if (!ok) {
    return;
  }

  std::vector<int> rows;
  GetSortedSelectedRows(&rows);
  setUpdatesEnabled(false);
  for (int row : rows) dic_content_->item(row, 3)->setText(new_comment);

  setUpdatesEnabled(true);
  dic_content_->setEnabled(true);
}

void DictionaryTool::CloseWindow() {
  // move the focus to the close button to submit all incomplete inputs in
  // the word cells. http://b/211766
  // This is reuqired for MacOSX
  new_word_button_->setFocus();
  this->close();
}

void DictionaryTool::SetupPolicy(int row, EntryPolicy policy, int original) {
  const QSignalBlocker blocked(dic_content_);
  auto* cell = new QTableWidgetItem;
  cell->setData(Qt::UserRole, static_cast<int>(policy));
  cell->setData(kSourceRow, original);
  dic_content_->setItem(row, kBehavior, cell);
  RenderPolicy(row);
}

void DictionaryTool::RenderPolicy(int row) {
  const QSignalBlocker blocked(dic_content_);
  auto* cell = dic_content_->item(row, kBehavior);
  const auto base = static_cast<EntryPolicy>(cell->data(Qt::UserRole).toInt());
  bool pinned = false;
  if (CanUsePin(base) && pins_ && !pins_->empty()) {
    const auto it = pins_->find(PinReading(dic_content_->item(row, 0)->text()));
    pinned = it != pins_->end() &&
             it->second == dic_content_->item(row, 1)->text().toStdString();
  }
  const auto shown = pinned ? EntryPolicy::kPin : base;
  cell->setText(Policies().at(static_cast<int>(shown)));
  if (pinned) {
    cell->setToolTip(Label("Shared pin. Underlying behavior: ", "固定前の扱い　") +
                     Policies().at(static_cast<int>(base)));
  } else if (base == EntryPolicy::kContext && !lexicon_status_.isEmpty()) {
    cell->setToolTip(entry_behavior::Description(base) + QStringLiteral("\n") +
                     lexicon_status_);
  } else {
    cell->setToolTip(entry_behavior::Description(base));
  }
  for (int col : {0, 1}) {
    auto* part = dic_content_->item(row, col);
    part->setFlags(part->flags().setFlag(Qt::ItemIsEditable, !pinned));
  }
  auto* pos = dic_content_->item(row, 2);
  if (!CanUsePin(base) && !pos->data(Qt::UserRole).isValid()) {
    pos->setData(Qt::UserRole, pos->text());
    pos->setText(QStringLiteral("—"));
  } else if (CanUsePin(base) && pos->data(Qt::UserRole).isValid()) {
    pos->setText(pos->data(Qt::UserRole).toString());
    pos->setData(Qt::UserRole, QVariant());
  }
  pos->setFlags(pos->flags().setFlag(Qt::ItemIsEditable, CanUsePin(base)));
}

void DictionaryTool::ReadRow(int row, UserDictionary::Entry* entry,
                             UserDictionary* transferring) {
  const auto* cell = dic_content_->item(row, kBehavior);
  const int src = cell->data(kSourceRow).toInt();
  // The source index travels with the row across sorting and removal.
  if (src >= 0 && transferring && src < transferring->entries_size()) {
    // During a rebuild every surviving source row is consumed exactly once.
    // Transfer the old message, including locale and unknown extension fields.
    entry->Swap(transferring->mutable_entries(src));
  } else if (src >= 0) {
    const auto* dic = storage_->GetUserDictionary(current_dic_id_);
    if (dic && src < dic->entries_size()) *entry = dic->entries(src);
  }
  entry->set_key(dic_content_->item(row, 0)->text().toStdString());
  entry->set_value(dic_content_->item(row, 1)->text().toStdString());
  entry->set_comment(dic_content_->item(row, 3)->text().toStdString());
  const auto* pos = dic_content_->item(row, 2);
  const auto grammar = pos->data(Qt::UserRole).isValid()
                           ? pos->data(Qt::UserRole).toString() : pos->text();
  const auto type = dictionary::UserPos::ToPosType(grammar.toStdString());
  user_dictionary::SetPolicy(
      static_cast<EntryPolicy>(cell->data(Qt::UserRole).toInt()),
      UserDictionary::PosType_IsValid(type) ? type : UserDictionary::NOUN,
      entry);
  user_dictionary::SanitizeEntry(entry);
}

void DictionaryTool::ChangePolicy(int row, bool explain) {
  const QSignalBlocker blocked(dic_content_);
  const QScopedValueRollback<bool> busy(editing_policy_, true);
  auto* cell = dic_content_->item(row, kBehavior);
  const int next = Policies().indexOf(cell->text());
  RenderPolicy(row);  // Restore the last confirmed state before any prompt.
  if (next < 0 || cell->text() == Policies().at(next)) return;
  const auto requested = static_cast<EntryPolicy>(next);
  const bool pin = requested == EntryPolicy::kPin;
  const bool unpin = cell->text() == Policies().at(static_cast<int>(EntryPolicy::kPin));
  const auto base = static_cast<EntryPolicy>(cell->data(Qt::UserRole).toInt());
  if (!pin && !unpin) {
    if (explain && requested == EntryPolicy::kContext) {
      entry_behavior::ExplainPause(this, *client_);
    }
    cell->setData(Qt::UserRole, next);
    RenderPolicy(row);
    modified_ = true;
    return;
  }

  auto& store = engine::PinnedCandidateStore::Instance();
  if (!pins_ || !CanUsePin(base)) {
    QMessageBox::warning(this, window_title_, !pins_
        ? Label("Cannot read pins. Reopen the dictionary.", "固定の情報を読み込めません。辞書を開き直してください。")
        : Label("First select personal or contextual conversion.", "先に「優先」または「通常」を選んでください。"));
    return;
  }
#ifdef _WIN32
  if (RunLevel::IsElevatedByUAC()) {
    QMessageBox::warning(this, window_title_,
        Label("Reopen without administrator privileges.", "管理者権限を使わずに開き直してください。"));
    return;
  }
#endif
  UserDictionary::Entry entry;
  ReadRow(row, &entry);
  if (!user_dictionary::ValidateEntry(entry).ok() ||
      entry.key() != dic_content_->item(row, 0)->text().toStdString() ||
      entry.value() != dic_content_->item(row, 1)->text().toStdString()) {
    QMessageBox::warning(this, window_title_,
        Label("Check the reading and word.", "読みと単語を確認してください。"));
    return;
  }
  const std::string key = PinReading(dic_content_->item(row, 0)->text());
  std::optional<std::string> expected;
  if (const auto it = pins_->find(key); it != pins_->end()) expected = it->second;
  if (!entry_behavior::ConfirmPin(this, pin)) return;

  SyncToStorage();
  const auto first_save = storage_->Save();
  const auto reload = [this] {
    return !client_->PingServer() ||
           (client_->CheckVersionOrRestartServer() && client_->Reload());
  };
  if (!first_save.ok()) {
    if (absl::IsResourceExhausted(first_save)) reload();
    QMessageBox::warning(this, window_title_,
        Label("Check dictionary save status. Pin unchanged.", "辞書の保存状態を確認してください。固定は変更していません。"));
    return;
  }
  const bool changed = pin ? store.PinIfUnchanged(key, entry.value(), expected)
                           : store.Unpin(key, entry.value());
  pins_ = store.Snapshot();
  if (changed && unpin && requested != base) {
    if (requested == EntryPolicy::kContext) {
      entry_behavior::ExplainPause(this, *client_);
    }
    cell->setData(Qt::UserRole, next);
    modified_ = true;
    SyncToStorage();
  }
  for (int i = 0; i < dic_content_->rowCount(); ++i) RenderPolicy(i);
  if (!changed) {
    reload();
    QMessageBox::warning(this, window_title_,
        Label("Pin changed elsewhere or could not be written. Check the current state.",
              "固定の競合または保存エラーです。固定状態を確認してください。"));
    return;
  }
  bool saved = true;
  if (unpin && requested != base) {
    const auto status = storage_->Save();
    saved = status.ok();
    if (!saved && !absl::IsResourceExhausted(status)) {
      // Only the pin removal succeeded. Do not retry the failed policy
      // silently when the window is closed.
      cell->setData(Qt::UserRole, static_cast<int>(base));
      RenderPolicy(row);
      modified_ = true;
      SyncToStorage();
    }
  }
  const bool refreshed = reload();
  if (!saved || !refreshed || !pins_) {
    QMessageBox::warning(this, window_title_,
        Label("Pin updated. Check dictionary save and server reload before continuing.",
              "固定は変更済みです。辞書の保存または再読み込みを確認できません。"));
  }
}

void DictionaryTool::OnItemChanged(QTableWidgetItem* item) {
  RefreshSearch();
  if (item->column() == kBehavior) {
    ChangePolicy(item->row());
    sort_state_.sorted = false;
    return;
  }
  if (item->column() <= 1 && dic_content_->item(item->row(), kBehavior)) {
    RenderPolicy(item->row());
  }
  if (item->column() == 0 && !item->text().isEmpty() &&
      !user_dictionary::IsValidReading(item->text().toStdString())) {
    QMessageBox::critical(
        this, window_title_,
        tr("An invalid character is included in the reading."));
  }

  UpdateUIStatus();

  sort_state_.sorted = false;
  modified_ = true;
}

void DictionaryTool::OnHeaderClicked(int logicalIndex) {
  if (sort_state_.sorted && sort_state_.column == logicalIndex &&
      sort_state_.order == Qt::AscendingOrder) {
    dic_content_->sortItems(logicalIndex, Qt::DescendingOrder);
    sort_state_.order = Qt::DescendingOrder;
  } else {
    dic_content_->sortItems(logicalIndex, Qt::AscendingOrder);
    sort_state_.sorted = true;
    sort_state_.column = logicalIndex;
    sort_state_.order = Qt::AscendingOrder;
  }
  RefreshSearch();
}

void DictionaryTool::OnContextMenuRequestedForContent(const QPoint& pos) {
  QTableWidgetItem* item = dic_content_->itemAt(pos);
  // When the mouse pointer is not on an item of the table widget, we
  // don't show context menu.
  if (item == nullptr) {
    return;
  }

  std::vector<int> rows;
  GetSortedSelectedRows(&rows);
  if (std::find(rows.begin(), rows.end(), item->row()) == rows.end()) {
    dic_content_->clearSelection();
    dic_content_->setCurrentItem(item);
    dic_content_->selectRow(item->row());
    rows = {item->row()};
  }
  QMenu actions(this);
  QMenu* menu = &actions;
  QAction* add_action = menu->addAction(tr("Add a word"));

  // Count the number of selected words and create delete menu with an
  // appropriate text.
  const QList<QTableWidgetItem*> items = dic_content_->selectedItems();
  QString delete_menu_text = tr("Delete this word");
  QString move_to_menu_text = tr("Move this word to");
  if (!items.empty()) {
    const int first_row = items[0]->row();
    for (int i = 1; i < items.size(); ++i) {
      if (items[i]->row() != first_row) {
        // More than one words are selected.
        delete_menu_text = tr("Delete the selected words");
        move_to_menu_text = tr("Move the selected words to");
        break;
      }
    }
  }
  std::vector<std::pair<int, QAction*> > change_dictionary_actions;
  // "Move to" is available only when we have 2 or more dictionaries.
  if (dic_list_->count() > 1) {
    QMenu* move_to = menu->addMenu(move_to_menu_text);
    change_dictionary_actions.reserve(dic_list_->count() - 1);
    {
      const QListWidgetItem* selected_dict = GetFirstSelectedDictionary();
      if (selected_dict != nullptr) {
        for (size_t i = 0; i < dic_list_->count(); ++i) {
          QListWidgetItem* item = dic_list_->item(i);
          DCHECK(item);
          if (item == selected_dict) {
            // Do not add the current dictionary into the "Move to" list.
            continue;
          }
          change_dictionary_actions.push_back(
              std::make_pair(i, move_to->addAction(item->text())));
        }
      }
    }
  }
  QAction* delete_action = menu->addAction(delete_menu_text);

  menu->addSeparator();
  QMenu* change_category_to = menu->addMenu(tr("Change category to"));
  const auto pos_list = GrammarChoices(pos_list_provider_.GetPosList());
  std::vector<QAction*> change_pos_actions(pos_list.size());
  for (size_t i = 0; i < pos_list.size(); ++i) {
    change_pos_actions[i] = change_category_to->addAction(QUtf8(pos_list[i]));
  }
  auto* behavior = menu->addMenu(
      Label("Change conversion behavior", "変換時の扱いを変更"));
  const int pin = static_cast<int>(EntryPolicy::kPin);
  auto* first = dic_content_->item(rows.front(), kBehavior);
  int current = Policies().indexOf(first->text());
  bool includes_pin = false;
  bool includes_special = false;
  for (int row : rows) {
    const int shown = Policies().indexOf(dic_content_->item(row, kBehavior)->text());
    if (shown != current) current = -1;
    includes_pin |= shown == pin;
    includes_special |= !CanUsePin(static_cast<EntryPolicy>(
        dic_content_->item(row, kBehavior)->data(Qt::UserRole).toInt()));
  }
  const bool single = rows.size() == 1;
  const bool can_pin = single && pins_ && CanUsePin(
      static_cast<EntryPolicy>(first->data(Qt::UserRole).toInt()));
  for (int i = 0; i < Policies().size(); ++i) {
    auto* option = behavior->addAction(Policies().at(i));
    option->setData(i);
    option->setCheckable(true);
    option->setChecked(current == i);
    option->setToolTip(entry_behavior::Description(static_cast<EntryPolicy>(i)));
    option->setEnabled(i == pin ? can_pin :
        (single || (pins_ && !includes_pin && !includes_special)));
  }
  behavior->setToolTipsVisible(true);
  if (!single && (includes_pin || includes_special || !pins_)) {
    behavior->addSeparator();
    behavior->addAction(Label("Edit pinned or special entries individually",
                              "固定・特殊な行は個別に変更してください。固定の取得失敗時も一括変更はできません"))->setEnabled(false);
  }
  QAction* edit_comment_action = menu->addAction(tr("Edit comment"));

  QAction* selected_action = menu->exec(QCursor::pos());

  if (selected_action && selected_action->parent() == behavior) {
    const int choice = selected_action->data().toInt();
    if (choice == current) return;
    if (!single && QMessageBox::question(this, window_title_,
          Label("Change %1 selected words to %2?", "選択した %1 行を「%2」に変更しますか？")
              .arg(static_cast<qulonglong>(rows.size())).arg(Policies().at(choice)),
          QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
    const QSignalBlocker block(dic_content_);
    const QScopedValueRollback<bool> busy(editing_policy_, true);
    if (!single && choice == static_cast<int>(EntryPolicy::kContext))
      entry_behavior::ExplainPause(this, *client_);
    for (const int row : rows) {
      dic_content_->item(row, kBehavior)->setText(Policies().at(choice));
      ChangePolicy(row, single);
    }
    sort_state_.sorted = false;
    RefreshSearch();
  } else if (selected_action == add_action) {
    AddWord();
  } else if (selected_action == delete_action) {
    DeleteWord();
  } else if (selected_action == edit_comment_action) {
    EditComment();
  } else {
    bool found = false;
    for (int i = 0; i < change_pos_actions.size(); ++i) {
      if (selected_action == change_pos_actions[i]) {
        EditPos(pos_list[i]);
        found = true;
        break;
      }
    }
    if (!found) {
      for (int i = 0; i < change_dictionary_actions.size(); ++i) {
        if (selected_action == change_dictionary_actions[i].second) {
          MoveTo(change_dictionary_actions[i].first);
          found = true;
          break;
        }
      }
    }
  }
}

void DictionaryTool::OnContextMenuRequestedForList(const QPoint& pos) {
  QListWidgetItem* item = dic_list_->itemAt(pos);
  if (item == nullptr) {
    return;
  }

  QMenu actions(this);
  QMenu* menu = &actions;

  const auto id = item->data(Qt::UserRole).toULongLong();
  auto* dictionary = storage_->GetUserDictionary(id);
  if (!dictionary) return;
  dic_list_->setCurrentItem(item);
  auto* enabled = menu->addAction(Label("Use in conversion", "この辞書を変換に使う"));
  enabled->setCheckable(true);
  enabled->setChecked(!dictionary->disabled());
  enabled->setEnabled(dictionary->name() != user_dictionary::kHiddenCandidateDictionaryName);
  QAction* rename_action = menu->addAction(tr("Rename..."));
  QAction* delete_action = menu->addAction(tr("Delete"));
  QAction* import_action = menu->addAction(tr("Import to this dictionary..."));
  QAction* export_action = menu->addAction(tr("Export this dictionary..."));
  QAction* selected_action = menu->exec(QCursor::pos());

  if (selected_action == enabled) {
    SetInternalEnabled(enabled->isChecked());
  } else if ((rename_action != nullptr) && (selected_action == rename_action)) {
    RenameDictionary();
  } else if ((delete_action != nullptr) && (selected_action == delete_action)) {
    DeleteDictionary();
  } else if ((import_action != nullptr) && (selected_action == import_action)) {
#if defined(_WIN32) || defined(__APPLE__) || \
    (defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS))
    OpenDictionaryFile(FileUse::kAppend);
#else
    ImportAndAppendDictionary();
#endif
  } else if ((export_action != nullptr) && (selected_action == export_action)) {
    ExportDictionary();
  }
}

void DictionaryTool::SetInternalEnabled(bool enabled) {
  const auto current = current_dictionary();
  if (!current.item) return;
  auto* dictionary = storage_->GetUserDictionary(current.id);
  if (!dictionary || dictionary->name() == user_dictionary::kHiddenCandidateDictionaryName) return;
  SyncToStorage();
  const bool was_disabled = dictionary->disabled();
  if (enabled) dictionary->clear_disabled();
  else dictionary->set_disabled(true);
  const auto status = SaveAndReloadServer();
  if (!status.ok()) {
    if (!absl::IsResourceExhausted(status)) {
      if (was_disabled) dictionary->set_disabled(true);
      else dictionary->clear_disabled();
      UpdateUIStatus();
      ReportError(status);
      return;
    }
    ReportError(status);
  }
  current.item->setIcon(enabled ? QIcon() : style()->standardIcon(QStyle::SP_MediaPause));
  current.item->setToolTip(enabled ? QString() :
      Label("Disabled", "無効（共有の固定と学習履歴は残ります）"));
  UpdateUIStatus();
}

DictionaryTool::DictionaryInfo DictionaryTool::current_dictionary() const {
  DictionaryInfo retval = {-1, 0, nullptr};

  QListWidgetItem* selected_dict = GetFirstSelectedDictionary();
  if (selected_dict == nullptr) {
    return retval;
  }

  retval.row = dic_list_->row(selected_dict);
  retval.id = selected_dict->data(Qt::UserRole).toULongLong();
  retval.item = selected_dict;
  return retval;
}

void DictionaryTool::SyncToStorage() {
  if (current_dic_id_ == 0 || !modified_) {
    return;
  }

  UserDictionary* dic = storage_->GetUserDictionary(current_dic_id_);

  if (dic == nullptr) {
    LOG(ERROR) << "No save dictionary: " << current_dic_id_;
    return;
  }

  const QSignalBlocker blocked(dic_content_);
  UserDictionary rebuilt;
  // Sorting is presentation only. Keep storage order even after a later edit.
  const int count = dic_content_->rowCount();
  rebuilt.mutable_entries()->Reserve(count);
  std::vector<int> order(dic->entries_size(), -1);
  std::vector<int> added;
  for (int i = 0; i < count; ++i) {
    const int src = dic_content_->item(i, kBehavior)->data(kSourceRow).toInt();
    if (src >= 0 && src < dic->entries_size()) order[src] = i;
    else added.push_back(i);
  }
  const auto save = [&](int i) {
    ReadRow(i, rebuilt.add_entries(), dic);
    dic_content_->item(i, kBehavior)->setData(kSourceRow, rebuilt.entries_size() - 1);
  };
  for (int i : order) if (i >= 0) save(i);
  for (int i : added) save(i);
  dic->mutable_entries()->Swap(rebuilt.mutable_entries());

  modified_ = false;
}

void DictionaryTool::CreateDictionaryHelper(const QString& dic_name) {
  if (entry_behavior::ReservedName(this, dic_name)) return;
  absl::StatusOr<uint64_t> s =
      storage_->CreateDictionary(dic_name.toStdString());
  if (!s.status().ok()) {
    LOG(ERROR) << "Failed to create a new dictionary. " << s;
    ReportError(s.status());
    return;
  }

  const uint64_t new_dic_id = s.value();

  QListWidgetItem* item = new QListWidgetItem(dic_list_);
  DCHECK(item);
  item->setText(dic_name);
  item->setData(Qt::UserRole, QVariant(static_cast<qulonglong>(new_dic_id)));

  dic_list_->setCurrentRow(dic_list_->row(item));

  AddWord();
}

bool DictionaryTool::InitDictionaryList() {
  dic_list_->clear();
  for (size_t i = 0; i < storage_->dictionaries_size(); ++i) {
    QListWidgetItem* item = new QListWidgetItem(dic_list_);
    DCHECK(item);
    item->setText(QUtf8(storage_->dictionaries(i).name()));
    if (storage_->dictionaries(i).disabled()) {
      item->setIcon(style()->standardIcon(QStyle::SP_MediaPause));
      item->setToolTip(Label("Disabled", "無効（共有の固定と学習履歴は残ります）"));
    }
    item->setData(
        Qt::UserRole,
        QVariant(static_cast<qulonglong>(storage_->dictionaries(i).id())));
  }

  UpdateUIStatus();

  return true;
}

QString DictionaryTool::PromptForDictionaryName(const QString& text,
                                                const QString& label) {
  bool ok = false;
  QString dic_name;
  do {
    dic_name = QInputDialog::getText(
        this, window_title_, label, QLineEdit::Normal, text, &ok,
        // To disable context help on Windows.
        Qt::WindowTitleHint | Qt::WindowSystemMenuHint);
  } while (ok && dic_name.isEmpty());

  if (!ok) {
    LOG(WARNING) << "Canceled by the user.";
    return "";
  }

  return dic_name;
}

void DictionaryTool::ReportError(const absl::Status& s) {
  switch (s.raw_code()) {
    case mozc::user_dictionary::DICTIONARY_NAME_CONTAINS_INVALID_CHARACTER:
      LOG(ERROR) << "Dictionary name contains an invalid character.";
      QMessageBox::critical(
          this, window_title_,
          tr("An invalid character is included in the dictionary name."));
      break;
    case mozc::user_dictionary::DICTIONARY_NAME_EMPTY:
      LOG(ERROR) << "Dictionary name is empty.";
      QMessageBox::critical(this, window_title_,
                            tr("Dictionary name is empty."));
      break;
    case mozc::user_dictionary::DICTIONARY_NAME_TOO_LONG:
      LOG(ERROR) << "Dictionary name is too long.";
      QMessageBox::critical(this, window_title_,
                            tr("Dictionary name is too long."));
      break;
    case mozc::user_dictionary::DICTIONARY_NAME_DUPLICATED:
      LOG(ERROR) << "duplicated dictionary name";
      QMessageBox::critical(this, window_title_,
                            tr("Dictionary already exists."));
      break;
    default:
      LOG(ERROR) << "A fatal error occurred";
      QMessageBox::critical(this, window_title_, tr("A fatal error occurred."));
      break;
  }
}

void DictionaryTool::StartMonitoringUserEdit() {
  if (monitoring_user_edit_) {
    return;
  }
  connect(dic_content_, SIGNAL(itemChanged(QTableWidgetItem*)), this,
          SLOT(OnItemChanged(QTableWidgetItem*)));
  monitoring_user_edit_ = true;
}

void DictionaryTool::StopMonitoringUserEdit() {
  if (!monitoring_user_edit_) {
    return;
  }
  disconnect(dic_content_, SIGNAL(itemChanged(QTableWidgetItem*)), this,
             SLOT(OnItemChanged(QTableWidgetItem*)));
  monitoring_user_edit_ = false;
}

absl::Status DictionaryTool::SaveAndReloadServer() {
  absl::Status status = storage_->Save();

  if (!status.ok() && !absl::IsResourceExhausted(status)) {
    LOG(ERROR) << "Cannot save dictionary: " << status;
    return status;
  }

  // Do not start a stopped server merely to acknowledge a disk save.
  reload_pending_ = !client_->PingServer() ||
                    !client_->CheckVersionOrRestartServer() || !client_->Reload();
  if (reload_pending_) {
    statusbar_->showMessage(Label("Saved. Server reload pending.",
        "保存しました。サーバーへの反映を確認できません。"));
  }
  return status;
}

bool DictionaryTool::IsReadableToImport(const QString& file_name) {
  QFileInfo file_info(file_name);
  return file_info.isFile() && file_info.isReadable();
}

bool DictionaryTool::IsWritableToExport(const QString& file_name) {
  // Never stat or canonicalize configured paths. They may be unavailable.
  // Reserve matching leaf names even for disabled and currently absent files.
  auto leaf = [](QString path) {
    return QDir::fromNativeSeparators(path).section('/', -1)
        .normalized(QString::NormalizationForm_C).toCaseFolded();
  };
  const QString name = leaf(file_name);
  if (name.isEmpty() || name.contains(':') || name.endsWith('.') ||
      name.endsWith(' ') || (name.startsWith(QStringLiteral("lexicon-")) &&
                             name.endsWith(QStringLiteral(".tsv")))) return false;
  config::Config current;
  if (!client_->GetConfig(&current)) return false;
  auto matches = [&](const std::string& path) {
    return !path.empty() && name == leaf(QString::fromStdString(path));
  };
  for (const auto& rule : current.local_lexicon_defaults())
    if (matches(rule.file_path())) return false;
  if (matches(current.external_dictionary_path())) return false;
  for (const auto& path : current.external_dictionary_paths()) {
    if (matches(path)) return false;
  }
  for (const auto& source : current.external_dictionary_source_options()) {
    if (matches(source.path())) return false;
  }
  return true;
}

void DictionaryTool::UpdateUIStatus() {
  const bool is_enable_new_dic =
      dic_list_->count() < storage_->max_dictionary_size();
  new_action_->setEnabled(is_enable_new_dic);
  import_create_action_->setEnabled(is_enable_new_dic);

  const DictionaryInfo dic_info = current_dictionary();
  const bool editable = dic_info.item != nullptr;
  const auto* dic = editable ? storage_->GetUserDictionary(dic_info.id) : nullptr;
  use_dictionary_->setEnabled(dic && dic->name() != user_dictionary::kHiddenCandidateDictionaryName);
  use_dictionary_->setChecked(dic && !dic->disabled());
  rename_action_->setEnabled(editable);
  delete_action_->setEnabled(editable);
  import_append_action_->setEnabled(editable);
  if (legacy_append_) legacy_append_->setEnabled(editable);
  export_action_->setEnabled(editable);
#ifdef _WIN32
  import_default_ime_action_->setEnabled(editable);
#endif
  new_word_button_->setEnabled(editable && dic_content_->rowCount() < max_entry_size_);
  delete_word_button_->setEnabled(editable && dic_content_->selectionModel()->hasSelection());
  RefreshSearch();
  if (dic_info.item != nullptr) {
    statusbar_message_ = tr("%1: %2 entries")
                             .arg(dic_info.item->text())
                             .arg(dic_content_->rowCount());
    if (dic && dic->disabled()) statusbar_message_ += Label(" (disabled)", " （無効）");
  } else {
    statusbar_message_.clear();
  }

  if (!lexicon_status_.isEmpty() && dic_info.item != nullptr) {
    statusbar_message_ += QStringLiteral("  /  ") + lexicon_status_;
  }
  if (reload_pending_) statusbar_message_ += Label(" / Reload pending", " / 反映待ち");
  statusbar_->showMessage(statusbar_message_);
}
}  // namespace gui
}  // namespace mozc
