// Copyright 2026 Mozkey contributors.
#include "gui/base/external_dictionary_settings_dialog.h"

#include <QAction>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "client/client_interface.h"
#include "dictionary/local_lexicon_file.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"

namespace mozc::gui {
namespace {
constexpr size_t kMaxSources = 32;

QString FromUtf8(const std::string& value) {
  return QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size()));
}

std::string ToUtf8(const QString& value) {
  return value.toUtf8().toStdString();
}
using SourceOptions = config::ExternalDictionarySourceOptions;

QString CharsetName(const std::string& code) {
  if (code == "utf8") return QStringLiteral("UTF-8");
  if (code == "utf16") return QStringLiteral("UTF-16");
  if (code == "sjis") return QStringLiteral("Shift_JIS");
  return code == "auto" ? QStringLiteral("自動判定") : QStringLiteral("未対応");
}

using ReportRow = commands::LocalLexiconReport::CandidateSource;
QString LoadState(const ReportRow& row) {
  QString state;
  switch (row.problem()) {
    case ReportRow::OK:
      return row.loaded() ? QStringLiteral("読み込み済み") : QStringLiteral("読み込み待ち");
    case ReportRow::FILE_ERROR: state = QStringLiteral("未検出・読込不可"); break;
    case ReportRow::READING_CHANGED_FILE: state = QStringLiteral("更新中"); break;
    case ReportRow::INVALID_ENCODING: state = QStringLiteral("文字コードエラー"); break;
    case ReportRow::INVALID_TSV: state = QStringLiteral("形式エラー"); break;
    case ReportRow::LIMIT_EXCEEDED: state = QStringLiteral("上限超過"); break;
    default: state = QStringLiteral("状態不明"); break;
  }
  if (row.line()) state += QStringLiteral("（%1行目）").arg(row.line());
  if (row.loaded()) state += QStringLiteral("・前回分を使用中");
  return state;
}

int SingleSelectedRow(const QTableWidget* table) {
  const auto rows = table->selectionModel()->selectedRows();
  return rows.size() == 1 ? rows.front().row() : -1;
}

void SelectOnlyRow(QTableWidget* table, int row) {
  table->setCurrentCell(row, 0, QItemSelectionModel::ClearAndSelect |
                                    QItemSelectionModel::Rows);
}

// Handle file URLs rather than the item model's default drag/drop format.
// Never negotiate MoveAction: registration must not move a source file.
class ExternalDictionaryDropTable final : public QTableWidget {
 public:
  ExternalDictionaryDropTable(
      QWidget* parent, std::function<void(const QStringList&)> add_files)
      : QTableWidget(parent), add_files_(std::move(add_files)) {
    setDragDropMode(QAbstractItemView::DropOnly);
    setDragEnabled(false);
    setAcceptDrops(true);
    viewport()->setAcceptDrops(true);
    setDropIndicatorShown(false);
  }

 protected:
  void dragEnterEvent(QDragEnterEvent* event) override { AcceptFiles(event); }
  void dragMoveEvent(QDragMoveEvent* event) override { AcceptFiles(event); }

  void dropEvent(QDropEvent* event) override {
    if (!AcceptFiles(event)) return;
    QStringList paths;
    for (const QUrl& url : event->mimeData()->urls()) {
      if (url.isLocalFile() && !url.toLocalFile().isEmpty()) {
        paths.append(url.toLocalFile());
      }
    }
    add_files_(paths);
  }

 private:
  static bool AcceptFiles(QDropEvent* event) {
    if (event->possibleActions().testFlag(Qt::CopyAction) &&
        event->mimeData()->hasUrls()) {
      const auto urls = event->mimeData()->urls();
      for (const QUrl& url : urls) {
        if (url.isLocalFile() && !url.toLocalFile().isEmpty()) {
          event->setDropAction(Qt::CopyAction);
          event->accept();
          return true;
        }
      }
    }
    event->ignore();
    return false;
  }

  std::function<void(const QStringList&)> add_files_;
};

