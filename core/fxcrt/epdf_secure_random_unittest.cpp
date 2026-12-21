// Copyright 2026 CloudPDF LTD
// SPDX-License-Identifier: Apache-2.0

#include "core/fxcrt/epdf_secure_random.h"

#include <stddef.h>

#include <algorithm>
#include <array>
#include <vector>

#include "core/fxcrt/compiler_specific.h"
#include "core/fxcrt/fx_random.h"
#include "core/fxcrt/span.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace {

bool IsAllZero(pdfium::span<const uint8_t> bytes) {
  return std::ranges::all_of(bytes, [](uint8_t byte) { return byte == 0; });
}

bool IsAll(pdfium::span<const uint8_t> bytes, uint8_t value) {
  return std::ranges::all_of(bytes,
                             [value](uint8_t byte) { return byte == value; });
}

constexpr uint8_t kSourceByte = 0x5a;

// Fills with kSourceByte and returns `kResult`.
template <int kResult>
int FillWithSourceByte(uint8_t* buffer, size_t length) {
  // SAFETY: the caller gives `length` writable bytes at `buffer`.
  std::ranges::fill(UNSAFE_BUFFERS(pdfium::span(buffer, length)), kSourceByte);
  return kResult;
}

// Sets an entropy source for one test.
class ScopedEntropySource {
 public:
  explicit ScopedEntropySource(FX_Random::EntropySource source) {
    FX_Random::SetEntropySource(source);
  }
  ~ScopedEntropySource() { FX_Random::SetEntropySource(nullptr); }
};

}  // namespace

TEST(EPDFSecureRandomTest, FillsTheBuffer) {
  std::array<uint8_t, 32> key = {};
  ASSERT_TRUE(EPDF_FillSecureRandom(key));
  EXPECT_FALSE(IsAllZero(key));
}

TEST(EPDFSecureRandomTest, TwoCallsDiffer) {
  std::array<uint8_t, 32> first = {};
  std::array<uint8_t, 32> second = {};
  ASSERT_TRUE(EPDF_FillSecureRandom(first));
  ASSERT_TRUE(EPDF_FillSecureRandom(second));
  EXPECT_NE(first, second);
}

// The sources take a limited number of bytes per call (crypto.getRandomValues:
// 64 KiB), so a large buffer is filled in chunks. No 32-byte window may stay
// zero: one that did would be a chunk the loop skipped.
TEST(EPDFSecureRandomTest, FillsALargeBufferToTheEnd) {
  std::vector<uint8_t> buffer(64 * 1024 + 32, 0);
  ASSERT_TRUE(EPDF_FillSecureRandom(buffer));
  const pdfium::span<const uint8_t> bytes(buffer);
  for (size_t offset = 0; offset < bytes.size(); offset += 32) {
    SCOPED_TRACE(offset);
    EXPECT_FALSE(IsAllZero(bytes.subspan(offset, 32u)));
  }
}

TEST(EPDFSecureRandomTest, AnEmptyBufferSucceeds) {
  EXPECT_TRUE(EPDF_FillSecureRandom(pdfium::span<uint8_t>()));
}

TEST(EPDFSecureRandomTest, TakesTheEmbeddersSource) {
  ScopedEntropySource source(&FillWithSourceByte<1>);
  std::array<uint8_t, 32> key = {};
  ASSERT_TRUE(EPDF_FillSecureRandom(key));
  EXPECT_TRUE(IsAll(key, kSourceByte));
}

// A source that fails leaves the bytes to the operating system, which writes
// over whatever the source wrote.
TEST(EPDFSecureRandomTest, FallsBackToTheSystemWhenTheSourceFails) {
  ScopedEntropySource source(&FillWithSourceByte<0>);
  std::array<uint8_t, 32> key = {};
  ASSERT_TRUE(EPDF_FillSecureRandom(key));
  EXPECT_FALSE(IsAll(key, kSourceByte));
  EXPECT_FALSE(IsAllZero(key));
}
