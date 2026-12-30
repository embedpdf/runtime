// Copyright 2026 CloudPDF LTD
// SPDX-License-Identifier: Apache-2.0

#include "fpdfsdk/epdf_object_helpers.h"

#include <stddef.h>
#include <stdint.h>

#include <array>
#include <map>
#include <string>

#include "core/fxcrt/bytestring.h"
#include "core/fxcrt/span.h"
#include "core/fxcrt/widestring.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace epdf {

namespace {

ByteString TextOf(const char* name) {
  return TextFromStateName(name);
}

}  // namespace

TEST(EPDFObjectHelpersTest, AStateNameInUtf8ReadsAsItself) {
  EXPECT_EQ("", TextOf(""));
  EXPECT_EQ("Yes", TextOf("Yes"));
  EXPECT_EQ("Ja, bitte (1/2)", TextOf("Ja, bitte (1/2)"));
  EXPECT_EQ("\xC3\xBC", TextOf("\xC3\xBC"));
  EXPECT_EQ("\xE3\x81\xAF\xE3\x81\x84", TextOf("\xE3\x81\xAF\xE3\x81\x84"));
  // The first and last code point of each length, and both sides of the
  // surrogates.
  for (const char* name :
       {"\xC2\x80", "\xDF\xBF", "\xE0\xA0\x80", "\xED\x9F\xBF", "\xEE\x80\x80",
        "\xEF\xBF\xBF", "\xF0\x90\x80\x80", "\xF4\x8F\xBF\xBF"}) {
    EXPECT_EQ(name, TextOf(name));
  }
}

TEST(EPDFObjectHelpersTest, AStateNameInAnotherEncodingReadsAsTheFileWritesIt) {
  EXPECT_EQ("#82#CD#82#A2", TextOf("\x82\xCD\x82\xA2"));
  EXPECT_EQ("ausgew#E4hlt", TextOf("ausgew\xE4hlt"));
  // One byte that isn't UTF-8 puts the whole name in another encoding.
  EXPECT_EQ("#C3#BC#E9", TextOf("\xC3\xBC\xE9"));
  // Overlong forms, a surrogate, past U+10FFFF, and sequences cut short.
  EXPECT_EQ("#C0#AF", TextOf("\xC0\xAF"));
  EXPECT_EQ("#E0#9F#BF", TextOf("\xE0\x9F\xBF"));
  EXPECT_EQ("#F0#8F#BF#BF", TextOf("\xF0\x8F\xBF\xBF"));
  EXPECT_EQ("#ED#A0#80", TextOf("\xED\xA0\x80"));
  EXPECT_EQ("#F4#90#80#80", TextOf("\xF4\x90\x80\x80"));
  EXPECT_EQ("#E3#81", TextOf("\xE3\x81"));
  EXPECT_EQ("#E3#81A", TextOf("\xE3\x81"
                              "A"));
}

TEST(EPDFObjectHelpersTest, AStateNamesOwnNumberSignIsToldApart) {
  EXPECT_EQ("#2341", TextOf("#41"));
  EXPECT_EQ("##2341", TextOf("##41"));
  EXPECT_EQ("#23e9", TextOf("#e9"));
  // No two hex digits follow: no byte is meant.
  EXPECT_EQ("C#", TextOf("C#"));
  EXPECT_EQ("#1", TextOf("#1"));
  EXPECT_EQ("#no", TextOf("#no"));
  EXPECT_EQ("a#00b", TextFromStateName(ByteString("a\0b", 3).AsStringView()));
}

TEST(EPDFObjectHelpersTest, ATextGivesTheStateNameItStandsFor) {
  EXPECT_EQ("\x82\xCD", StateNameFromText("#82#CD"));
  EXPECT_EQ("\x82\xCD", StateNameFromText("#82#cd"));
  EXPECT_EQ("#41", StateNameFromText("#2341"));
  EXPECT_EQ("C#", StateNameFromText("C#"));
  EXPECT_EQ("C#4", StateNameFromText("C#4"));
  EXPECT_EQ("\xE3\x81\xAF", StateNameFromText("\xE3\x81\xAF"));
  // Bytes that are no text pass through.
  EXPECT_EQ("\xE9", StateNameFromText("\xE9"));
}

// Every name of up to four of the bytes that take part in the rule: each reads
// as text of its own, in UTF-8, that gives back its bytes.
TEST(EPDFObjectHelpersTest, EveryStateNameComesBack) {
  static constexpr std::array<uint8_t, 14> kBytes = {
      0x00, '#',  '2',  '3',  'C',  'e',  'z',
      0x80, 0xA0, 0xAF, 0xC3, 0xE3, 0xED, 0xF0};
  std::map<ByteString, ByteString> names_by_text;
  size_t count = 0;
  for (size_t length = 0; length <= 4; ++length) {
    size_t total = 1;
    for (size_t i = 0; i < length; ++i) {
      total *= kBytes.size();
    }
    for (size_t n = 0; n < total; ++n) {
      ByteString name;
      size_t rest = n;
      for (size_t i = 0; i < length; ++i) {
        name += static_cast<char>(kBytes[rest % kBytes.size()]);
        rest /= kBytes.size();
      }
      const ByteString text = TextFromStateName(name.AsStringView());
      ASSERT_EQ(name, StateNameFromText(text.AsStringView())) << text;
      ASSERT_FALSE(text.Contains('\0')) << text;
      ASSERT_EQ(text, WideString::FromUTF8(text.AsStringView()).ToUTF8());
      ASSERT_TRUE(names_by_text.emplace(text, name).second) << text;
      ++count;
    }
  }
  EXPECT_EQ(41371u, count);
}

}  // namespace epdf
