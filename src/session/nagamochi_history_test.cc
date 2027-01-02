// Copyright 2026. Licensed under the same terms as Mozc.
#include "session/nagamochi_history.h"

#include <string>
#include <string_view>

#include "testing/gunit.h"
#include "zenz/nagamochi.h"

namespace mozc::session {
namespace {

std::string FillBytes(size_t bytes) {
  std::string text;
  while (bytes >= 3) {
    text += "あ";
    bytes -= 3;
  }
  return text.append(bytes, 'a');
}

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

TEST(NagamochiHistoryTest, ContextLimitDoesNotSplitTextUnits) {
  for (const std::string unit : {"か\u3099", "は\u309A", "ｶﾞ", "ﾊﾟ",
                                 "神\U000E0100", "葛\uFE00", "🇯🇵", "👩‍💻"}) {
    SCOPED_TRACE(unit);
    const std::string inner = FillBytes(39 * 3);
    const auto query = NagamochiHistory::Query(
        "あう", "先" + unit + inner, inner + unit + "後");
    EXPECT_EQ(query, "\uEE02" + inner + "\uEE07" + inner + "\uEE00アウ\uEE01");
  }
  const std::string inner = FillBytes(38 * 3);
  EXPECT_EQ(NagamochiHistory::Query("あう", "先ｶﾞ" + inner, inner + "か\u3099後"),
            "\uEE02ｶﾞ" + inner + "\uEE07" + inner + "か\u3099\uEE00アウ\uEE01");
}

TEST(NagamochiHistoryTest, OmitsEmptyContextWithoutLosingHistoryOrReference) {
  std::string unit = "か";
  for (int i = 0; i < 40; ++i) unit += "\u3099";
  const auto query = NagamochiHistory::Query("あう", unit, unit);
  EXPECT_EQ(query, "\uEE00アウ\uEE01");
  NagamochiHistory h;
  ASSERT_NE(h.Record("前の確定"), 0);
  EXPECT_EQ(h.WithHistory(query, {}, {}, {}, nullptr, "参考"),
            std::string("前の確定") + '\0' + "\uEE04参考" + query);
  // A disallowed marker beyond the budget still invalidates the whole side.
  EXPECT_EQ(NagamochiHistory::Query("あう", "\uEE00" + unit + "後",
                                  "先" + unit + "\uEE01"), query);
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
    auto prompt = query;
    if (use_history) {
      prompt = history.WithHistory(query, {}, {}, {}, nullptr, "例文 参照");
    } else {
      NagamochiHistory::AddReferenceText("例文 参照", &prompt);
    }
    EXPECT_EQ(prompt, (use_history ? prefix : std::string()) +
                          "\uEE04例文　参照\uEE02また\uEE07日\uEE00アウ\uEE01");
  }
  EXPECT_EQ(history.WithHistory(query), prefix + query);
  history.Undo(correction);
  const auto after_undo =
      history.WithHistory(query, {}, {}, {}, nullptr, "参考");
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

TEST(NagamochiHistoryTest, ReservesCompleteNormalizedTopicBeforeHistory) {
  NagamochiHistory h;
  const std::string eos(1, '\0');
  ASSERT_NE(h.Record("古"), 0);
  ASSERT_NE(h.Record("新"), 0);
  const auto with_topic = [&](std::string_view query, std::string_view text) {
    return h.WithHistory(query, {}, {}, {}, nullptr, text);
  };
  const std::string topic = "\uEE04見　本";
  const std::string both = "古" + eos + "新" + eos;
  std::string query(nagamochi::kMaxInputBytes - both.size() - topic.size(), 'q');
  const auto full = with_topic(query, "見 本");
  EXPECT_EQ(full, both + topic + query);
  EXPECT_EQ(full.size(), 880u);
  const auto scope = h.ScopeForPrompt(full);
  EXPECT_NE(scope, 0);
  query += 'q';
  const auto shorter = with_topic(query, "見 本");
  EXPECT_EQ(shorter, "新" + eos + topic + query);
  EXPECT_NE(h.ScopeForPrompt(shorter), scope);
  for (const auto* invalid : {"", " 　", "user@example.org", "\uEE04"}) {
    EXPECT_EQ(with_topic(query, invalid), both + query);
  }
  // The query itself takes precedence. Do not send part of a sample.
  query.resize(nagamochi::kMaxInputBytes - topic.size(), 'q');
  EXPECT_EQ(with_topic(query, "見 本"), topic + query);
  query += 'q';
  EXPECT_EQ(with_topic(query, "見 本"), both + query);
  EXPECT_TRUE(with_topic("", "見本").empty());
}

TEST(NagamochiHistoryTest, FullReferenceKeepsMostRecentWholeRecords) {
  NagamochiHistory h;
  const auto query = NagamochiHistory::Query(
      FillBytes(72), FillBytes(120), FillBytes(120));
  const auto sample = FillBytes(192);  // 64 characters.
  const auto record = FillBytes(36);
  std::string prefix;
  for (int i = 0; i < 10; ++i) {
    ASSERT_NE(h.Record(record), 0);
    if (i != 0) prefix += record + '\0';
  }
  EXPECT_EQ(h.WithHistory(query), record + '\0' + prefix + query);
  EXPECT_EQ(h.WithHistory(query, {}, {}, {}, nullptr, sample),
            prefix + "\uEE04" + sample + query);
}

TEST(NagamochiHistoryTest, ReferenceHonorsProxyProtection) {
  NagamochiHistory h;
  const auto proxy = NagamochiHistory::Query("きむらさん", {}, {});
  EXPECT_EQ(h.WithHistory(proxy, {}, {}, {}, nullptr, "木村さん"), proxy);
  ASSERT_NE(h.RecordCommit("昨日桜さんと", "きのうさくらさんと", true, "桜"), 0);
  bool used = false;
  const std::string prefix = std::string("昨日木村さんと") + '\0';
  EXPECT_EQ(h.WithHistory("q", {}, {}, {}, &used, "木村さん"), prefix + "q");
  EXPECT_TRUE(used);
  EXPECT_EQ(h.WithHistory("q", {}, {}, {}, &used, "参考"),
            prefix + "\uEE04参考q");
  EXPECT_TRUE(used);
  EXPECT_EQ(h.WithHistory(proxy, {}, {}, {}, &used, "参考"),
            "\uEE04参考" + proxy);
  EXPECT_FALSE(used);
}

TEST(NagamochiHistoryTest, OnlyConflictingOlderCorrectionsLoseTheirReading) {
  NagamochiHistory h;
  const std::string eos(1, '\0');
  const auto key = NagamochiHistory::Query("いし", {}, {});
  const auto other = NagamochiHistory::Query("いしゃ", {}, {});
  ASSERT_NE(h.Record("医師", "いし"), 0);
  ASSERT_NE(h.Record("医者", "いしゃ"), 0);
  ASSERT_NE(h.RecordCommit("意思", "いし", false), 0);
  const std::string context = other + "医者" + eos + "意思" + eos;
  const std::string before = key + "医師" + eos + context;
  EXPECT_EQ(h.WithHistory("q"), before + "q");
  const auto original = h.ScopeForPrompt(before + "q");
  const auto stone = h.Record("石", "イシ");
  ASSERT_NE(stone, 0);
  const std::string changed = "医師" + eos + context + key + "石" + eos;
  EXPECT_EQ(h.WithHistory("q"), changed + "q");
  const auto scope = h.ScopeForPrompt(changed + "q");
  EXPECT_NE(scope, original);
  EXPECT_EQ(h.ScopeForPrompt(h.WithHistory("r")), scope);
  const auto doctor = h.Record("医師", "いし");
  ASSERT_NE(doctor, 0);
  EXPECT_EQ(h.WithHistory("q"), before + "石" + eos + key + "医師" + eos + "q");
  h.Undo(doctor);
  EXPECT_EQ(h.WithHistory("q"), changed + "q");
  h.Undo(stone);
  EXPECT_EQ(h.WithHistory("q"), before + "q");
  EXPECT_NE(h.ScopeForPrompt(before + "q"), original);
}

TEST(NagamochiHistoryTest, OnlyEligibleCorrectionsCanOverrideOlderOnes) {
  NagamochiHistory h;
  const std::string eos(1, '\0');
  const auto key = NagamochiHistory::Query("かなえ", {}, {});
  ASSERT_NE(h.Record("かなえ", "かなえ"), 0);
  const std::string first = key + "かなえ" + eos;
  const auto name = h.RecordCommit("佳苗", "かなえ", true, "佳苗");
  ASSERT_NE(name, 0);
  const std::string nouns[] = {"かなえ"};
  EXPECT_EQ(h.WithHistory("q"), first + "q");
  EXPECT_EQ(h.WithHistory("q", "かなえ", {}, nouns), first + "佳苗" + eos + "q");
  EXPECT_EQ(h.WithHistory("q", "かなえさん", {}, nouns),
            "かなえ" + eos + key + "佳苗" + eos + "q");
  h.Undo(name);
  ASSERT_NE(h.Record("佳苗", "かなえ"), 0);
  const std::string verbs[] = {"かなえる"};
  EXPECT_EQ(h.WithHistory("q", "ゆめをかなえる", verbs), first + "q");
}

TEST(NagamochiHistoryTest, RemovingReadingDoesNotBackfillOldRecords) {
  NagamochiHistory h;
  const std::string eos(1, '\0');
  const auto key = NagamochiHistory::Query("はし", {}, {});
  ASSERT_NE(h.Record("旧"), 0);
  ASSERT_NE(h.Record("橋", "はし"), 0);
  ASSERT_NE(h.Record("箸", "はし"), 0);
  const std::string latest = key + "箸" + eos;
  const std::string query(nagamochi::kMaxInputBytes - 2 * latest.size(), 'q');
  EXPECT_EQ(h.WithHistory(query), "橋" + eos + latest + query);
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
  // The oldest record would fit after the collision was removed.
  ASSERT_NE(h.Record("旧"), 0);
  const size_t remaining =
      nagamochi::kMaxHistoryBytes -
      NagamochiHistory::Query("かなえ", {}, {}).size() -
      std::string("佳苗").size() - 1;
  const auto front = FillBytes(remaining / 2 - 1);
  const auto back = FillBytes(remaining - remaining / 2 - 1);
  ASSERT_NE(h.Record(front), 0);
  ASSERT_NE(h.Record(back), 0);
  ASSERT_NE(h.Record("佳苗", "かなえ"), 0);
  const std::string words[] = {"かなえる"};
  EXPECT_EQ(h.WithHistory("q").size(), nagamochi::kMaxHistoryBytes + 1);
  EXPECT_EQ(h.WithHistory("q", "ゆめをかなえる", words),
            front + '\0' + back + '\0' + "q");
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
  const std::string tail = FillBytes(nagamochi::kMaxRecordBytes - 6);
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

TEST(NagamochiHistoryTest, TrimmedHistoryStillSkipsIsolatedTrailingJamo) {
  NagamochiHistory history;
  const auto suffix = FillBytes(nagamochi::kMaxRecordBytes - 7);
  ASSERT_NE(history.Record("前\u11A8\u1161" + suffix), 0);
  EXPECT_EQ(history.WithHistory("q"), suffix + '\0' + "q");
}

TEST(NagamochiHistoryTest, TailKeepsWholeUnitsAtEveryByteBoundary) {
  constexpr size_t kBudget = nagamochi::kMaxRecordBytes - 1;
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
  const std::string tail = FillBytes(nagamochi::kMaxRecordBytes - 6);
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
  a.Clear();
  const auto long_text = FillBytes(nagamochi::kMaxRecordBytes - 8);
  const auto id = a.Record(long_text + "こんにちは");
  ASSERT_NE(id, 0);
  EXPECT_EQ(a.WithHistory(q),
            long_text.substr(9) + "こんにちは" + std::string(1, '\0') + q);
  a.Undo(id);
  ASSERT_NE(a.Record(long_text), 0);
  EXPECT_EQ(a.WithHistory(q).size(), long_text.size() + 1 + q.size());
  const std::string big_query(nagamochi::kMaxInputBytes - 1, 'b');
  EXPECT_EQ(a.WithHistory(big_query), big_query);
}

TEST(NagamochiHistoryTest, RecordBoundStaysIndependentOfWindow) {
  const std::string eos(1, '\0');
  const auto value = FillBytes(150);
  const auto key = FillBytes(150);
  ASSERT_EQ(NagamochiHistory::Query(key, {}, {}).size() + value.size() + 1, 307u);
  NagamochiHistory h;
  ASSERT_NE(h.Record(value, key), 0);
  EXPECT_EQ(h.WithHistory("q"), value + eos + "q");
  // A correction at the exact record limit fits. One more byte demotes it.
  const auto prefix = NagamochiHistory::Query(key, {}, {});
  const auto exact = FillBytes(nagamochi::kMaxRecordBytes - prefix.size() - 1);
  h.Clear();
  ASSERT_NE(h.Record(exact, key), 0);
  EXPECT_EQ(h.WithHistory("q"), prefix + exact + eos + "q");
  h.Clear();
  ASSERT_NE(h.Record(exact + "a", key), 0);
  EXPECT_EQ(h.WithHistory("q"), exact + "a" + eos + "q");
}

TEST(NagamochiHistoryTest, WholeWindowAndScopeBoundaries) {
  const std::string eos(1, '\0');
  NagamochiHistory h;
  const auto first = FillBytes(nagamochi::kMaxHistoryBytes / 2 - 1);
  const auto second = FillBytes(nagamochi::kMaxHistoryBytes - first.size() - 2);
  ASSERT_NE(h.Record(first), 0);
  const auto scope = h.ScopeForPrompt(h.WithHistory("q"));
  ASSERT_NE(scope, 0);
  ASSERT_NE(h.Record(second), 0);
  const auto window = first + eos + second + eos;
  ASSERT_EQ(window.size(), 384u);
  EXPECT_EQ(h.ScopeForPrompt(h.WithHistory("q")), scope);
  std::string q(nagamochi::kMaxInputBytes - window.size(), 'q');
  EXPECT_EQ(h.WithHistory(q), window + q);
  q += 'q';
  EXPECT_EQ(h.WithHistory(q), second + eos + q);
  ASSERT_NE(h.Record("末"), 0);
  EXPECT_EQ(h.WithHistory("q"), second + eos + "末" + eos + "q");
  EXPECT_NE(h.ScopeForPrompt(h.WithHistory("q")), scope);
}

TEST(NagamochiHistoryTest, ScopeFollowsSelectedRecordsOnly) {
  NagamochiHistory h;
  const auto query = NagamochiHistory::Query("かなえさん", {}, {});
  EXPECT_EQ(h.ScopeForPrompt(query), 0);
  ASSERT_NE(h.Record("前文"), 0);
  const auto first = h.ScopeForPrompt(h.WithHistory(query));
  ASSERT_NE(first, 0);
  const auto changed = h.WithHistory(NagamochiHistory::Query("あう", "また", "日"),
                                     {}, {}, {}, nullptr, "見本");
  EXPECT_EQ(h.ScopeForPrompt(changed), first);

  ASSERT_NE(h.Record("佳苗", "かなえ"), 0);
  ASSERT_NE(h.Record("後文"), 0);
  EXPECT_EQ(h.ScopeForPrompt(h.WithHistory(query)), first);
  const std::string verbs[] = {"かなえる"};
  const auto filtered =
      h.WithHistory(NagamochiHistory::Query("ゆめをかなえる", {}, {}),
                    "ゆめをかなえる", verbs);
  const auto second = h.ScopeForPrompt(filtered);
  ASSERT_NE(second, 0);
  EXPECT_NE(second, first);
  EXPECT_NE(h.ScopeForPrompt(h.WithHistory(query)), second);
}

TEST(NagamochiHistoryTest, IdenticalBytesDoNotReviveRetiredScopes) {
  NagamochiHistory h;
  NagamochiHistory other;
  ASSERT_NE(h.Record("前文"), 0);
  ASSERT_NE(other.Record("前文"), 0);
  const auto prompt = h.WithHistory("q");
  const auto first = h.ScopeForPrompt(prompt);
  ASSERT_NE(first, 0);
  EXPECT_NE(other.ScopeForPrompt(other.WithHistory("q")), first);

  // The appended record is undone before the next prompt is submitted.
  const auto id = h.Record("追加");
  ASSERT_NE(id, 0);
  h.Undo(id);
  ASSERT_EQ(h.WithHistory("q"), prompt);
  const auto after_undo = h.ScopeForPrompt(prompt);
  ASSERT_NE(after_undo, 0);
  EXPECT_NE(after_undo, first);
  EXPECT_EQ(h.ScopeForPrompt("q"), 0);
  const auto after_bypass = h.ScopeForPrompt(prompt);
  ASSERT_NE(after_bypass, 0);
  EXPECT_NE(after_bypass, after_undo);

  h.Clear();
  ASSERT_NE(h.Record("前文"), 0);
  EXPECT_NE(h.ScopeForPrompt(h.WithHistory("q")), after_bypass);
}

}  // namespace
}  // namespace mozc::session
