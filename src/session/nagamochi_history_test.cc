// Copyright 2026. Licensed under the same terms as Mozc.
#include "session/nagamochi_history.h"

#include <string>

#include "testing/gunit.h"
#include "zenz/nagamochi.h"

namespace mozc::session {
namespace {

TEST(NagamochiHistoryTest, StageTwoQueryOmitsAbsentContext) {
  EXPECT_EQ(NagamochiHistory::Query("きょうとではたらく", "", ""),
            "\uEE00キョウトデハタラク\uEE01");
  EXPECT_EQ(NagamochiHistory::Query("あう", "また ", "日"),
            "\uEE02また　\uEE07日\uEE00アウ\uEE01");
  EXPECT_EQ(NagamochiHistory::Query("なまえ", "甲" + std::string(40,'x'),
                                     std::string(40,'y') + "乙"),
            "\uEE02" + std::string(40,'x') + "\uEE07" + std::string(40,'y') +
                "\uEE00ナマエ\uEE01");
}

TEST(NagamochiHistoryTest, ReferenceFollowsEosAndPrecedesBothContexts) {
  const auto query = NagamochiHistory::Query("あう", "また", "日");
  const std::string eos(1, '\0');
  NagamochiHistory history;
  ASSERT_NE(history.Record("前文"), 0);
  const auto correction = history.Record("京都", "きょうと");
  ASSERT_NE(correction, 0);
  const std::string prefix = "前文" + eos + "\uEE00キョウト\uEE01京都" + eos;
  for (const bool use_history : {false, true}) {
    auto prompt = use_history ? history.WithHistory(query) : query;
    NagamochiHistory::AddReferenceText("例文 参照", &prompt);
    EXPECT_EQ(prompt, (use_history ? prefix : std::string()) +
                          "\uEE04例文　参照\uEE02また\uEE07日\uEE00アウ\uEE01");
  }
  EXPECT_EQ(history.WithHistory(query), prefix + query);
  history.Undo(correction);
  auto after_undo = history.WithHistory(query);
  NagamochiHistory::AddReferenceText("参考", &after_undo);
  EXPECT_EQ(after_undo, "前文" + eos + "\uEE04参考" + query);
}

TEST(NagamochiHistoryTest, ReferenceUsesUnicodeLimitAndRejectsUnsafeSettings) {
  const auto query = NagamochiHistory::Query("へんかん", {}, {});
  EXPECT_TRUE(NagamochiHistory::IsValidReferenceText(""));
  for (const auto* unit : {"字", "𠮷"}) {
    std::string text;
    for (int i = 0; i < 64; ++i) text += unit;
    EXPECT_TRUE(NagamochiHistory::IsValidReferenceText(text));
    auto prompt = query;
    NagamochiHistory::AddReferenceText(text, &prompt);
    EXPECT_EQ(prompt, "\uEE04" + text + query);
    text += unit;
    EXPECT_FALSE(NagamochiHistory::IsValidReferenceText(text));
    prompt = query;
    NagamochiHistory::AddReferenceText(text, &prompt);
    EXPECT_EQ(prompt, query);
  }
  for (const auto* text : {"\uEE04", "\uEEFF", "\t", "\n", "\xff",
                           "例</s>", "[PAD]", "user@example.org"}) {
    EXPECT_FALSE(NagamochiHistory::IsValidReferenceText(text));
    auto prompt = query;
    NagamochiHistory::AddReferenceText(text, &prompt);
    EXPECT_EQ(prompt, query);
  }
  EXPECT_FALSE(NagamochiHistory::IsValidReferenceText(std::string("A\0B", 3)));
  for (const auto* text : {"", " 　"}) {
    auto prompt = query;
    NagamochiHistory::AddReferenceText(text, &prompt);
    EXPECT_EQ(prompt, query);
  }
}

TEST(NagamochiHistoryTest, ReferenceNeverEvictsHistoryOrCutsAnExample) {
  NagamochiHistory history;
  ASSERT_NE(history.Record("履歴"), 0);
  const std::string marker_and_text = "\uEE04見本";
  for (const size_t extra : {0u, 1u}) {
    std::string prompt = history.WithHistory("q");
    prompt.resize(nagamochi::kMaxInputBytes - marker_and_text.size() + extra, 'a');
    const std::string before = prompt;
    NagamochiHistory::AddReferenceText("見本", &prompt);
    if (extra == 0) {
      EXPECT_EQ(prompt.size(), nagamochi::kMaxInputBytes);
      EXPECT_EQ(prompt, std::string("履歴") + '\0' + marker_and_text +
                            before.substr(std::string("履歴").size() + 1));
    } else {
      EXPECT_EQ(prompt, before);
    }
  }
  auto proxy = NagamochiHistory::Query("きむらさん", {}, {});
  const auto original = proxy;
  NagamochiHistory::AddReferenceText("木村さん", &proxy);
  EXPECT_EQ(proxy, original);
}

TEST(NagamochiHistoryTest, ConfirmationAndCorrectionAreDifferent) {
  NagamochiHistory h;
  const std::string eos(1, '\0');
  const auto query = NagamochiHistory::Query("かなえさん", {}, {});
  const auto top = h.Record("招待したのは");
  const auto correction = h.Record("佳苗", "かなえ");
  ASSERT_NE(top, 0);
  ASSERT_NE(correction, 0);
  const std::string expected = "招待したのは" + eos +
      "\uEE00カナエ\uEE01佳苗" + eos + query;
  EXPECT_EQ(h.WithHistory(query), expected);
  h.Undo(top);
  EXPECT_EQ(h.WithHistory(query), expected);
  h.Undo(correction);
  h.Undo(correction);
  EXPECT_EQ(h.WithHistory(query), "招待したのは" + eos + query);
  h.Clear();
  EXPECT_EQ(h.WithHistory(query), query);
  ASSERT_NE(h.Record("新規"), 0);
  h.Undo(top);
  EXPECT_FALSE(h.empty());
}

TEST(NagamochiHistoryTest, KeepsWholeRecordsOutsideSingleInflectionCollision) {
  for (const bool corrected : {false, true}) {
    NagamochiHistory h;
    const std::string eos(1, '\0');
    const std::string verb[] = {"かなえる"};
    const std::string same[] = {"かなえ"};
    ASSERT_NE(h.Record("先"), 0);
    const auto id = h.RecordCommit("佳苗", "かなえ", corrected);
    ASSERT_NE(id, 0);
    const auto last = h.Record("後");
    ASSERT_NE(last, 0);
    const std::string record = corrected ? "\uEE00カナエ\uEE01佳苗" : "佳苗";
    const auto full = "先" + eos + record + eos + "後" + eos + "q";
    EXPECT_EQ(h.WithHistory("q", "ゆめをかなえる", verb),
              "先" + eos + "後" + eos + "q");
    EXPECT_EQ(h.WithHistory("q", "かなえさんがゆめをかなえる", verb), full);
    EXPECT_EQ(h.WithHistory("q", "かなえ", same), full);
    EXPECT_EQ(h.WithHistory("q", "かなえさん"), full);
    EXPECT_EQ(h.WithHistory("q"), full);
    h.Undo(last);
    h.Undo(id);
    EXPECT_EQ(h.WithHistory("q"), "先" + eos + "q");
  }
}

TEST(NagamochiHistoryTest, ConjugationExclusionDoesNotExpandReplayBudget) {
  NagamochiHistory h;
  std::string long_text;
  for (int i = 0; i < 93; ++i) long_text += "あ";
  ASSERT_NE(h.Record(long_text), 0);
  ASSERT_NE(h.Record("佳苗", "かなえ"), 0);
  const std::string words[] = {"かなえる"};
  EXPECT_EQ(h.WithHistory("q", "ゆめをかなえる", words), "q");
  EXPECT_EQ(h.RecordCommit("佳苗", "user@example.org", false), 0);
  EXPECT_EQ(h.RecordCommit("佳苗", "\uEE00", false), 0);
  EXPECT_EQ(h.RecordCommit("佳苗", "", true), 0);
  h.Clear();
  ASSERT_NE(h.Record("叶え", "かなえ"), 0);
  EXPECT_EQ(h.WithHistory("q", "かなえる", words), h.WithHistory("q"));
}

TEST(NagamochiHistoryTest, RejectsReservedSensitiveAndMalformedText) {
  NagamochiHistory h;
  for (auto input : {"\uEE00", "\uEE01", "\uEE08", "\uEE0F", "</s>",
                     "[UNK]", "\xff", "\n", "\xc0\x80", "\xed\xa0\x80"}) {
    EXPECT_TRUE(NagamochiHistory::Query(input, "", "").empty());
    EXPECT_EQ(h.Record(input), 0);
    EXPECT_EQ(h.Record("候補", input), 0);
  }
  EXPECT_EQ(h.Record("user@example.org"), 0);
  EXPECT_EQ(h.Record(std::string("A\0B", 3)), 0);
  EXPECT_EQ(h.Record(""), 0);
  EXPECT_TRUE(h.empty());
}

TEST(NagamochiHistoryTest, TailKeepsGraphemesAndOriginalPrivacy) {
  NagamochiHistory h;
  std::string tail;
  for (int i = 0; i < 94; ++i) tail += "あ";
  const auto query = NagamochiHistory::Query("はし", {}, {});
  const std::string eos(1, '\0');
  // Five bytes remain. A separated combining mark or IVS would fit.
  for (const std::string unit : {"か\u3099", "神\U000E0100", "👩‍💻"}) {
    ASSERT_NE(h.Record("先" + unit + tail), 0);
    EXPECT_EQ(h.WithHistory(query), tail + eos + query);
    h.Clear();
  }
  for (const std::string prefix : {"user@example.org", "暗証番号", "\uEE00",
                                   "<s>", "\n", "\xff"}) {
    EXPECT_EQ(h.Record(prefix + tail + "末尾"), 0);
    EXPECT_EQ(h.Record("安全", prefix + tail + "末尾"), 0);
  }
  EXPECT_EQ(h.Record(std::string(257, 'x')), 0);
  EXPECT_TRUE(h.empty());
  ASSERT_NE(h.Record("先頭" + tail + "字ab"), 0);
  EXPECT_EQ(h.WithHistory(query), tail + "字ab" + eos + query);
}

TEST(NagamochiHistoryTest, TailKeepsWholeUnitsAtEveryByteBoundary) {
  constexpr size_t kBudget = nagamochi::kMaxHistoryBytes - 1;
  for (const std::string unit : {"ｶﾞ", "ﾊﾟ", "か\u3099", "e\u0301", "e\u0301\u0327",
                                 "1\u20E3", "\u1100\u1161\u11A8", "神\U000E0100",
                                 "👩‍💻"}) {
    SCOPED_TRACE(unit);
    for (size_t room = 0; room <= unit.size(); ++room) {
      SCOPED_TRACE(room);
      const size_t bytes = kBudget - room;
      std::string tail;
      for (size_t i = 0; i < bytes / 3; ++i) tail += "あ";
      tail.append(bytes % 3, 'a');
      NagamochiHistory h;
      ASSERT_NE(h.Record("接頭辞" + unit + tail), 0);
      if (room == unit.size()) tail.insert(0, unit);
      EXPECT_EQ(h.WithHistory("q"), tail + '\0' + "q");
    }
  }
}

TEST(NagamochiHistoryTest, OversizedCorrectionFallsBackToUnpairedSurface) {
  NagamochiHistory h;
  std::string key, value;
  for (int i = 0; i < 50; ++i) {
    key += "あ";
    value += "亜";
  }
  const std::string eos(1, '\0');
  ASSERT_NE(h.Record("直前"), 0);
  const auto id = h.Record(value, key);
  ASSERT_NE(id, 0);
  EXPECT_EQ(h.WithHistory("q"), "直前" + eos + value + eos + "q");
  h.Undo(id);
  EXPECT_EQ(h.WithHistory("q"), "直前" + eos + "q");
}

TEST(NagamochiHistoryTest, ProxiedSentenceForgetsOriginalReading) {
  NagamochiHistory h;
  const std::string eos(1, '\0');
  bool proxy = false;
  ASSERT_NE(h.RecordCommit("昨日咲良さんと", "きのうさくらさんと", true,
                           "咲良"), 0);
  EXPECT_EQ(h.WithHistory("q", {}, {}, {}, &proxy), "昨日木村さんと" + eos + "q");
  EXPECT_TRUE(proxy);
  for (const auto& query : {"木村", "きむら", "キムラ"}) {
    EXPECT_EQ(h.WithHistory(query, {}, {}, {}, &proxy), query);
    EXPECT_FALSE(proxy);
  }
  EXPECT_EQ(h.RecordCommit("咲良と木村", "さくらときむら", false, "咲良"), 0);
  EXPECT_EQ(h.RecordCommit("咲良と咲良", "さくらとさくら", false, "咲良"), 0);
  EXPECT_EQ(h.RecordCommit("咲良さん", "さくらさん", true, "佳苗"), 0);
  EXPECT_EQ(h.RecordCommit("暗証番号は咲良", "さくら", true, "咲良"), 0);
  h.Clear();
  std::string tail;
  for (int i = 0; i < 94; ++i) tail += "あ";
  ASSERT_NE(h.RecordCommit("咲良" + tail, "さくら", false, "咲良"), 0);
  EXPECT_EQ(h.WithHistory("q", {}, {}, {}, &proxy), tail + eos + "q");
  EXPECT_FALSE(proxy);
}

TEST(NagamochiHistoryTest, IsolatedNameRequiresAnAlignedNounOnReplay) {
  NagamochiHistory h;
  const std::string eos(1, '\0');
  const std::string names[] = {"さくら"};
  ASSERT_NE(h.Record("先"), 0);
  const auto id = h.RecordCommit("咲良", "さくら", true, "咲良");
  ASSERT_NE(id, 0);
  const auto before = "先" + eos;
  EXPECT_EQ(h.WithHistory("q", "さくらがさく"), before + "q");
  EXPECT_EQ(h.WithHistory("q", "さくらとさくら", {}, names), before + "q");
  EXPECT_EQ(h.WithHistory("q", "なつさん", {}, names), before + "q");
  EXPECT_EQ(h.WithHistory("q", "さくらがさく", {}, names),
            before + "咲良" + eos + "q");
  const std::string compound[] = {"さくらさん"};
  EXPECT_EQ(h.WithHistory("q", "さくらさん", {}, compound), before + "q");
  EXPECT_EQ(h.WithHistory("q", "さくらさん", {}, names),
            before + "\uEE00サクラ\uEE01咲良" + eos + "q");
  h.Undo(id);
  EXPECT_EQ(h.WithHistory("q", "さくらさん", {}, names), before + "q");
}

TEST(NagamochiHistoryTest, EvictsWholeRecordsAndKeepsSessionsSeparate) {
  NagamochiHistory a, b;
  for (size_t i = 0; i < nagamochi::kMaxRecords + 1; ++i) {
    ASSERT_NE(a.Record(i == 0 ? "旧" : "新"), 0);
  }
  auto q = NagamochiHistory::Query("つぎ", {}, {});
  EXPECT_EQ(a.WithHistory(q).find("旧"), std::string::npos);
  EXPECT_EQ(b.WithHistory(q), q);
  std::string long_text;
  for (int i = 0; i < 93; ++i) long_text += "あ";
  long_text += "a";
  const auto id = a.Record(long_text + "こんにちは");
  ASSERT_NE(id, 0);
  EXPECT_EQ(a.WithHistory(q),
            long_text.substr(9) + "こんにちは" + std::string(1, '\0') + q);
  a.Undo(id);
  ASSERT_NE(a.Record(long_text), 0);
  EXPECT_EQ(a.WithHistory(q).size(), 285 + q.size());
  EXPECT_EQ(a.WithHistory(std::string(879,'b')), std::string(879,'b'));
}
}  // namespace
}  // namespace mozc::session
