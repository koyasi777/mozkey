// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

// For the isolated offscreen Qt test. Use only the synthetic page below.
#include <unistd.h>

#include <QApplication>
#include <QElapsedTimer>
#include <QPersistentModelIndex>
#include <QEventLoop>
#include <QTimer>
#include <QTemporaryDir>
#include <QPointF>
#include <QScreen>
#include <QScrollBar>
#include <QTableWidget>
#include <QWheelEvent>
#include <algorithm>
#include <cstdio>
#include <string>

#include "absl/log/check.h"
#include "base/system_util.h"
#include "config/config_handler.h"
#include "renderer/renderer_style_config.h"
#include "renderer/renderer_style_handler.h"
#include "protocol/renderer_command.pb.h"
#include "renderer/qt/qt_reading_layout.h"
#include "renderer/qt/qt_window_manager.h"
#include "unix/common/candidate_click.h"

namespace {

void CheckVerticalReading() {
  using mozc::renderer::QtReadingLayout;
  QFont face(QStringLiteral("Noto Sans CJK JP"));
  face.setPixelSize(26);
  QtReadingLayout column;
  const auto picture = [&](QString text, QSize area, bool horizontal = false) {
    CHECK(horizontal ? column.LayoutHorizontal(text, face, area)
                     : column.LayoutVertical(text, face, area));
    const QSize size = column.size();
    CHECK(size.width() <= area.width() && size.height() <= area.height());
    QImage pixels(size + QSize(8, 8), QImage::Format_ARGB32_Premultiplied);
    pixels.fill(Qt::transparent);
    QPainter painter(&pixels);
    painter.setPen(Qt::black);
    column.Paint(&painter, {4, 4});
    painter.end();
    int covered = 0;
    for (int x = 0; x < pixels.width(); ++x) {
      for (int y = 0; y < pixels.height(); ++y) {
        if (qAlpha(pixels.pixel(x, y)) == 0) continue;
        CHECK(x >= 4 && x < 4 + size.width() && y >= 4 && y < 4 + size.height());
        ++covered;
      }
    }
    CHECK_GT(covered, 0);
    return pixels.copy(QRect(QPoint(4, 4), size));
  };
  const QSize area(240, 480);
  const auto row = picture(QStringLiteral("かな"), area, true);
  const auto word = picture(QStringLiteral("Mozkey"), area, true);
  const auto mixed = picture(QStringLiteral("かなMozkey"),
                             {word.width() + 3, area.height()}, true);
  CHECK_EQ(mixed.height(), row.height() + word.height());
  CHECK(mixed.copy(0, 0, row.width(), row.height()) == row);
  CHECK(mixed.copy(0, row.height(), word.width(), word.height()) == word);
  CHECK(picture(QStringLiteral("か\u3099"), area, true) ==
        picture(QStringLiteral("が"), area, true));
  CHECK(!column.LayoutHorizontal(QStringLiteral("かなMozkey"), face,
                                 {word.width(), row.height()}));
  CHECK(column.size().isEmpty());
  CHECK(!column.LayoutHorizontal(QString(4097, QChar('a')), face, area));
  CHECK(column.size().isEmpty());
  std::puts("QT76 horizontal=word-wrap,grapheme,pixels,failed-fit PASS");
  const auto kana = picture(QStringLiteral("か"), area);
  // A combining mark belongs to the base character's cell.
  CHECK(picture(QStringLiteral("か\u3099"), area) == picture(QStringLiteral("が"), area));
  const auto next = picture(QStringLiteral("な"), area);
  const auto pair = picture(QStringLiteral("かな"), area);
  CHECK_EQ(pair.height(), kana.height() + next.height());
  CHECK_EQ(pair.width(), kana.width());
  CHECK(pair.copy(0, 0, kana.width(), kana.height()) == kana);
  const auto wrap = picture(QStringLiteral("かな"), QSize(240, pair.height() - 1));
  CHECK_EQ(wrap.width(), kana.width() + next.width());
  CHECK(wrap.copy(next.width(), 0, kana.width(), kana.height()) == kana);
  CHECK(wrap.copy(0, 0, next.width(), next.height()) == next);
  // Two columns of at most three cells. The last base must move with
  // its small kana, punctuation or long vowel mark to the next column.
  for (auto word : {QStringLiteral("きゃ"), QStringLiteral("カー"),
                    QStringLiteral("え。"), QStringLiteral("「え"),
                    QStringLiteral("〖え"), QStringLiteral("え〗"),
                    QStringLiteral("え．"), QStringLiteral("８％")}) {
    auto block = picture(word, area);
    const auto first = picture(QStringLiteral("かなえ"), area);
    const auto limited = picture(QStringLiteral("かな") + word,
                                 QSize(240, first.height()));
    CHECK_EQ(limited.width(), pair.width() + block.width());
    CHECK(limited.copy(0, 0, block.width(), block.height()) == block);
    CHECK(limited.copy(block.width(), 0, pair.width(), pair.height()) == pair);
  }
  for (const auto& number : {QStringLiteral("３．１"), QStringLiteral("１：２"),
                             QStringLiteral("２，３"), QStringLiteral("３／４")}) {
    const auto block = picture(number, area);
    for (const int rows : {3, 4}) {
      const auto limited = picture(QStringLiteral("かな") + number,
                                   QSize(240, rows * kana.height()));
      CHECK_EQ(limited.width(), pair.width() + block.width());
      CHECK(limited.copy(0, 0, block.width(), block.height()) == block);
      CHECK(limited.copy(block.width(), 0, pair.width(), pair.height()) == pair);
    }
  }
  for (const auto& number : {QStringLiteral("３.14"), QStringLiteral("２/3")}) {
    const auto block = picture(number, area);
    const auto limited = picture(QStringLiteral("かな") + number,
                                 QSize(240, std::max(3 * kana.height(),
                                                    block.height())));
    CHECK_EQ(limited.width(), pair.width() + block.width());
    CHECK(limited.copy(0, 0, block.width(), block.height()) == block);
    CHECK(limited.copy(block.width(), 0, pair.width(), pair.height()) == pair);
  }
  std::puts("QT76 vertical=mixed-width-decimal,fraction PASS");
  std::puts("QT75 vertical=numeric-separators PASS");
  // A narrow screen may require an otherwise undesirable break. Preserve
  // the entire reading rather than losing its suffix or hiding the window.
  picture(QStringLiteral("かなきゃかな"), QSize(kana.width() * 2, kana.height() * 3));
  std::puts("QT73 vertical=small-kana,long-vowel,punctuation,brackets,tight PASS");
  CHECK_GT(picture(QStringLiteral("ABCDE"), area).height(), 2 * kana.width());
  picture(QStringLiteral("「スーパー」、きょう。"), area);
  picture(QStringLiteral("A\u0301と𠮷\U000E0100＆英語"), area);
  picture(QStringLiteral("ABCDEFabcdefABCDEFGHIJ"), QSize(320, 110));
  CHECK(!column.LayoutVertical(QString(), face, area));
  CHECK(column.size().isEmpty());
  CHECK(!column.LayoutVertical(QStringLiteral("かな"), face, QSize(1, 1)));
  CHECK(!column.LayoutVertical(QString(4097, 'x'), face, area));
  CHECK(!column.LayoutVertical(QStringLiteral("かな"), face, kana.size()));
  CHECK(column.size().isEmpty());
  std::puts("QT54 glyphs=ink,combining,kanji,mark,sideways,top-down,right-left,limits PASS");
}

}  // namespace