void ShowHelp(QWidget* parent) {
  QDialog dialog(parent);
  dialog.setWindowTitle(QStringLiteral("変換候補辞書の使い方・活用例"));
  dialog.setMinimumSize(580, 420);
  dialog.resize(740, 530);
  auto* root = new QVBoxLayout(&dialog);
  auto* intro = new QLabel(QStringLiteral(
      "外部の TSV ファイルを変換候補として利用できます。用途に合わせて辞書を管理しましょう。"), &dialog);
  intro->setWordWrap(true);
  root->addWidget(intro);
  auto* tabs = new QTabWidget(&dialog);
  const auto add_page = [tabs](const QString& title, const QString& text,
                               const QString& example = QString()) {
    auto* page = new QWidget(tabs);
    auto* layout = new QVBoxLayout(page);
    auto* body = new QPlainTextEdit(page);
    body->setReadOnly(true);
    body->setPlainText(text);
    layout->addWidget(body, 2);
    if (!example.isEmpty()) {
      layout->addWidget(new QLabel(QStringLiteral("TSV の例（タブ区切り・コピー可能）"), page));
      auto* sample = new QPlainTextEdit(page);
      sample->setReadOnly(true);
      sample->setPlainText(example);
      sample->setLineWrapMode(QPlainTextEdit::NoWrap);
      layout->addWidget(sample, 1);
    }
    tabs->addTab(page, title);
  };
  add_page(QStringLiteral("基本・書式"), QStringLiteral(
      "1. 読みと候補の2列 TSV を用意します。UTF-8、UTF-16、Shift_JIS に対応します。\n"
      "2. 追加… または一覧へのドラッグ＆ドロップでファイルを登録し、"
      "変換候補辞書を使用する を有効にします。複数ファイルをまとめて追加でき、"
      "登録済みのファイルはスキップされます。\n"
      "3. 決定し、設定画面から開いた場合は設定画面側でも保存します。\n"
      "4. 登録した読みを入力し、通常の変換操作で候補を選択します。\n\n"
      "読みと候補をタブで区切った2列構成です。品詞やコストは不要です。"
      "空行と # から始まるコメント行は無視されます。空欄、値に含まれるタブ・改行は使用できません。\n\n"
      "編集… で辞書名・一致方式・文字コードを変更できます。名前が空欄ならファイル名が表示されます。"
      "名前を変更しても元のファイルは変更されません。パスをコピー でファイルの所在を確認できます。\n\n"
      "一覧では複数の辞書を選択できます。登録解除 ボタンまたは右クリックメニューからまとめて登録を解除できます。"
      "削除されるのは登録情報だけで、元の TSV ファイルは削除されません。"),
      QStringLiteral("せいひんえー\tABC-1234\n0312345678\t山田 太郎"));
  add_page(QStringLiteral("一致方式"), QStringLiteral(
      "完全一致（初期設定）\n"
      "通常変換の対象全体が登録された読みと一致すると候補を追加します。\n\n"
      "完全一致＋前方一致\n"
      "下の例で「せいひん」と入力して変換すると、ABC-1234 と XYZ-5678 が追加されます。"
      "完全一致も引き続き利用できます。前方一致を許可したファイルだけが対象です。\n\n"
      "前方一致は3文字（Unicode コードポイント）以上、合計最大10候補です。"
      "1回の検索で最大256件の候補参照を調べるため、10件未満で打ち切る場合もあります。"
      "完全一致候補を優先し、通常の第1候補は維持します。\n\n"
      "文中・中間・曖昧一致や予測・サジェストではありません。候補を選択すると、入力済みの読みだけを消費して確定します。"),
      QStringLiteral("せいひんえー\tABC-1234\nせいひんびー\tXYZ-5678"));
  add_page(QStringLiteral("一覧・別名"), QStringLiteral(
      "同じ読みから複数候補を呼び出せます。異なる読みから同じ候補を呼び出すこともできます。\n\n"
      "下の例では「せいひんいちらん」から3製品を選択でき、「せいひんえー」から個別に呼び出せます。"
      "「ざいこあり」のような分類名も自由に割り当てられます。完全一致のままで利用できます。\n\n"
      "一覧が大きい場合は、分類ごとに読みを割り当ててください。同じ読みの完全一致候補は最大64件です。"),
      QStringLiteral("せいひんいちらん\tABC-1234\nせいひんいちらん\tXYZ-5678\n"
                     "せいひんいちらん\tDEF-9012\nせいひんえー\tABC-1234\nざいこあり\tABC-1234\nざいこあり\tDEF-9012"));
  add_page(QStringLiteral("定型文・コマンド"), QStringLiteral(
      "よく使う定型文、Git コマンド、SQL、単一行のコードスニペットを一覧として登録できます。"
      "例えば「ぎっと」や「めーる」を変換すると、登録した候補から選択できます。\n\n"
      "文字列を入力する機能です。登録したコマンドを自動実行するものではありません。"
      "業務用と個人用の辞書を分けて管理することもできます。"),
      QStringLiteral("ぎっと\tgit status\nぎっと\tgit diff\nぎっと\tgit log --oneline\n"
                     "めーる\tいつもお世話になっております。\nめーる\tご確認いただけますと幸いです。"));
  add_page(QStringLiteral("リアルタイム連携"), QStringLiteral(
      "外部プログラムで為替・天気・ニュース・予定などの情報を定期的に取得し、"
      "TSV を更新すると、変化する情報も変換候補として利用できます。\n\n"
      "1. Python や PowerShell などで情報を取得し、UTF-8 の2列 TSV を生成します。\n"
      "2. ファイルを変換候補辞書に登録します（通常は完全一致で十分です）。\n"
      "3. 外部プログラムで同じパスの TSV を定期的に更新します。"
      "一時ファイルに書き込んでから置き換える方法を推奨します。\n"
      "4. 更新が反映された後に読みを入力し、通常変換します。再登録や再起動は不要です。\n\n"
      "Mozkey 自体が API に接続したり、この機能で入力した読みを外部サービスへ送信したりすることはありません。"
      "取得間隔とファイルの変更検出（通常約3秒以内）は別です。表示中の候補が自動で書き換わるわけではありません。\n\n"
      "取得や読み込みに失敗すると古い情報が残る場合があります。情報源・取得日時を付記し、"
      "有効期限や取得失敗時の扱いは外部プログラム側で管理してください。"
      "信頼できるデータ源・プログラムを使用し、個人情報の扱いに注意してください。下の例は架空のデータです。"),
      QStringLiteral("どるえん\t1米ドル = 150.1234円（11/25 12:00取得・参考値）\n"
                     "きょうのてんき\t東京：晴れ、最高18℃（11/25 12:00取得）\n"
                     "きょうのにゅーす\t技術：新バージョンが公開（11/25 12:00取得）\n"
                     "きょうのよてい\t14:00 開発ミーティング"));
#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
  add_page(QStringLiteral("Linux の保存先"), QStringLiteral(
      "ご自身が所有するローカルフォルダーに、通常の TSV ファイルを保存してください。"
      "ファイルと保存先のフォルダーは、ほかのユーザーが書き込めないものを使用します。\n\n"
      "シンボリックリンクやハードリンク、ネットワーク上のファイルなどは使用できません。"
      "更新後も同じ条件で確認します。読み込みに失敗したときは、最後に読み込めた候補を保持します。"
      "候補を使わなくなった場合は、一覧から辞書を削除して設定を保存してください。"));
#endif
  add_page(QStringLiteral("連携・制限"), QStringLiteral(
      "外部プログラムや業務システムでローカル TSV を生成・更新できます。"
      "Git での管理も可能です。Mozkey が外部システムに直接接続する機能ではありません。\n\n"
      "ファイルの変更は通常約3秒以内に検出されます。読み込みに失敗した場合は最後に正常に読み込んだ内容が保持されます。"
      "「状態を更新」で保存済みの設定に対する読み込み結果を確認できます。件数は各ファイル内で重複を除いた読みと候補の組数です。統合時には別途上限があります。\n\n"
      "上限：32ファイル、1ファイル16 MiB、1ファイルおよび統合辞書それぞれ20万エントリ、"
      "同じ読みにつき64候補、読み256 bytes、候補1024 bytes（UTF-8）、最大16文節。ファイルサイズは変換前後とも16 MiB以内です。\n\n"
      "変換候補辞書はユーザー辞書とは独立しています。通常の文章変換に参加させたい語彙はユーザー辞書に取り込むか、ユーザー辞書の外部ファイルとして参照してください。"
      "変換候補辞書で新たに追加された候補は学習対象外です。シークレットモード・パスワード入力欄・"
      "プライベート入力では追加されません。ただし入力先アプリや OS による保存は防ぎません。"));
  root->addWidget(tabs, 1);
  auto* close = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
  close->button(QDialogButtonBox::Close)->setText(QStringLiteral("閉じる"));
  QObject::connect(close, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  root->addWidget(close);
  dialog.exec();
}
}  // namespace

