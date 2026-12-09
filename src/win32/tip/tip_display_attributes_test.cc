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

#include "win32/tip/tip_display_attributes.h"

#include <guiddef.h>
#include <msctf.h>
#include <wil/resource.h>

#include <initializer_list>
#include <string_view>

#include "config/config_handler.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace win32 {
namespace tsf {

namespace {

class TestableTipDisplayAttribute : public TipDisplayAttribute {
 public:
  TestableTipDisplayAttribute(const GUID& guid,
                              const TF_DISPLAYATTRIBUTE& attribute,
                              const std::wstring_view description)
      : TipDisplayAttribute(guid, attribute, description) {}
};

constexpr TF_DISPLAYATTRIBUTE kTestAttribute = {
    {TF_CT_NONE, {}},  // text color
    {TF_CT_NONE, {}},  // background color
    TF_LS_DOT,         // underline style
    FALSE,             // underline boldness
    {TF_CT_NONE, {}},  // underline color
    TF_ATTR_INPUT      // attribute info
};

constexpr TF_DISPLAYATTRIBUTE kTestUserAttribute = {
    {TF_CT_NONE, {}},         // text color
    {TF_CT_NONE, {}},         // background color
    TF_LS_SOLID,              // underline style
    TRUE,                     // underline boldness
    {TF_CT_NONE, {}},         // underline color
    TF_ATTR_TARGET_CONVERTED  // attribute info
};

// {4D20DBEC-C60E-4DAC-B456-9222521E5036}
constexpr GUID kTestGuid = {0x4d20dbec,
                            0xc60e,
                            0x4dac,
                            {0xb4, 0x56, 0x92, 0x22, 0x52, 0x1e, 0x50, 0x36}};

constexpr std::wstring_view kTestDescription = L"This is test description!";

MATCHER_P(IsSameColor, color, "") {
  return arg.cr == color.cr && arg.nIndex == color.nIndex &&
         arg.type == color.type;
}

class TipDisplayAttributesConfigTest
    : public testing::TestWithTempUserProfile {};

TEST_F(TipDisplayAttributesConfigTest, ConvertedClauseIdentityAndThinUnderline) {
  for (bool whole : {false, true}) {
    TipDisplayAttributeClause first(whole, false);
    TipDisplayAttributeClause second(whole, true);
    GUID first_guid, second_guid;
    ASSERT_EQ(first.GetGUID(&first_guid), S_OK);
    ASSERT_EQ(second.GetGUID(&second_guid), S_OK);
    EXPECT_FALSE(::IsEqualGUID(first_guid, second_guid));
    TF_DISPLAYATTRIBUTE a, b;
    ASSERT_EQ(first.GetAttributeInfo(&a), S_OK);
    ASSERT_EQ(second.GetAttributeInfo(&b), S_OK);
    EXPECT_EQ(a.bAttr, TF_ATTR_CONVERTED);
    EXPECT_EQ(b.bAttr, TF_ATTR_CONVERTED);
    EXPECT_EQ(a.lsStyle, TF_LS_SOLID);
    EXPECT_EQ(b.lsStyle, TF_LS_SOLID);
    EXPECT_FALSE(a.fBoldLine);
    EXPECT_FALSE(b.fBoldLine);
    EXPECT_THAT(b.crText, IsSameColor(a.crText));
    EXPECT_THAT(b.crBk, IsSameColor(a.crBk));
    EXPECT_THAT(b.crLine, IsSameColor(a.crLine));
  }
}

TEST_F(TipDisplayAttributesConfigTest, FocusedConversionRemainsBold) {
  TipDisplayAttributeConverted attribute;
  TF_DISPLAYATTRIBUTE info = {};
  ASSERT_EQ(attribute.GetAttributeInfo(&info), S_OK);
  EXPECT_EQ(info.lsStyle, TF_LS_SOLID);
  EXPECT_TRUE(info.fBoldLine);
  EXPECT_EQ(info.bAttr, TF_ATTR_TARGET_CONVERTED);
}

TEST(TipDisplayAttributesTest, BasicTest) {
  TestableTipDisplayAttribute attribute(kTestGuid, kTestAttribute,
                                        kTestDescription);

  wil::unique_bstr desc;
  EXPECT_EQ(attribute.GetDescription(desc.put()), S_OK);
  EXPECT_EQ(desc.get(), kTestDescription);

  GUID guid;
  EXPECT_EQ(attribute.GetGUID(&guid), S_OK);
  EXPECT_NE(::IsEqualGUID(kTestGuid, guid), FALSE);

  TF_DISPLAYATTRIBUTE info;
  EXPECT_EQ(attribute.GetAttributeInfo(&info), S_OK);
  EXPECT_EQ(info.bAttr, kTestAttribute.bAttr);
  EXPECT_THAT(info.crBk, IsSameColor(kTestAttribute.crBk));
  EXPECT_THAT(info.crLine, IsSameColor(kTestAttribute.crLine));
  EXPECT_THAT(info.crText, IsSameColor(kTestAttribute.crText));
  EXPECT_EQ(info.fBoldLine, kTestAttribute.fBoldLine);
  EXPECT_EQ(info.lsStyle, kTestAttribute.lsStyle);
}

TEST(TipDisplayAttributesTest,
     PendingRomanUsesSystemGrayDottedUnderlineWithoutTextColors) {
  TipDisplayAttributePendingRoman attribute;

  TF_DISPLAYATTRIBUTE info;
  ASSERT_EQ(attribute.GetAttributeInfo(&info), S_OK);
  EXPECT_EQ(info.crText.type, TF_CT_NONE);
  EXPECT_EQ(info.crBk.type, TF_CT_NONE);
  EXPECT_EQ(info.crLine.type, TF_CT_SYSCOLOR);
  EXPECT_EQ(info.crLine.nIndex, COLOR_GRAYTEXT);
  EXPECT_EQ(info.lsStyle, TF_LS_DOT);
  EXPECT_FALSE(info.fBoldLine);
  EXPECT_EQ(info.bAttr, TF_ATTR_INPUT);
}

TEST_F(TipDisplayAttributesConfigTest,
       ZenzLiveCorrectionUsesCustomColorsAndPerChannelTargetFallback) {
  ClearGeckoDisplayCompatibilityBackground();

  config::Config config = config::ConfigHandler::GetCopiedConfig();

  config.set_use_custom_preedit_target_text_color(true);
  config.set_preedit_target_text_color(0x010203);
  config.set_use_custom_preedit_target_background_color(true);
  config.set_preedit_target_background_color(0x040506);
  config.set_use_custom_preedit_target_underline_color(true);
  config.set_preedit_target_underline_color(0x070809);

  config.set_use_custom_zenz_live_correction_text_color(true);
  config.set_zenz_live_correction_text_color(0x112233);
  config.set_use_custom_zenz_live_correction_background_color(false);
  config.set_use_custom_zenz_live_correction_underline_color(false);

  config::ConfigHandler::SetConfig(config);

  TipDisplayAttributeZenzLiveCorrection attribute;
  TF_DISPLAYATTRIBUTE info = {};
  ASSERT_EQ(attribute.GetAttributeInfo(&info), S_OK);

  EXPECT_EQ(info.crText.type, TF_CT_COLORREF);
  EXPECT_EQ(info.crText.cr, RGB(0x11, 0x22, 0x33));
  EXPECT_EQ(info.crBk.type, TF_CT_COLORREF);
  EXPECT_EQ(info.crBk.cr, RGB(0x04, 0x05, 0x06));
  EXPECT_EQ(info.crLine.type, TF_CT_COLORREF);
  EXPECT_EQ(info.crLine.cr, RGB(0x07, 0x08, 0x09));
  EXPECT_EQ(info.lsStyle, TF_LS_SOLID);
  EXPECT_TRUE(info.fBoldLine);
  EXPECT_EQ(info.bAttr, TF_ATTR_TARGET_CONVERTED);

  config.set_use_custom_zenz_live_correction_background_color(true);
  config.set_zenz_live_correction_background_color(0x445566);
  config.set_use_custom_zenz_live_correction_underline_color(true);
  config.set_zenz_live_correction_underline_color(0x778899);
  config::ConfigHandler::SetConfig(config);

  ASSERT_EQ(attribute.GetAttributeInfo(&info), S_OK);
  EXPECT_EQ(info.crText.type, TF_CT_COLORREF);
  EXPECT_EQ(info.crText.cr, RGB(0x11, 0x22, 0x33));
  EXPECT_EQ(info.crBk.type, TF_CT_COLORREF);
  EXPECT_EQ(info.crBk.cr, RGB(0x44, 0x55, 0x66));
  EXPECT_EQ(info.crLine.type, TF_CT_COLORREF);
  EXPECT_EQ(info.crLine.cr, RGB(0x77, 0x88, 0x99));

  config.set_use_custom_preedit_target_text_color(false);
  config.set_use_custom_preedit_target_background_color(false);
  config.set_use_custom_preedit_target_underline_color(false);
  config.set_use_custom_zenz_live_correction_text_color(false);
  config.set_use_custom_zenz_live_correction_background_color(false);
  config.set_use_custom_zenz_live_correction_underline_color(false);
  config::ConfigHandler::SetConfig(config);

  ASSERT_EQ(attribute.GetAttributeInfo(&info), S_OK);
  EXPECT_EQ(info.crText.type, TF_CT_NONE);
  EXPECT_EQ(info.crBk.type, TF_CT_NONE);
  EXPECT_EQ(info.crLine.type, TF_CT_NONE);
  EXPECT_EQ(info.lsStyle, TF_LS_SOLID);
  EXPECT_TRUE(info.fBoldLine);
  EXPECT_EQ(info.bAttr, TF_ATTR_TARGET_CONVERTED);

  ClearGeckoDisplayCompatibilityBackground();
}

TEST(TipDisplayAttributesTest, SetAttributeInfo) {
  TestableTipDisplayAttribute attribute(kTestGuid, kTestAttribute,
                                        kTestDescription);

  EXPECT_EQ(attribute.SetAttributeInfo(&kTestUserAttribute), S_OK);

  TF_DISPLAYATTRIBUTE info;
  EXPECT_EQ(attribute.GetAttributeInfo(&info), S_OK);
  EXPECT_EQ(info.bAttr, kTestUserAttribute.bAttr);
  EXPECT_THAT(info.crBk, IsSameColor(kTestUserAttribute.crBk));
  EXPECT_THAT(info.crLine, IsSameColor(kTestUserAttribute.crLine));
  EXPECT_THAT(info.crText, IsSameColor(kTestUserAttribute.crText));
  EXPECT_EQ(info.fBoldLine, kTestUserAttribute.fBoldLine);
  EXPECT_EQ(info.lsStyle, kTestUserAttribute.lsStyle);

  EXPECT_EQ(attribute.Reset(), S_OK);
  EXPECT_EQ(attribute.GetAttributeInfo(&info), S_OK);
  EXPECT_EQ(info.bAttr, kTestAttribute.bAttr);
  EXPECT_THAT(info.crBk, IsSameColor(kTestAttribute.crBk));
  EXPECT_THAT(info.crLine, IsSameColor(kTestAttribute.crLine));
  EXPECT_THAT(info.crText, IsSameColor(kTestAttribute.crText));
  EXPECT_EQ(info.fBoldLine, kTestAttribute.fBoldLine);
  EXPECT_EQ(info.lsStyle, kTestAttribute.lsStyle);
}


TEST(TipDisplayAttributesTest, PendingRomanSystemGrayHasDottedUnderline) {
  SetPendingRomanDisplayAttributeSystemGray();

  TipDisplayAttributePendingRoman attribute;
  TF_DISPLAYATTRIBUTE info = {};
  EXPECT_EQ(attribute.GetAttributeInfo(&info), S_OK);
  EXPECT_EQ(info.crText.type, TF_CT_SYSCOLOR);
  EXPECT_EQ(info.crText.nIndex, COLOR_GRAYTEXT);
  EXPECT_EQ(info.crBk.type, TF_CT_NONE);
  EXPECT_EQ(info.lsStyle, TF_LS_DOT);
  EXPECT_EQ(info.fBoldLine, FALSE);
  EXPECT_EQ(info.crLine.type, TF_CT_SYSCOLOR);
  EXPECT_EQ(info.crLine.nIndex, COLOR_GRAYTEXT);
  EXPECT_EQ(info.bAttr, TF_ATTR_INPUT);

  SetPendingRomanDisplayAttributeCompatibilityFallback();
}

TEST(TipDisplayAttributesTest, PendingRomanSampledColorsHaveDottedUnderline) {
  constexpr COLORREF kText = RGB(0x91, 0x92, 0x93);
  constexpr COLORREF kBackground = RGB(0x21, 0x22, 0x23);
  SetPendingRomanDisplayAttributeSampledColors(
      kText, kBackground, true);

  TipDisplayAttributePendingRoman attribute;
  TF_DISPLAYATTRIBUTE info = {};
  EXPECT_EQ(attribute.GetAttributeInfo(&info), S_OK);
  EXPECT_EQ(info.crText.type, TF_CT_COLORREF);
  EXPECT_EQ(info.crText.cr, kText);
  EXPECT_EQ(info.crBk.type, TF_CT_COLORREF);
  EXPECT_EQ(info.crBk.cr, kBackground);
  EXPECT_EQ(info.lsStyle, TF_LS_DOT);
  EXPECT_EQ(info.fBoldLine, FALSE);
  EXPECT_EQ(info.crLine.type, TF_CT_SYSCOLOR);
  EXPECT_EQ(info.crLine.nIndex, COLOR_GRAYTEXT);
  EXPECT_EQ(info.bAttr, TF_ATTR_INPUT);

  SetPendingRomanDisplayAttributeCompatibilityFallback();
}


TEST(TipDisplayAttributesTest,
     PendingRomanSampledColorCanPreserveForegroundOnlyBehavior) {
  constexpr COLORREF kText = RGB(0x91, 0x92, 0x93);
  constexpr COLORREF kBackground = RGB(0x21, 0x22, 0x23);
  SetPendingRomanDisplayAttributeSampledColors(
      kText, kBackground, false);

  TipDisplayAttributePendingRoman attribute;
  TF_DISPLAYATTRIBUTE info = {};
  EXPECT_EQ(attribute.GetAttributeInfo(&info), S_OK);
  EXPECT_EQ(info.crText.type, TF_CT_COLORREF);
  EXPECT_EQ(info.crText.cr, kText);
  EXPECT_EQ(info.crBk.type, TF_CT_NONE);
  EXPECT_EQ(info.lsStyle, TF_LS_DOT);
  EXPECT_EQ(info.crLine.type, TF_CT_SYSCOLOR);
  EXPECT_EQ(info.crLine.nIndex, COLOR_GRAYTEXT);

  SetPendingRomanDisplayAttributeCompatibilityFallback();
}

TEST(TipDisplayAttributesTest,
     GeckoCompatibilityBackgroundIsAddedOnlyWhenRequested) {
  constexpr COLORREF kText = RGB(0x11, 0x22, 0x33);
  constexpr COLORREF kBackground = RGB(0x44, 0x55, 0x66);

  TF_DISPLAYATTRIBUTE foreground_only = {};
  foreground_only.crText.type = TF_CT_COLORREF;
  foreground_only.crText.cr = kText;
  foreground_only.crBk.type = TF_CT_NONE;

  SetGeckoDisplayCompatibilityBackground(kBackground, false);
  ApplyGeckoDisplayCompatibilityBackground(&foreground_only);
  EXPECT_EQ(foreground_only.crBk.type, TF_CT_NONE);

  SetGeckoDisplayCompatibilityBackground(kBackground, true);
  ApplyGeckoDisplayCompatibilityBackground(&foreground_only);
  EXPECT_EQ(foreground_only.crBk.type, TF_CT_COLORREF);
  EXPECT_EQ(foreground_only.crBk.cr, kBackground);

  TF_DISPLAYATTRIBUTE already_has_background = {};
  already_has_background.crText.type = TF_CT_COLORREF;
  already_has_background.crText.cr = kText;
  already_has_background.crBk.type = TF_CT_COLORREF;
  already_has_background.crBk.cr = RGB(0xaa, 0xbb, 0xcc);
  ApplyGeckoDisplayCompatibilityBackground(&already_has_background);
  EXPECT_EQ(already_has_background.crBk.cr, RGB(0xaa, 0xbb, 0xcc));

  TF_DISPLAYATTRIBUTE no_foreground = {};
  no_foreground.crText.type = TF_CT_NONE;
  no_foreground.crBk.type = TF_CT_NONE;
  ApplyGeckoDisplayCompatibilityBackground(&no_foreground);
  EXPECT_EQ(no_foreground.crBk.type, TF_CT_NONE);

  ClearGeckoDisplayCompatibilityBackground();
}

}  // namespace
}  // namespace tsf
}  // namespace win32
}  // namespace mozc