int main(int argc, char** argv) {
  using mozc::commands::RendererCommand;
  namespace ui = mozc::unix_frontend;

  QTemporaryDir profile;
  CHECK(profile.isValid());
  mozc::SystemUtil::SetUserProfileDirectory(profile.path().toStdString());
  QApplication app(argc, argv);
  CheckVerticalReading();
  const int fd = ui::OpenClickReceiver();
  CHECK_GE(fd, 0);
  mozc::renderer::QtWindowManager manager;
  manager.Initialize();
  RendererCommand command;
  command.set_type(RendererCommand::UPDATE);
  command.set_visible(true);
  auto* info = command.mutable_application_info();
  info->set_input_framework(RendererCommand::ApplicationInfo::IBus);
  info->set_process_id(getpid());
  auto* caret = command.mutable_preedit_rectangle();
  auto* page = command.mutable_output()->mutable_candidate_window();
  page->set_size(6);
  page->set_page_size(2);
  page->set_position(0);
  page->set_focused_index(2);
  for (int i : {2, 3}) {
    auto* item = page->add_candidate();
    item->set_index(i);
    item->set_id(100 + i);
    item->set_value(i == 2 ? "かな" : "仮名");
  }
  // The command carries device pixels, QWidget geometry uses logical pixels.
  const auto native = [&](int px) {
    return qRound(px * app.primaryScreen()->devicePixelRatio());
  };
  const auto update = [&](bool vertical, int x) {
    caret->set_left(native(x));
    caret->set_right(native(x + 18));
    caret->set_top(native(100));
    caret->set_bottom(native(120));
    info->mutable_composition_target()->set_vertical_writing(vertical);
    info->set_linux_candidate_page(ui::NewPageTicket());
    manager.UpdateLayout(command);
  };
  const auto render = [&](bool vertical, int x) {
    update(vertical, x);
    app.processEvents();
  };
  render(true, 550);
  QTableWidget* table = nullptr;
  for (auto* widget : app.topLevelWidgets()) {
    if (auto* candidate = qobject_cast<QTableWidget*>(widget);
        candidate && candidate->isVisible()) {
      CHECK(table == nullptr);
      table = candidate;
    }
  }
  CHECK(table);
  CHECK_EQ(table->geometry().right() + 1, 550);
  CHECK_EQ(table->geometry().top(), 100);
  render(true, 8);
  CHECK_EQ(table->geometry().left(), 26);
  CHECK_EQ(table->geometry().top(), 100);
  render(false, 300);
  CHECK_EQ(table->geometry().top(), 120);
  std::puts("QT22 placement=left,right,below");
  const auto scroll = [&](int dx, int dy, Qt::KeyboardModifiers mods = {},
                          QPoint pixels = {}, Qt::ScrollPhase phase = Qt::NoScrollPhase) {
    const QPointF pos(10, 10);
    QWheelEvent event(pos, table->viewport()->mapToGlobal(pos), pixels,
                      QPoint(dx, dy), Qt::NoButton, mods, phase,
                      false);
    QApplication::sendEvent(table->viewport(), &event);
    return ui::ReceiveGesture(fd, info->linux_candidate_page(), "/proc/self/exe");
  };

  {
    const auto original = *page;
    const QRect work = app.primaryScreen()->availableGeometry();
    const int middle = work.center().x();
    const QString text = QStringLiteral("非常に長い仮名漢字変換候補").repeated(60);
    page->mutable_candidate(1)->set_value(text.toStdString());
    page->mutable_candidate(1)->mutable_annotation()->set_description(
        QStringLiteral("説明").repeated(300).toStdString());
    render(true, middle);
    CHECK(work.contains(table->geometry()));
    CHECK(!table->geometry().intersects(QRect(middle, 100, 18, 20)));
    const int narrow = table->columnWidth(1);
    QPersistentModelIndex same(table->model()->index(1, 1));
    render(false, middle);
    CHECK(work.contains(table->geometry()));
    CHECK_GT(table->columnWidth(1), narrow);
    CHECK(same.isValid() && same.data().toString() == text);
    CHECK(table->item(1, 1)->text() == text);
    CHECK_EQ(page->candidate(1).id(), 103);
    for (int i = 4; i < 64; ++i) {
      auto* row = page->add_candidate();
      row->set_index(i);
      row->set_id(100 + i);
      row->set_value("日本語");
    }
    page->set_page_size(page->candidate_size());
    page->set_size(64);
    for (int index : {63, 42, 2}) {
      page->set_focused_index(index);
      render(false, middle);
      CHECK(work.contains(table->geometry()));
      const QRect cell = table->visualItemRect(table->item(index - 2, 1));
      CHECK(table->viewport()->rect().contains(cell.center()));
    }
    // A clipped logical page must be traversable even without another
    // engine page. A gesture never commits a row or scrolls independently.
    const int offset = table->verticalScrollBar()->value();
    CHECK(!scroll(0, -60));
    auto down = scroll(0, -60);
    CHECK(down && down->step == ui::PageStep::kNextRow);
    CHECK_EQ(table->verticalScrollBar()->value(), offset);
    page->set_focused_index(63);
    render(false, middle);
    CHECK(!scroll(0, -120));
    auto up = scroll(0, 120);
    CHECK(up && up->step == ui::PageStep::kPreviousRow);
    page->set_size(66);
    render(false, middle);
    auto more = scroll(0, -120);
    CHECK(more && more->step == ui::PageStep::kNext);
    for (int i = 0; i < page->candidate_size(); ++i) {
      page->mutable_candidate(i)->set_index(i);
    }
    page->set_size(page->candidate_size());
    page->set_focused_index(0);
    render(false, middle);
    CHECK(!scroll(0, 120));
    down = scroll(0, -120);
    CHECK(down && down->step == ui::PageStep::kNextRow);
    page->clear_focused_index();
    render(false, middle);
    down = scroll(0, -120);
    CHECK(down && down->step == ui::PageStep::kNextRow);
    std::puts("QT69 tall=rows boundary=pages single=rows commit=none PASS");
    *page = original;
    render(false, 300);
    CHECK_EQ(table->verticalScrollBar()->value(), 0);
    std::puts("QT68 vertical=fit annotation=fit value=intact resize=stable tall=focused PASS");
  }
  {
    const int row = table->rowHeight(0);
    CHECK_GT(row, 2);
    CHECK(!scroll(0, 0, {}, {0, 1 - row}, Qt::ScrollBegin));
    auto gesture = scroll(0, 0, {}, {0, -1}, Qt::ScrollUpdate);
    CHECK(gesture && gesture->step == ui::PageStep::kNext);
    CHECK(!scroll(0, 0, {}, {0, -row}, Qt::ScrollMomentum));
    CHECK(!scroll(0, 0, {}, {1, -row}, Qt::ScrollUpdate));
    CHECK(!scroll(0, 0, {}, {0, -1}, Qt::ScrollEnd));
    CHECK(!scroll(0, 0, {}, {0, 1 - row}, Qt::ScrollBegin));
    CHECK(!scroll(0, -119, {}, {0, -row}, Qt::ScrollUpdate));
    CHECK(!scroll(0, 0, {}, {0, -1}, Qt::ScrollUpdate));
    CHECK(!scroll(0, 0, {}, {}, Qt::ScrollEnd));
    CHECK(!scroll(0, 0, {}, {0, 1 - row}, Qt::ScrollUpdate));
    render(false, 300);
    CHECK(!scroll(0, 0, {}, {0, -1}, Qt::ScrollUpdate));
    gesture = scroll(0, 0, {}, {0, row}, Qt::ScrollUpdate);
    CHECK(gesture && gesture->step == ui::PageStep::kPrevious);
    std::puts("QT77 touchpad=pixels,both,reverse,momentum,retire PASS");
  }
  CHECK(!scroll(0, -60));
  auto next = scroll(0, -60);
  CHECK(next && next->step == ui::PageStep::kNext);
  render(false, 300);
  auto prev = scroll(0, 120);
  CHECK(prev && prev->step == ui::PageStep::kPrevious);
  CHECK(!scroll(120, 0));
  CHECK(!scroll(0, 120, Qt::ControlModifier));
  CHECK(!scroll(0, -80));
  render(false, 300);
  CHECK(!scroll(0, -40));
  page->set_size(4);
  render(false, 300);
  CHECK(!scroll(0, -120));
  page->mutable_candidate(0)->set_index(0);
  page->mutable_candidate(1)->set_index(1);
  page->set_focused_index(0);
  render(false, 300);
  CHECK(!scroll(0, 120));
  // Changing only the focus must never use the last candidate as a
  // footer. Keep the same wire Footer and rows through both transitions.
  {
    const auto saved = *page;
    page->set_category(mozc::commands::SUGGESTION);
    page->set_size(12);
    page->mutable_candidate(0)->set_index(8);
    page->mutable_candidate(1)->set_index(9);
    page->mutable_candidate(1)->mutable_annotation()->set_description("語");
    page->mutable_footer()->set_index_visible(true);
    page->clear_focused_index();
    render(false, 300);
    CHECK_EQ(table->rowCount(), 2);
    const auto last = table->item(1, 2)->text();
    CHECK(last == QStringLiteral("語"));
    page->set_focused_index(8);
    render(false, 300);
    CHECK_EQ(table->rowCount(), 3);
    CHECK(table->item(1, 2)->text() == last);
    CHECK(table->item(2, 2)->text() == QStringLiteral("9/12"));
    const int width = table->width();
    page->set_focused_index(9);
    render(false, 300);
    CHECK_EQ(table->width(), width);
    CHECK(table->item(2, 2)->text() == QStringLiteral("10/12"));
    CHECK_GE(table->visualItemRect(table->item(2, 2)).width(),
             QFontMetrics(table->item(2, 2)->font()).horizontalAdvance(
                 QStringLiteral("10/12")));
    page->clear_focused_index();
    render(false, 300);
    CHECK_EQ(table->rowCount(), 2);
    CHECK(table->item(1, 2)->text() == last);
    *page = saved;
    std::puts("QT61 footer=2,3,3,2 index=9,10 annotation=kept PASS");
  }
  // The second headword starts below the viewport. Its usage index differs
  // from the absolute candidate index and its dictionary id.
  auto* usages = page->mutable_usages();
  usages->set_category(mozc::commands::USAGE);
  CHECK_EQ(usages->delay(), 500);
  usages->set_delay(0);
  std::string description;
  for (int i = 0; i < 80; ++i) description += "長い説明を表示します。\n";
  for (int i = 0; i < 2; ++i) {
    auto* row = page->mutable_candidate(i);
    row->set_information_id(40 + i);
    auto* entry = usages->add_information();
    entry->set_id(40 + i);
    entry->set_title(row->value());
    entry->set_description(description);
    entry->add_candidate_id(row->id());
  }
  page->set_focused_index(1);
  usages->set_focused_index(1);
  render(false, 300);
  QTableWidget* dictionary = nullptr;
  for (auto* widget : app.topLevelWidgets()) {
    if (auto* other = qobject_cast<QTableWidget*>(widget);
        other && other != table && other->isVisible()) {
      CHECK(!dictionary);
      dictionary = other;
    }
  }
  CHECK(dictionary);
  CHECK_EQ(dictionary->rowCount(), 5);
  CHECK(dictionary->item(4, 0)->text() == QString::fromStdString(description));
  const int offset = dictionary->rowViewportPosition(3);
  const bool focused = offset >= 0 && offset < dictionary->viewport()->height();
  auto* bar = dictionary->verticalScrollBar();
  CHECK_GT(bar->maximum(), 0);
  bar->setValue(bar->maximum() / 3);
  const int saved = bar->value();
  caret->set_left(native(305));
  caret->set_right(native(323));
  manager.UpdateLayout(command);  // Only the cursor moved.
  app.processEvents();
  const bool kept = saved > 0 && bar->value() == saved;
  const QPersistentModelIndex row(dictionary->model()->index(3, 0));
  CHECK(row.isValid());
  for (int i = 0; i < 8; ++i) {
    caret->set_top(native(100 + i % 2));
    caret->set_bottom(native(120 + i % 2));
    manager.UpdateLayout(command);
    CHECK(row.isValid() && dictionary->isVisible() && bar->value() == saved);
  }
  manager.RefreshCurrentStyle();
  app.processEvents();
  CHECK(!row.isValid());
  CHECK(dictionary->isVisible() && bar->value() == saved);
  const QPersistentModelIndex old_title(dictionary->model()->index(3, 0));
  const auto original_title = usages->information(1).title();
  usages->mutable_information(1)->set_title("変更後");
  manager.UpdateLayout(command);
  CHECK(!old_title.isValid());
  CHECK(dictionary->item(3, 0)->text() == QStringLiteral("変更後"));
  usages->mutable_information(1)->set_title(original_title);
  manager.UpdateLayout(command);
  std::puts("QT61 caret_reuse=8 style=rebuilt new_text=rebuilt PASS");
  const auto wait = [](int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, Qt::PreciseTimer, &loop, &QEventLoop::quit);
    loop.exec();
  };
  // Inspect retirement synchronously, before a slow paint can legally
  // dispatch the replacement. Wait for visibility with a bounded loop.
  QElapsedTimer elapsed;
  const auto retired = [&] {
    CHECK(!dictionary->isVisible() && table->isVisible());
    CHECK_EQ(dictionary->rowCount(), 0);
  };
  const auto await_usage = [&] {
    QEventLoop loop;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
      if (dictionary->isVisible()) loop.quit();
    });
    poll.start(5);
    QTimer::singleShot(2000, Qt::PreciseTimer, &loop, &QEventLoop::quit);
    loop.exec();
    CHECK(dictionary->isVisible());
    CHECK_GE(elapsed.elapsed(), usages->delay());
  };
  usages->clear_delay();
  update(false, 300);
  retired();
  // A fresh page must retire the old list, even with the same row index.
  usages->set_delay(80);
  elapsed.start();
  update(false, 300);
  retired();
  caret->set_left(native(307));
  caret->set_right(native(325));
  manager.UpdateLayout(command);
  await_usage();
  usages->mutable_information(1)->set_title("新しい見出し");
  elapsed.restart();
  update(false, 300);
  retired();
  await_usage();
  CHECK(dictionary->item(3, 0)->text() == QStringLiteral("新しい見出し"));
  render(false, 300);
  usages->set_focused_index(0);
  render(false, 300);
  wait(125);
  CHECK(!dictionary->isVisible() && table->isVisible());
  usages->set_focused_index(1);
  render(false, 300);
  manager.HideAllWindows();
  wait(125);
  CHECK(!dictionary->isVisible() && !table->isVisible());
  CHECK_EQ(table->rowCount(), 0);
  CHECK_EQ(dictionary->rowCount(), 0);
  usages->set_delay(0);
  render(false, 300);
  CHECK(dictionary->isVisible());
  // Display-only clients cannot mint a click ticket. An internal redraw
  // preserves this page, whereas a second IPC command restarts the delay.
  info->clear_linux_candidate_page();
  for (int delay : {0, 80}) {
    usages->set_delay(delay);
    elapsed.restart();
    manager.UpdateLayout(command);
    if (delay) {
      retired();
      await_usage();
    }
    CHECK(dictionary->isVisible());
    bar->setValue(bar->maximum() / 3);
    const int before = bar->value();
    manager.RefreshCurrentStyle();
    app.processEvents();
    CHECK(dictionary->isVisible() && before > 0 && bar->value() == before);
    CHECK(info->linux_candidate_page().empty());
  }
  manager.UpdateLayout(command);
  CHECK(!dictionary->isVisible());
  usages->set_delay(0);
  render(false, 300);
  std::puts("QT60 display_only=preserved client_update=renewed PASS");
  std::puts("QT59 usage delay=1 replace=1 mismatch=0 retired=0 immediate=1 PASS");
  usages->set_focused_index(0);  // Same list, different candidate's entry.
  render(false, 300);
  const bool mismatched = !dictionary->isVisible();
  usages->set_focused_index(9);
  render(false, 300);
  const bool outside = !dictionary->isVisible();
  usages->set_focused_index(1);
  usages->mutable_information(1)->clear_candidate_id();
  render(false, 300);
  const bool unlinked = !dictionary->isVisible();
  std::printf("QT22 usage full=1 focus=%d preserve=%d mismatch=%d range=%d link=%d\n",
              focused, kept, mismatched, outside, unlinked);
  std::fflush(stdout);
  CHECK(focused && kept && mismatched && outside && unlinked);
  usages->mutable_information(1)->add_candidate_id(page->candidate(1).id());
  for (auto& entry : *usages->mutable_information()) {
    entry.set_description("用例");
  }
  render(true, 300);
  CHECK(dictionary->isVisible());
  CHECK(!dictionary->geometry().intersects(table->geometry()));
  CHECK(!dictionary->geometry().intersects(QRect(300, 100, 18, 20)));
  CHECK(app.primaryScreen()->availableGeometry().contains(dictionary->geometry()));
  std::puts("QT50 vertical_usage=outside");
  {
    mozc::config::Config cfg;
    cfg.set_linux_ibus_ruby_window(true);
    cfg.set_show_live_conversion_ruby_window(true);
    manager.SetReadingPlacement(cfg);
    info->set_linux_live_reading("かな");
    info->set_linux_conversion_status(RendererCommand::ApplicationInfo::BADGE_MOZC);
    const auto decorations = [&] {
      int count = 0;
      for (auto* w : app.topLevelWidgets()) {
        if (!w->isVisible() || (w->objectName() != "mozkeyLiveReading" &&
                               w->objectName() != "mozkeyConversionStatus")) continue;
        CHECK(!w->geometry().intersects(table->geometry()));
        ++count;
      }
      return count;
    };
    const auto focused_page = *page;
    render(false, 300);
    CHECK(dictionary->isVisible() && table->isVisible());
    CHECK_EQ(decorations(), 0);
    page->clear_usages();
    page->clear_focused_index();
    page->set_category(mozc::commands::SUGGESTION);
    render(false, 300);
    CHECK(!dictionary->isVisible() && table->isVisible());
    CHECK_EQ(decorations(), 2);
    *page = focused_page;
    usages = page->mutable_usages();
    render(false, 300);
    CHECK(dictionary->isVisible() && table->isVisible());
    CHECK_EQ(decorations(), 0);
    info->clear_linux_live_reading();
    info->clear_linux_conversion_status();
    manager.SetReadingPlacement(mozc::config::Config());
    std::puts("QT68 focus=usage suggestion=reading,status refocus=usage PASS");
  }
  std::fflush(stdout);
  for (auto& entry : *usages->mutable_information()) {
    entry.set_description(description);
  }
  render(true, 300);
  CHECK(dictionary->isVisible());
  CHECK(!dictionary->geometry().intersects(table->geometry()));
  CHECK(!dictionary->geometry().intersects(QRect(300, 100, 18, 20)));
  CHECK(app.primaryScreen()->availableGeometry().contains(dictionary->geometry()));
  CHECK_GT(bar->maximum(), 0);
  std::puts("QT50 vertical_long=scrollable");
  std::fflush(stdout);
  // Center the list on the actual logical screen. Long unbroken lines
  // require horizontal reflow even at fractional device pixel ratios.
  const QRect work = app.primaryScreen()->availableGeometry();
  std::string paragraph;
  for (int n = 0; n < 120; ++n) paragraph += "活用と意味を確かめる。";
  for (auto& entry : *usages->mutable_information()) {
    entry.set_description(paragraph);
  }
  for (int x : {work.left() + 12, work.center().x(), work.right() - 40}) {
    render(false, x);
    const QRect usage = dictionary->geometry();
    const QRect candidate = table->geometry();
    const bool separate = !usage.intersects(candidate);
    std::printf("QT56 x=%d area=%d,%d candidate=%d,%d,%d,%d "
                "usage=%d,%d,%d,%d separate=%d visible=%d scroll=%d\n",
                x, work.width(), work.height(), candidate.x(), candidate.y(),
                candidate.width(), candidate.height(), usage.x(), usage.y(),
                usage.width(), usage.height(), separate, dictionary->isVisible(),
                bar->maximum());
    std::fflush(stdout);
    CHECK(table->isVisible() && dictionary->isVisible());
    CHECK(separate);
    CHECK(!usage.intersects(QRect(x, 100, 18, 20)));
    CHECK(work.contains(usage));
    CHECK_GT(bar->maximum(), 0);
  }
  std::puts("QT56 horizontal_long=scrollable,outside");
  std::fflush(stdout);
  // Corruption in a different entry must not affect the candidate rows.
  usages->mutable_information(0)->add_candidate_id(page->candidate(1).id());
  render(true, 300);
  CHECK(!dictionary->isVisible() && table->isVisible());
  std::puts("QT50 cross_link=hidden");
  manager.HideAllWindows();
  CHECK(!scroll(0, 120));
  using Info = RendererCommand::ApplicationInfo;
  using Config = mozc::config::Config;
  const auto badge = [&]() -> QWidget* {
    for (auto* widget : app.topLevelWidgets()) {
      if (widget->objectName() == "mozkeyConversionStatus") return widget;
    }
    return nullptr;
  };
  CHECK(badge() && !badge()->isVisible());
  info->set_linux_conversion_status(Info::BADGE_MOZC);
  render(false, 350);
  CHECK(!badge()->isVisible());  // Focused list owns navigation.
  page->clear_usages();
  page->clear_focused_index();
  page->set_category(mozc::commands::SUGGESTION);
  render(false, 350);
  CHECK(badge()->isVisible() && table->isVisible());
  CHECK(!badge()->geometry().intersects(table->geometry()));
  CHECK(!badge()->geometry().intersects(QRect(350, 100, 18, 20)));
  info->clear_linux_candidate_page();
  command.mutable_output()->clear_candidate_window();
  Config::ConversionStatusIndicatorStyle style;
  style.set_shape(Config::CONVERSION_STATUS_CIRCLE);
  style.set_height(32);
  style.set_shadow_size(0);
  style.set_opacity_percent(100);
  style.set_reading_color(0xb01010);
  style.set_zenz_color(0x109010);
  style.set_label(Config::CONVERSION_STATUS_COLOR_ONLY);
  manager.SetConversionStatusStyle(style);
  const auto present = [&](Info::LinuxConversionStatus state) {
    info->set_linux_conversion_status(state);
    CHECK(manager.ExecCommand(command));
    app.processEvents();
    CHECK(!table->isVisible() && !dictionary->isVisible());
    CHECK(badge()->isVisible());
    CHECK(badge()->windowFlags().testFlag(Qt::WindowTransparentForInput));
    CHECK(badge()->windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus));
    CHECK(badge()->testAttribute(Qt::WA_ShowWithoutActivating));
    CHECK(!badge()->hasFocus());
    CHECK(app.primaryScreen()->availableGeometry().contains(badge()->geometry()));
    const auto image = badge()->grab().toImage();
    CHECK(!image.isNull());
    return image.pixelColor(image.width()/2, image.height()/2);
  };
  const auto reading = present(Info::BADGE_READING);
  CHECK_EQ(badge()->width(), 32);
  CHECK_EQ(badge()->height(), 32);
  CHECK_GT(reading.red(), reading.green());
  const auto applied = present(Info::BADGE_AI);
  CHECK_GT(applied.green(), applied.red());
  style.set_height(48);
  manager.SetConversionStatusStyle(style);
  manager.RefreshCurrentStyle();
  CHECK_EQ(badge()->width(), 48);
  style.set_height(32);
  style.set_shape(Config::CONVERSION_STATUS_ROUNDED_RECT);
  style.set_label(Config::CONVERSION_STATUS_FULL_LABEL);
  style.set_width(72);
  style.set_border_width(3);
  style.set_shadow_size(12);
  style.set_placement(Config::CONVERSION_STATUS_PREEDIT_BELOW);
  manager.SetConversionStatusStyle(style);
  present(Info::BADGE_AI_PENDING);
  CHECK_GE(badge()->y(), 120);
  CHECK_GE(badge()->width(), 72);
  info->mutable_composition_target()->set_vertical_writing(true);
  style.set_placement(Config::CONVERSION_STATUS_AUTO);
  manager.SetConversionStatusStyle(style);
  present(Info::BADGE_READING_JA);
  CHECK(!badge()->geometry().intersects(QRect(350, 100, 18, 20)));
  info->clear_linux_conversion_status();
  CHECK(manager.ExecCommand(command));
  CHECK(!badge()->isVisible());
  present(Info::BADGE_MOZC);
  command.set_visible(false);
  CHECK(manager.ExecCommand(command));
  CHECK(!badge()->isVisible());
  std::puts("QT51 badge=state,color,geometry,focus,composition,suggestion,hide PASS");
  QWidget* ruby = nullptr;
  for (auto* w : app.topLevelWidgets()) {
    if (w->objectName() == "mozkeyLiveReading") ruby = w;
  }
  CHECK(ruby && !ruby->isVisible());
  command.set_visible(true);
  info->set_linux_live_reading("ひらがな & <b>");
  info->clear_linux_conversion_status();
  render(false, 350);
  CHECK(!ruby->isVisible());
  Config cfg;
  cfg.set_linux_ibus_ruby_window(true);
  cfg.set_show_live_conversion_ruby_window(true);
  manager.SetReadingPlacement(cfg);
  render(false, 350);
  CHECK(ruby->isVisible() && !badge()->isVisible());
  CHECK(ruby->windowFlags().testFlag(Qt::WindowTransparentForInput));
  CHECK(ruby->windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus));
  CHECK(ruby->testAttribute(Qt::WA_ShowWithoutActivating));
  CHECK_LT(ruby->geometry().bottom(), 100);
  CHECK(!ruby->grab().isNull());
  const int height = ruby->height();
  cfg.set_linux_ibus_ruby_window(false);
  manager.SetReadingPlacement(cfg);
  manager.RefreshCurrentStyle();
  CHECK(!ruby->isVisible());
  cfg.set_linux_ibus_ruby_window(true);
  manager.SetReadingPlacement(cfg);
  manager.RefreshCurrentStyle();
  CHECK(!ruby->isVisible());  // No redisplay of retired reading.
  std::puts("QT60 refresh=badge,ruby,usage,scroll retired=empty PASS");
  render(true, 350);
  CHECK_GT(ruby->x(), 367);
  CHECK_GT(ruby->height(), ruby->width());
  CHECK_GT(ruby->height(), height);
  CHECK(!ruby->geometry().intersects(QRect(350, 100, 18, 20)));
  caret->set_right(caret->left());
  CHECK(manager.ExecCommand(command));
  CHECK(ruby->isVisible());
  CHECK_GT(ruby->x(), 350);
  caret->set_bottom(caret->top());
  CHECK(manager.ExecCommand(command));
  CHECK(!ruby->isVisible());
  std::puts("QT54 anchor=vertical-thin,empty-hidden PASS");
  info->set_linux_live_reading("ひらがな");
  render(true, app.primaryScreen()->availableGeometry().width() - 22);
  CHECK(ruby->isVisible());
  CHECK_LT(ruby->geometry().right(), app.primaryScreen()->availableGeometry().width() - 22);
  render(false, 350);
  present(Info::BADGE_MOZC);
  CHECK(!ruby->geometry().intersects(badge()->geometry()));
  cfg.set_ruby_window_placement_mode(Config::RUBY_WINDOW_FIXED_SCREEN);
  cfg.set_ruby_window_fixed_x_percent(40);
  cfg.set_ruby_window_fixed_y_percent(60);
  cfg.set_ruby_window_fixed_wrap_width_percent(30);
  manager.SetReadingPlacement(cfg);
  info->clear_linux_conversion_status();
  info->set_linux_live_reading(std::string(110, 'a'));
  render(false, 350);
  const QRect area = app.primaryScreen()->availableGeometry();
  CHECK(ruby->isVisible() && area.contains(ruby->geometry()));
  CHECK_GT(ruby->height(), height);
  CHECK_LE(std::abs(ruby->geometry().center().x() - area.width() * .4), 2);
  CHECK_LE(std::abs(ruby->geometry().center().y() - area.height() * .6), 2);
  CHECK_LE(ruby->width(), qRound(area.width() * .3));
  std::string vertical;
  for (int i = 0; i < 20; ++i) vertical += "かな";
  info->set_linux_live_reading(vertical);
  render(true, 350);
  CHECK(ruby->isVisible() && area.contains(ruby->geometry()));
  CHECK_LE(ruby->height(), qRound(area.height() * .3));
  CHECK_GT(ruby->width(), height);
  CHECK(!ruby->grab().isNull());
  info->set_linux_live_reading("あ");
  render(false, 350);
  CHECK(ruby->isVisible());
  CHECK_EQ(ruby->height(), height);
  std::puts("QT54 window=vertical,avoid,left,fixed,column-wrap,return-horizontal PASS");
  for (const std::string& bad : {std::string("x\ny"), std::string(4097, 'a'),
                                  std::string("x\xe2\x80\xae")}) {
    info->set_linux_live_reading(bad);
    render(false, 350);
    CHECK(!ruby->isVisible());
  }
  info->set_linux_live_reading("ぶん");
  render(false, 350);
  CHECK(ruby->isVisible());
  // Reload actual profile values, then measure logical pixels across
  // orientations. A change in display DPI must not double-scale the padding.
  cfg.set_ruby_window_font_name("Noto Sans CJK JP");
  cfg.set_ruby_window_font_weight(800);
  cfg.set_ruby_window_opacity_percent(70);
  cfg.set_ruby_window_custom_corner_radius(4);
  cfg.set_ruby_window_composition_gap(12);
  for (const int percent : {100, 150, 200}) {
    cfg.set_ruby_window_size_percent(percent);
    const auto measure = [&](bool vertical, int padding) {
      cfg.set_ruby_window_horizontal_padding(padding);
      cfg.set_ruby_window_vertical_padding(padding / 3);
      CHECK(mozc::config::ConfigHandler::SetConfig(cfg));
      mozc::renderer::UpdateRendererStyleFromConfig();
      const auto style = mozc::renderer::RendererStyleHandler::GetRubyWindowStyle();
      CHECK_EQ(style.font_name, "Noto Sans CJK JP");
      CHECK_EQ(style.font_weight, 800);
      CHECK_EQ(style.opacity_percent, 70);
      CHECK_EQ(style.corner_radius, 4);
      CHECK_EQ(style.composition_gap, 12);
      render(vertical, 350);
      CHECK(ruby->isVisible() && area.contains(ruby->geometry()));
      CHECK(!ruby->grab().isNull());
      return ruby->size();
    };
    for (const bool vertical : {false, true}) {
      const QSize bare = measure(vertical, 0);
      const QSize padded = measure(vertical, 9);
      const QSize diff(2 * qRound(9 * percent / 150.0),
                       2 * qRound(3 * percent / 150.0));
      CHECK(padded - bare == (vertical ? diff.transposed() : diff));
    }
  }
  std::puts("QT72 ruby=profile,font,weight,opacity,radius,gap,padding,100,150,200,both PASS");
  command.set_visible(false);
  CHECK(manager.ExecCommand(command));
  manager.RefreshCurrentStyle();
  CHECK(!ruby->isVisible());
  std::puts("QT52 ruby=consent,anchor,vertical,badge,fixed,wrap,validation,hide PASS");
  close(fd);
  std::puts("QT22 wheel=next,previous,horizontal,ctrl,fraction,new_page,last,first,hidden PASS");
  return 0;
}