bool ExternalDictionarySettingsDialog::Edit(
    QWidget* parent, bool* enabled, std::vector<config::ExternalDictionarySourceOptions>* sources,
    client::ClientInterface* client) {
  if (enabled == nullptr || sources == nullptr) return false;
  ExternalDictionarySettingsDialog dialog(parent, *enabled, *sources, client);
  if (dialog.exec() != QDialog::Accepted) return false;
  return dialog.CollectAndValidate(enabled, sources);
}

ExternalDictionarySettingsDialog::ExternalDictionarySettingsDialog(
    QWidget* parent, bool enabled, const std::vector<config::ExternalDictionarySourceOptions>& sources,
    client::ClientInterface* client)
    : QDialog(parent), client_(client), sources_(sources) {
  setWindowTitle(QStringLiteral("変換候補辞書の設定"));
  setMinimumSize(690, 360);
  resize(980, 530);
  auto* root = new QVBoxLayout(this);
  root->setContentsMargins(18, 16, 18, 16);
  root->setSpacing(12);

  auto* lead = new QLabel(QStringLiteral(
      "入力した読みに対応する文字列を変換候補に追加します。読みと候補をタブで区切った2列TSVを登録してください。"
      "\nファイルを更新すれば、通常は約3秒以内に再読み込みされます。"), this);
  lead->setWordWrap(true);
  root->addWidget(lead);

  enabled_checkbox_ = new QCheckBox(QStringLiteral("変換候補辞書を使用する"), this);
  enabled_checkbox_->setChecked(enabled);
  root->addWidget(enabled_checkbox_);

  auto* heading = new QLabel(QStringLiteral(
      "登録済みの辞書ファイル（ドラッグ＆ドロップで追加可能）"), this);
  heading->setWordWrap(true);
  QFont heading_font = heading->font();
  heading_font.setBold(true);
  heading->setFont(heading_font);
  root->addWidget(heading);

  auto* list_row = new QHBoxLayout();
  table_ = new ExternalDictionaryDropTable(
      this, [this](const QStringList& files) { AddFilePaths(files); });
  table_->setColumnCount(5);
  table_->setHorizontalHeaderLabels(
      {QStringLiteral("辞書名"), QStringLiteral("一致方式"),
       QStringLiteral("文字コード"), QStringLiteral("件数"), QStringLiteral("状態")});
  table_->setSelectionBehavior(QAbstractItemView::SelectRows);
  table_->setSelectionMode(QAbstractItemView::ExtendedSelection);
  table_->setContextMenuPolicy(Qt::CustomContextMenu);
  table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table_->verticalHeader()->setVisible(false);
  table_->horizontalHeader()->setStretchLastSection(false);
  table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
  table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
  table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
  table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
  table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
  table_->horizontalHeader()->setMinimumSectionSize(52);
  table_->horizontalHeaderItem(3)->setToolTip(
      QStringLiteral("ファイルごとの読み込み件数（同じ読みと候補の重複を除く）"));
  table_->setAlternatingRowColors(true);
  list_row->addWidget(table_, 1);

  auto* buttons = new QVBoxLayout();
  auto* add = new QPushButton(QStringLiteral("追加…"), this);
  edit_button_ = new QPushButton(QStringLiteral("編集…"), this);
  remove_button_ = new QPushButton(QStringLiteral("登録解除"), this);
  up_button_ = new QPushButton(QStringLiteral("上へ"), this);
  down_button_ = new QPushButton(QStringLiteral("下へ"), this);
  copy_path_button_ = new QPushButton(QStringLiteral("パスをコピー"), this);
  copy_path_button_->setToolTip(QStringLiteral(
      "選択した辞書ファイルのパスをクリップボードにコピーします。"));
  for (auto* button : {add, edit_button_, remove_button_, up_button_, down_button_,
                       copy_path_button_}) {
    button->setAutoDefault(false);
    button->setMinimumWidth(112);
    buttons->addWidget(button);
  }
  buttons->addStretch(1);
  list_row->addLayout(buttons);
  root->addLayout(list_row, 1);

  auto* path_row = new QHBoxLayout();
  path_row->addWidget(new QLabel(QStringLiteral("ファイルパス"), this));
  selected_path_ = new QLineEdit(this);
  selected_path_->setReadOnly(true);
  selected_path_->setPlaceholderText(QStringLiteral("辞書を選択してください"));
  path_row->addWidget(selected_path_, 1);
  root->addLayout(path_row);

  auto* hint = new QLabel(QStringLiteral(
      "完全一致は上から順に追加し、前方一致は読み順に追加します。重複はまとめます。"
      "\n通常の第1候補と原本は変更しません。状態と件数は保存済みの設定に基づきます。"), this);
  hint->setWordWrap(true);
  root->addWidget(hint);

  auto* footer = new QDialogButtonBox(QDialogButtonBox::Ok |
                                       QDialogButtonBox::Cancel, this);
  footer->button(QDialogButtonBox::Ok)->setText(QStringLiteral("決定"));
  footer->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("キャンセル"));
  auto* footer_row = new QHBoxLayout();
  auto* help = new QPushButton(QStringLiteral("使い方・活用例…"), this);
  help->setAutoDefault(false);
  footer_row->addWidget(help);
  auto* refresh = new QPushButton(QStringLiteral("状態を更新"), this);
  refresh->setAutoDefault(false);
  refresh->setToolTip(QStringLiteral("保存済みの設定に対する読み込み結果を確認します。"));
  connect(refresh, &QPushButton::clicked, this, [this] { RefreshStatus(); });
  footer_row->addWidget(refresh);
  footer_row->addStretch(1);
  footer_row->addWidget(footer);
  root->addLayout(footer_row);
  connect(help, &QPushButton::clicked, this, [this] { ShowHelp(this); });

  connect(add, &QPushButton::clicked, this, [this] { AddFiles(); });
  connect(edit_button_, &QPushButton::clicked, this, [this] { EditSelected(); });
  connect(table_, &QTableWidget::cellDoubleClicked, this,
          [this](int, int) { EditSelected(); });
  connect(remove_button_, &QPushButton::clicked, this, [this] { RemoveSelected(); });
  connect(table_, &QWidget::customContextMenuRequested, this,
          [this](const QPoint& pos) {
            const QModelIndex index = table_->indexAt(pos);
            if (!index.isValid()) return;
            // Preserve a multi-selection when opening its context menu.
            if (!table_->selectionModel()->isSelected(index)) {
              SelectOnlyRow(table_, index.row());
            }
            const auto count = table_->selectionModel()->selectedRows().size();
            if (count == 0) return;
            QMenu menu(this);
            auto* remove = menu.addAction(
                QStringLiteral("選択中の%1件を登録解除").arg(count));
            if (menu.exec(table_->viewport()->mapToGlobal(pos)) == remove) {
              RemoveSelected();
            }
          });
  connect(up_button_, &QPushButton::clicked, this, [this] { MoveSelected(-1); });
  connect(down_button_, &QPushButton::clicked, this, [this] { MoveSelected(1); });
  connect(copy_path_button_, &QPushButton::clicked, this,
          [this] { CopySelectedPath(); });
  connect(table_, &QTableWidget::itemSelectionChanged,
          this, [this] { UpdateSelectionActions(); });
  connect(footer, &QDialogButtonBox::rejected, this, &QDialog::reject);
  connect(footer, &QDialogButtonBox::accepted, this, [this] {
    if (enabled_checkbox_->isChecked() && sources_.empty()) {
      QMessageBox::warning(this, windowTitle(),
                           QStringLiteral("使用する TSV ファイルを追加してください。"));
      return;
    }
    accept();
  });
  connect(enabled_checkbox_, &QCheckBox::toggled, this, [this] { RefreshStatus(); });
  RefreshRows();
}

