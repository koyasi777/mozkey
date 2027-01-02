// Copyright 2026. Licensed under the same terms as Mozc.
#include "zenz_scorer/nagamochi_prompt.h"

#include <string>
#include <string_view>

#include "testing/gunit.h"

namespace mozc::zenz_scorer {
namespace {

std::string Json(std::string_view text) {
  return NagamochiPromptJson(text, [](std::string_view s) {
    return s == "\"" ? std::string("\\\"") : std::string(s);
  });
}

TEST(NagamochiPromptTest, PreservesOneQueryAndInsertsOnlyIntegerEos) {
  const std::string eos(1, '\0');
  EXPECT_EQ(Json("現在"), "\"現在\"");
  EXPECT_EQ(Json("確定" + eos + "訂正" + eos + "現在"),
            "[\"確定\",3,\"訂正\",3,\"現在\"]");
  EXPECT_EQ(Json("\"" + eos + "q"), "[\"\\\"\",3,\"q\"]");
}

TEST(NagamochiPromptTest, RejectsMissingAndOversizedRecords) {
  const std::string eos(1, '\0');
  EXPECT_TRUE(Json("").empty());
  EXPECT_TRUE(Json("x" + eos).empty());
  EXPECT_TRUE(Json(eos + "x").empty());
  EXPECT_TRUE(Json("x" + eos + eos + "y").empty());
  const std::string too_long(nagamochi::kMaxRecordBytes, 'a');
  EXPECT_TRUE(Json(too_long + eos + "q").empty());
  EXPECT_TRUE(Json(std::string(nagamochi::kMaxInputBytes + 1, 'a')).empty());
  std::string too_many;
  for (size_t i = 0; i <= nagamochi::kMaxRecords; ++i) too_many += "a" + eos;
  EXPECT_TRUE(Json(too_many + "q").empty());
}

TEST(NagamochiPromptTest, ReadsOnlyTheRootResultAndExactCounterPaths) {
  const auto response = ParseCompletion(R"({
    "extra":{"content":"nested","tokens_evaluated":9,"cache_n":8},
    "content":"日本\ud83d\ude00","stop":true,
    "timings":{"cache_n":2,"prompt_n":3},"tokens_evaluated":5,
    "more":[{"cache_n":90,"content":false},null,-3.5e+2]})");
  ASSERT_TRUE(response);
  EXPECT_EQ(response->content, "日本😀");
  EXPECT_EQ(response->tokens_evaluated, 5);
  EXPECT_EQ(response->cache_n, 2);
  EXPECT_EQ(response->prompt_n, 3);
}

TEST(NagamochiPromptTest, ValidatesUtf8BeforeCleaningOrSkipping) {
  for (const std::string suffix : {"\xc0\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80",
                                   "\xf0\x90", "\xff"}) {
    EXPECT_FALSE(ParseCompletion(std::string(R"({"content":"日\n)") +
                                 suffix + R"("})"));
    EXPECT_FALSE(ParseCompletion(std::string(R"({"content":"日","extra":")") +
                                 suffix + R"("})"));
  }
  EXPECT_TRUE(ParseCompletion(R"({"content":"🌸","extra":"𠮷"})"));
}

TEST(NagamochiPromptTest, RejectsAmbiguousOrBrokenResults) {
  for (const char* json : {
           R"({"metadata":{"content":"途中"}})",
           R"({"x":"content","y":"誤"})",
           R"({"content":"甲","content":"乙"})",
           R"({"content":"甲","\u0063ontent":"乙"})",
           R"({"content":"甲","stop_type":"eos","stop_type":"eos"})",
           R"({"content":"甲","stop":false})",
           R"({"content":"甲","error":{"code":500}})",
           R"({"content":"甲" "truncated":false})",
           R"({"content":"甲","bad":01})",
           R"({"content":"甲","bad":[2,]})",
           R"({"content":"甲","bad":[true}})",
           R"({"content":"甲","bad":1e-})",
           R"({"content":"甲","bad":"\q"})",
           R"({"content":"甲\ud800"})",
           R"({"content":"甲",})"}) {
    EXPECT_FALSE(ParseCompletion(json)) << json;
  }
}

TEST(NagamochiPromptTest, IgnoresCounterLookalikesAndRejectsDeepNesting) {
  const auto response = ParseCompletion(
      R"({"content":"甲","cache_n":12,"timings":{"prompt_n":2,"prompt_n":3}})");
  ASSERT_TRUE(response);
  EXPECT_LT(response->cache_n, 0);
  EXPECT_LT(response->prompt_n, 0);
  EXPECT_FALSE(ParseCompletion(std::string(R"({"content":"甲","x":)") +
                               std::string(64, '[') + "0" +
                               std::string(64, ']') + "}"));
}

TEST(NagamochiPromptTest, RejectsIncompleteCompletions) {
  EXPECT_FALSE(ParseCompletion(
      R"({"content":"途中","truncated":false,"stop_type":"limit"})"));
  EXPECT_FALSE(ParseCompletion(
      R"({"stopped_limit" : true, "content":"途中"})"));
  EXPECT_FALSE(ParseCompletion(
      R"({"content":"途中","truncated":true,"stop_type":"eos"})"));
  EXPECT_FALSE(ParseCompletion(
      R"({"content":"途中","truncated":"false"})"));
  EXPECT_FALSE(ParseCompletion(
      R"({"content":"途中","stop_type":"eos","stop_type":"limit"})"));
  EXPECT_FALSE(ParseCompletion(R"({"content":"途中")"));
}

TEST(NagamochiPromptTest, AcceptsCompleteResponsesWithOrWithoutMetadata) {
  EXPECT_TRUE(ParseCompletion(R"({"content":"確定"})"));
  EXPECT_TRUE(ParseCompletion(
      R"({"stop_type":"word","content":"確定","stopped_limit":false})"));
  EXPECT_TRUE(ParseCompletion(R"({
    "content":"引用 \"stop_type\":\"limit\" }",
    "generation_settings":{"truncated":true,"stop":["{","}"]},
    "stop_type": "eos", "truncated": false
  })"));
}

TEST(NagamochiPromptTest, PreparesHistoryWithFinalNumericEosAndNoQuery) {
  const std::string eos(1, '\0');
  const auto prepare = [](std::string_view text) {
    return NagamochiPromptJson(
        text, [](std::string_view s) { return std::string(s); }, true);
  };
  EXPECT_EQ(prepare("前" + eos + "次" + eos), R"(["前",3,"次",3])");
  EXPECT_TRUE(prepare("前" + eos + "現在").empty());
  EXPECT_TRUE(prepare("前" + eos + eos).empty());
  const std::string longest(nagamochi::kMaxRecordBytes - 1, 'x');
  EXPECT_FALSE(prepare(longest + eos).empty());
  EXPECT_TRUE(prepare(longest + "x" + eos).empty());
  std::string records;
  for (size_t i = 0; i < nagamochi::kMaxRecords; ++i) records += "x" + eos;
  EXPECT_FALSE(prepare(records).empty());
  EXPECT_TRUE(prepare(records + "x" + eos).empty());
  // Exercise both limits simultaneously in both kinds of requests.
  std::string full;
  for (int i = 0; i < 32; ++i) full += "abcdefghijk" + eos;
  ASSERT_EQ(full.size(), 384u);
  EXPECT_FALSE(prepare(full).empty());
  EXPECT_TRUE(prepare("a" + full).empty());
  EXPECT_FALSE(Json(full + "q").empty());
  EXPECT_TRUE(Json("a" + full + "q").empty());
}

TEST(NagamochiPromptTest, ReportsOnlyConfirmedHitsAndExtensions) {
  NagamochiSlot slot;
  const std::string history("abc\0", 4);
  const auto extended = history + history;
  const auto decoded = ParseCompletion(
      R"({"content":"確定","timings":{"cache_n":3}})");
  ASSERT_TRUE(decoded);
  const auto& ok = *decoded;
  NagamochiRequest first(&slot, 7001, 17, history + "a", false);
  EXPECT_FALSE(first.reuse());
  EXPECT_STREQ(first.Completed(ok), "ok_prepare");
  NagamochiRequest base(&slot, 7001, 17, history, true);
  EXPECT_STREQ(
      base.Prepared(
          R"({"truncated":false,"tokens_evaluated":3,"stop_type":"limit",)"
          R"("timings":{"cache_n":0,"prompt_n":3}})"),
      "prepared");
  NagamochiRequest same(&slot, 7001, 17, history + "b", false);
  EXPECT_TRUE(same.reuse());
  EXPECT_STREQ(same.Completed(ok), "ok_reuse");
  NagamochiRequest append(&slot, 7001, 17, extended + "c", false);
  EXPECT_TRUE(append.reuse());
  EXPECT_STREQ(append.Completed(ok), "ok_prepare");
  NagamochiRequest prime(&slot, 7001, 17, extended, true);
  EXPECT_STREQ(prime.Prepared(R"({"truncated":false,"tokens_evaluated":5,)"
                              R"("timings":{"cache_n":3,"prompt_n":2}})"),
               "prepared_delta");
  EXPECT_EQ(slot.tokens, 5);
  NagamochiRequest miss(&slot, 7001, 17, extended + "d", false);
  EXPECT_STREQ(miss.Completed(ok), "ok_prepare");
  EXPECT_EQ(slot.scope, 0);
}

TEST(NagamochiPromptTest, RejectsIncompleteOrInconsistentPreparations) {
  NagamochiSlot slot;
  const std::string h("abc\0", 4);
  for (auto json :
       {"{}", R"({"tokens_evaluated":3,"cache_n":0,"prompt_n":3})",
        R"({"truncated":true,"tokens_evaluated":3,"cache_n":0,"prompt_n":3})",
        R"({"truncated":false,"tokens_evaluated":3,"cache_n":2,"prompt_n":3})",
        R"({"truncated":false,"tokens_evaluated":3,"cache_n":-1,"prompt_n":4})",
        R"({"truncated":false,"tokens_evaluated":3,"cache_n":0})"}) {
    slot = {17, 4, 3, 7001};
    NagamochiRequest prime(&slot, 7001, 17, h, true);
    EXPECT_EQ(prime.Prepared(json), nullptr);
    EXPECT_EQ(slot.scope, 0);
  }
}

TEST(NagamochiPromptTest, InvalidateOnBoundaryOrAbortedRequest) {
  NagamochiSlot slot;
  const std::string h("abc\0", 4);
  auto eligible = [&](int port, uint64_t scope, const std::string& text) {
    slot = {17, 4, 3, 7001};
    NagamochiRequest request(&slot, port, scope, text, false);
    EXPECT_EQ(slot.scope, 0);
    return request.reuse();
  };
  EXPECT_FALSE(eligible(7002, 17, h + "q"));
  EXPECT_FALSE(eligible(7001, 18, h + "q"));
  EXPECT_FALSE(eligible(7001, 0, h + "q"));
  EXPECT_FALSE(eligible(7001, 17, "q"));
  EXPECT_FALSE(eligible(7001, 17, std::string("a\0q", 3)));
  EXPECT_TRUE(eligible(7001, 17, h + "q"));
  EXPECT_FALSE(NagamochiRequest(&slot, 7001, 17, h + "q", false).reuse());
}

}  // namespace
}  // namespace mozc::zenz_scorer
