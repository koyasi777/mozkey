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
  EXPECT_TRUE(Json(std::string(288, 'a') + eos + "q").empty());
  EXPECT_TRUE(Json(std::string(881, 'a')).empty());
  std::string too_many;
  for (int i = 0; i < 9; ++i) too_many += "a" + eos;
  EXPECT_TRUE(Json(too_many + "q").empty());
}

TEST(NagamochiPromptTest, RejectsIncompleteCompletions) {
  EXPECT_FALSE(NagamochiCompletionIsComplete(
      R"({"content":"途中","truncated":false,"stop_type":"limit"})"));
  EXPECT_FALSE(NagamochiCompletionIsComplete(
      R"({"stopped_limit" : true, "content":"途中"})"));
  EXPECT_FALSE(NagamochiCompletionIsComplete(
      R"({"content":"途中","truncated":true,"stop_type":"eos"})"));
  EXPECT_FALSE(NagamochiCompletionIsComplete(
      R"({"content":"途中","truncated":"false"})"));
  EXPECT_FALSE(NagamochiCompletionIsComplete(
      R"({"content":"途中","stop_type":"eos","stop_type":"limit"})"));
  EXPECT_FALSE(NagamochiCompletionIsComplete(R"({"content":"途中")"));
}

TEST(NagamochiPromptTest, AcceptsCompleteResponsesWithOrWithoutMetadata) {
  EXPECT_TRUE(NagamochiCompletionIsComplete(R"({"content":"確定"})"));
  EXPECT_TRUE(NagamochiCompletionIsComplete(
      R"({"stop_type":"word","content":"確定","stopped_limit":false})"));
  EXPECT_TRUE(NagamochiCompletionIsComplete(R"({
    "content":"引用 \"stop_type\":\"limit\" }",
    "generation_settings":{"truncated":true,"stop":["{","}"]},
    "stop_type": "eos", "truncated": false
  })"));
}
}  // namespace
}  // namespace mozc::zenz_scorer