void ExternalDictionarySettingsDialog::RefreshRows() {
  const int previous = table_->currentRow();
  const QSignalBlocker blocker(table_);
  table_->setRowCount(static_cast<int>(sources_.size()));
  for (size_t i = 0; i < sources_.size(); ++i) {
    const auto& source = sources_[i];
    const QString path = FromUtf8(source.path());
    const QString name = source.display_name().empty()
                             ? QFileInfo(path).fileName()
                             : FromUtf8(source.display_name());
    auto* item = new QTableWidgetItem(name.isEmpty() ? path : name);
    item->setToolTip(path);
    table_->setItem(static_cast<int>(i), 0, item);
    table_->setItem(static_cast<int>(i), 1, new QTableWidgetItem(
        source.match_mode() == SourceOptions::EXACT_AND_PREFIX
            ? QStringLiteral("完全一致＋前方一致") : QStringLiteral("完全一致")));
  }
  RefreshStatus();
  if (!sources_.empty()) {
    SelectOnlyRow(table_, std::max(0, std::min(
        previous, static_cast<int>(sources_.size()) - 1)));
  }
  UpdateSelectionActions();
}

void ExternalDictionarySettingsDialog::RefreshStatus() {
  // Query only the engine's saved snapshot. No second file parser in Qt.
  config::Config saved;
  commands::LocalLexiconReport report;
  const bool received = !sources_.empty() && client_ &&
                        client_->GetLocalLexiconReport(&saved, &report);
  const auto active = config::GetExternalDictionarySources(saved);
  const bool enabled = enabled_checkbox_->isChecked();
  for (int i = 0; i < static_cast<int>(sources_.size()); ++i) {
    const auto& src = sources_[i];
    QString code = CharsetName(src.charset());
    QString count = QStringLiteral("—");
    QString state = QStringLiteral("状態不明");
    const auto it = std::find_if(active.begin(), active.end(), [&](const auto& a) {
      return a.path() == src.path() && a.charset() == src.charset() &&
             a.match_mode() == src.match_mode();
    });
    if (received && (enabled != saved.enable_external_dictionary() || it == active.end())) {
      state = QStringLiteral("保存後に反映");
    } else if (!enabled) {
      state = QStringLiteral("無効");
    } else if (received && (saved.incognito_mode() || saved.presentation_mode())) {
      state = QStringLiteral("状態非表示");
    } else if (received && it != active.end() &&
               report.candidate_sources_size() == static_cast<int>(active.size())) {
      const auto& row = report.candidate_sources(static_cast<int>(it - active.begin()));
      state = LoadState(row);
      if (row.loaded()) {
        count = QString::number(row.entry_count());
        if (src.charset() == "auto")
          code = QStringLiteral("自動（%1）").arg(CharsetName(row.resolved_charset()));
      }
    }
    table_->setItem(i, 2, new QTableWidgetItem(code));
    table_->setItem(i, 3, new QTableWidgetItem(count));
    auto* item = new QTableWidgetItem(state);
    item->setToolTip(state);
    table_->setItem(i, 4, item);
  }
}

void ExternalDictionarySettingsDialog::UpdateSelectionActions() {
  const auto rows = table_->selectionModel()->selectedRows();
  const int row = rows.size() == 1 ? rows.front().row() : -1;
  const bool selected = row >= 0 && row < static_cast<int>(sources_.size());
  edit_button_->setEnabled(selected);
  selected_path_->setPlaceholderText(
      rows.size() > 1 ? QStringLiteral("%1件の辞書を選択中").arg(rows.size())
                      : QStringLiteral("辞書を選択してください"));
  selected_path_->setText(selected ? FromUtf8(sources_[row].path()) : QString());
  selected_path_->setCursorPosition(0);
  remove_button_->setEnabled(!rows.isEmpty());
  copy_path_button_->setEnabled(selected);
  up_button_->setEnabled(selected && row > 0);
  down_button_->setEnabled(selected && row + 1 < static_cast<int>(sources_.size()));
}

void ExternalDictionarySettingsDialog::AddFiles() {
  const QStringList files = QFileDialog::getOpenFileNames(
      this, QStringLiteral("変換候補辞書を追加"), QString(),
      QStringLiteral("TSV ファイル (*.tsv);;すべてのファイル (*)"));
  AddFilePaths(files);
}

void ExternalDictionarySettingsDialog::AddFilePaths(const QStringList& files) {
  bool limit_reached = false;
  bool unavailable = false;
  bool added = false;
  for (const QString& file : files) {
    if (file.isEmpty()) continue;
    const QString absolute_path = QDir::fromNativeSeparators(file);
    const std::string path = ToUtf8(absolute_path);
    if (std::any_of(sources_.begin(), sources_.end(),
                    [&](const auto& source) {
                      const auto saved = QDir::fromNativeSeparators(FromUtf8(source.path()));
#ifdef _WIN32
                      return saved.compare(absolute_path, Qt::CaseInsensitive) == 0;
#else
                      return saved == absolute_path;
#endif
                    })) continue;
#if defined(_WIN32) || defined(__APPLE__) || \
    (defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS))
    const auto probe = dictionary::ReadDictionaryFile(
        path, nullptr, dictionary::DictionaryFileUse::kCandidateProbe);
    if (probe.state != dictionary::LocalLexiconFile::kUnchanged) {
#else
    if (!QFileInfo(file).isFile()) {
#endif
      unavailable = true;
      continue;
    }
    if (sources_.size() >= kMaxSources) {
      limit_reached = true;
      break;
    }
    auto& added_source = sources_.emplace_back();
    added_source.set_path(path);
    added_source.set_charset("auto");
    added = true;
  }
  if (added) RefreshRows();
  if (unavailable) {
#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
    QMessageBox::warning(this, windowTitle(),
        QStringLiteral("追加できないファイルがあります。ご自身のフォルダーに保存した"
                       "16 MiB 以下の通常ファイルを指定し、所有者・書き込み権限・リンクの有無を確認してください。"));
#else
    QMessageBox::warning(this, windowTitle(),
        QStringLiteral("追加できないファイルがあります。16 MiB 以下の通常のローカルファイルを指定してください。"));
#endif
  }
  if (limit_reached) {
    QMessageBox::warning(this, windowTitle(),
                         QStringLiteral("登録できるファイルは最大32個です。"));
  }
}

void ExternalDictionarySettingsDialog::EditSelected() {
  const int row = SingleSelectedRow(table_);
  if (row < 0 || row >= static_cast<int>(sources_.size())) return;
  auto& source = sources_[row];
  QDialog dialog(this);
  dialog.setWindowTitle(QStringLiteral("辞書の設定"));
  dialog.setMinimumWidth(460);
  auto* layout = new QVBoxLayout(&dialog);
  layout->addWidget(new QLabel(QStringLiteral("辞書名（任意）"), &dialog));
  auto* name = new QLineEdit(FromUtf8(source.display_name()), &dialog);
  name->setPlaceholderText(QFileInfo(FromUtf8(source.path())).fileName());
  layout->addWidget(name);
  layout->addWidget(new QLabel(QStringLiteral("一致方式"), &dialog));
  auto* mode = new QComboBox(&dialog);
  mode->addItem(QStringLiteral("完全一致"));
  mode->addItem(QStringLiteral("完全一致＋前方一致"));
  mode->setCurrentIndex(source.match_mode() == SourceOptions::EXACT_AND_PREFIX ? 1 : 0);
  layout->addWidget(mode);
  layout->addWidget(new QLabel(QStringLiteral("文字コード"), &dialog));
  auto* charset = new QComboBox(&dialog);
  for (const char* code : {"auto", "utf8", "utf16", "sjis"})
    charset->addItem(CharsetName(code), QString::fromLatin1(code));
  charset->setCurrentIndex(charset->findData(FromUtf8(source.charset())));
  layout->addWidget(charset);
  auto* encoding_hint = new QLabel(QStringLiteral(
      "自動判定はBOM、UTF-8、Shift_JISの順です。BOMなしのUTF-16 LEは「UTF-16」を選択してください。"
      "文字化けする場合は文字コードを指定してください。"), &dialog);
  encoding_hint->setWordWrap(true);
  layout->addWidget(encoding_hint);
  auto* hint = new QLabel(QStringLiteral(
      "完全一致では登録された読み全体と一致した場合だけ候補が出ます。"
      "\n前方一致では3文字以上の入力から、登録語の先頭が一致する候補も追加します。"), &dialog);
  hint->setWordWrap(true);
  layout->addWidget(hint);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok |
                                       QDialogButtonBox::Cancel, &dialog);
  buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("決定"));
  buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("キャンセル"));
  layout->addWidget(buttons);
  connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  if (dialog.exec() != QDialog::Accepted) return;
  if (charset->currentIndex() >= 0)
    source.set_charset(ToUtf8(charset->currentData().toString()));
  source.set_display_name(ToUtf8(name->text().trimmed()));
  source.set_match_mode(mode->currentIndex() == 1
                            ? SourceOptions::EXACT_AND_PREFIX : SourceOptions::EXACT);
  RefreshRows();
}

void ExternalDictionarySettingsDialog::RemoveSelected() {
  std::vector<int> rows;
  const auto selected = table_->selectionModel()->selectedRows();
  for (const QModelIndex& index : selected) {
    const int row = index.row();
    if (row < 0 || row >= static_cast<int>(sources_.size())) return;
    rows.push_back(row);
  }
  if (rows.empty()) return;
  // Erase from the end so earlier row indices remain valid.
  std::sort(rows.begin(), rows.end(), std::greater<int>());
  for (const int row : rows) {
    sources_.erase(sources_.begin() + row);
  }
  RefreshRows();
}

void ExternalDictionarySettingsDialog::MoveSelected(int direction) {
  const int row = SingleSelectedRow(table_);
  const int target = row + direction;
  if (row < 0 || target < 0 || target >= static_cast<int>(sources_.size())) return;
  std::swap(sources_[row], sources_[target]);
  RefreshRows();
  SelectOnlyRow(table_, target);
}

void ExternalDictionarySettingsDialog::CopySelectedPath() {
  const int row = SingleSelectedRow(table_);
  if (row < 0 || row >= static_cast<int>(sources_.size())) return;
  QGuiApplication::clipboard()->setText(FromUtf8(sources_[row].path()));
}

bool ExternalDictionarySettingsDialog::CollectAndValidate(
    bool* enabled, std::vector<config::ExternalDictionarySourceOptions>* sources) {
  if (enabled == nullptr || sources == nullptr) return false;
  *enabled = enabled_checkbox_->isChecked();
  *sources = sources_;
  return true;
}
}  // namespace mozc::gui
