// Copyright 2019 The PDFium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CORE_FXGE_CFX_FACE_H_
#define CORE_FXGE_CFX_FACE_H_

#include <stdint.h>

#include <array>
#include <limits>
#include <memory>
#include <optional>
#include <vector>

#include "build/build_config.h"
#include "core/fxcrt/bytestring.h"
#include "core/fxcrt/cfx_read_only_span_stream.h"
#include "core/fxcrt/fx_coordinates.h"
#include "core/fxcrt/observed_ptr.h"
#include "core/fxcrt/retain_ptr.h"
#include "core/fxcrt/span.h"
#include "core/fxge/cfx_codepointrange.h"  // EmbedPDF(fonts)
#include "core/fxge/cfx_glyphoutline.h"    // EmbedPDF(fonts)
#include "core/fxge/fx_font.h"
#include "core/fxge/fx_fontencoding.h"

#if defined(PDF_USE_SKIA)
#include "third_party/skia/include/core/SkRefCnt.h"  // nogncheck
#endif

#if defined(PDF_ENABLE_FREETYPE)
#include "core/fxge/freetype/fx_freetype.h"
#else
using FT_FaceRec = struct FT_FaceRec_;
#endif  // defined(PDF_ENABLE_FREETYPE)

class CFX_CTTGSUBTable;
class CFX_GlyphBitmap;
class CFX_Path;
class CFX_SubstFont;

#if defined(PDF_ENABLE_XFA)
class CFX_CTTNameTable;
#endif  // defined(PDF_ENABLE_XFA)

#if defined(PDF_USE_SKIA)
class SkTypeface;
#endif

struct SkrifaFontHolder;

namespace fxge {
enum class FontEncoding : uint32_t;
}  // namespace fxge

class CFX_Face final : public Retainable, public Observable {
 public:
  static constexpr uint32_t kInvalidGlyphIndex =
      std::numeric_limits<uint32_t>::max();

  using CharMap = void*;

  // Note that this corresponds to the cmap header in fonts, and not the cmap
  // data in PDFs.
  struct CharMapIdPair {
    friend constexpr bool operator==(const CharMapIdPair&,
                                     const CharMapIdPair&) = default;

    uint16_t platform_id;
    uint16_t encoding_id;
  };

  // Aliases for some commonly used cmaps.
  static constexpr CharMapIdPair kMacRomanCharMapIdPair{
      .platform_id = kPlatformMac,
      .encoding_id = kMacEncodingRoman};
  static constexpr CharMapIdPair kWindowsSymbolCharMapIdPair{
      .platform_id = kPlatformWindows,
      .encoding_id = kWindowsEncodingSymbol};
  static constexpr CharMapIdPair kWindowsUnicodeCharMapIdPair{
      .platform_id = kPlatformWindows,
      .encoding_id = kWindowsEncodingUnicode};

  static RetainPtr<CFX_Face> New(RetainPtr<Retainable> cache_entry,
                                 RetainPtr<CFX_ReadOnlySpanStream> font_stream,
                                 uint32_t face_index);
  static wchar_t UnicodeFromAdobeName(const char* name);
  static ByteString AdobeNameFromUnicode(wchar_t unicode);
#if defined(PDF_ENABLE_FONTATIONS) && defined(PDF_ENABLE_FREETYPE)
  static bool CloseContoursForTesting(pdfium::span<const FT_Vector> points,
                                      std::vector<uint16_t>& contours);
#endif  // defined(PDF_ENABLE_FONTATIONS) && defined(PDF_ENABLE_FREETYPE)

  bool HasGlyphNames() const;
  bool IsTtOt() const;
  ByteString GetFontFormat();
  bool IsFixedWidth() const;
  bool IsItalic() const;
  bool IsBold() const;
  // EmbedPDF(fonts): the OS/2 fsType embedding-permission bits (0 when the
  // font has no OS/2 table, i.e. installable).
  uint16_t GetFsTypeFlags() const;
  // EmbedPDF(fonts): glyph identities of CFF programs (ISO 32000-2 9.7.4.2). A
  // CFF whose Top DICT uses CIDFont operators selects glyphs by CID through
  // its charset; FreeType exposes GIDs for sfnt-wrapped ("OTTO") faces, so the
  // mapping is needed to write and read such fonts.
  bool IsCidKeyed() const;
  std::optional<uint32_t> GetCidFromGlyphIndex(uint32_t glyph_index) const;

  ByteString GetFamilyName() const;
  ByteString GetStyleName() const;

  FX_RECT GetBBox() const;
  uint16_t GetUnitsPerEm() const;
  int EmAdjust(int value) const;
  int16_t GetAscender() const;
  int16_t GetDescender() const;

  pdfium::span<const uint8_t> GetData() const;

  std::unique_ptr<CFX_CTTGSUBTable> ParseGSUBTable();

  int GetGlyphCount() const;
  FX_RECT GetGlyphBBox(uint32_t glyph_index) const;
  std::optional<FX_RECT> GetFontGlyphBBox(uint32_t glyph_index);
  std::unique_ptr<CFX_GlyphBitmap> RenderGlyph(uint32_t glyph_index,
                                               bool is_cid_font,
                                               bool is_vertical,
                                               const CFX_Matrix& matrix,
                                               int dest_width,
                                               FontAntiAliasingMode anti_alias,
                                               const CFX_SubstFont* subst_font);
  std::unique_ptr<CFX_Path> LoadGlyphPath(uint32_t glyph_index,
                                          int dest_width,
                                          bool is_vertical,
                                          const CFX_SubstFont* subst_font);
  // EmbedPDF(fonts): |glyph_index| in font units, unscaled and unhinted, so
  // another program can carry it exactly (cfx_glyphoutline.cpp). nullopt
  // when the glyph doesn't load or isn't an outline.
  std::optional<CFX_GlyphOutline> LoadUnscaledGlyphOutline(
      uint32_t glyph_index);
  int GetGlyphTTWidth(uint32_t glyph_index) const;
  int GetGlyphWidth(uint32_t glyph_index,
                    int dest_width,
                    int weight,
                    const CFX_SubstFont* subst_font);
  // EmbedPDF(substitute-font-bounds): the bounds of `glyph_index`, in
  // thousandths of an em, as drawing it for `subst_font` with `dest_width`
  // draws it: a built-in generic font takes the design that gives the glyph
  // that width and the substitute's weight. Leaves the face's design as it
  // was.
  std::optional<FX_RECT> GetDrawnGlyphBBox(uint32_t glyph_index,
                                           int dest_width,
                                           const CFX_SubstFont* subst_font);
  ByteString GetGlyphName(uint32_t glyph_index);

  uint32_t GetCharIndex(uint32_t code);
  uint32_t GetNameIndex(const char* name);

  FX_RECT GetCharBBox(uint32_t code, uint32_t glyph_index);

  std::vector<CharCodeAndIndex> GetCharCodesAndIndices(char32_t max_char);
  // EmbedPDF(fonts): the code points up to |max_char| the current charmap
  // maps to a glyph, as ranges (cfx_codepointrange.cpp).
  std::vector<CFX_CodePointRange> GetMappedCodePointRanges(char32_t max_char);

  CharMap GetCurrentCharMap() const;
  std::optional<fxge::FontEncoding> GetCurrentCharMapEncoding() const;
  CharMapIdPair GetCharMapIdPairByIndex(size_t index) const;
  uint16_t GetCharMapPlatformIdByIndex(size_t index) const;
  fxge::FontEncoding GetCharMapEncodingByIndex(size_t index) const;
  size_t GetCharMapCount() const;
  int LoadGlyph(uint32_t glyph_index, bool scale);
  ByteString GetPostscriptName();
  void SetCharMap(CharMap map);
  void SetCharMapByIndex(size_t index);
  bool SelectCharMap(fxge::FontEncoding encoding);

#if defined(PDF_ENABLE_XFA) || BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_LINUX)
  // Returns enum FontStyle values.
  uint32_t GetFontStyle();

  std::optional<std::array<uint32_t, 2>> GetOs2CodePageRange();
#endif

#if defined(PDF_ENABLE_XFA)
  bool IsScalable() const;
  int GetNumFaces() const;
  std::unique_ptr<CFX_CTTNameTable> ParseNameTable();
  std::optional<std::array<uint32_t, 4>> GetOs2UnicodeRange();
#endif

#if BUILDFLAG(IS_WIN)
  bool CanEmbed();
#endif

#if defined(PDF_USE_SKIA)
  SkTypeface* GetOrCreateSkTypeface();
#endif

 private:
  CFX_Face(RetainPtr<Retainable> cache_entry,
           RetainPtr<CFX_ReadOnlySpanStream> font_stream,
           FT_FaceRec* rec,
           SkrifaFontHolder* skrifa_font);

  ~CFX_Face() override;

#if defined(PDF_ENABLE_FREETYPE)
  FT_FaceRec* GetRec() { return rec_.get(); }
  const FT_FaceRec* GetRec() const { return rec_.get(); }
#endif

  uint16_t GetCharMapEncodingIdByIndex(size_t index) const;
  CFX_Size GetPixelSize() const;

  bool IsTricky() const;
#if defined(PDF_ENABLE_FREETYPE)
  void AdjustVariationParams(uint32_t glyph_index, int dest_width, int weight);
#endif
#if defined(PDF_ENABLE_FONTATIONS)
  void AdjustSubstFontTransform(const CFX_SubstFont* subst_font,
                                int dest_width,
                                float advance_width,
                                bool is_cid_font,
                                bool is_vertical,
                                CFX_Matrix* matrix) const;
#endif
#if defined(PDF_ENABLE_FREETYPE)
  pdfium::span<const FT_CharMap> GetCharMaps() const;
#endif

  // Returns the size of the data, or 0 on failure. Only write into `buffer` if
  // it is large enough to hold the data.
  size_t GetSfntTable(uint32_t table, pdfium::span<uint8_t> buffer);

#if defined(PDF_ENABLE_XFA) || BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_LINUX)
  std::optional<std::array<uint8_t, 2>> GetOs2Panose();
#endif

#if defined(PDF_ENABLE_FONTATIONS)
  bool IsPostScriptFont() const;
#endif

  // `cache_entry_` must outlive `font_stream_`. Faces managed by a cache
  // and sharing the same `font_stream_` keep the cache entry that indexes
  // that stream alive via this member while there is at least one face
  // using it. This may be nullptr for faces not managed by a cache.
  RetainPtr<Retainable> cache_entry_;

  // `font_stream_` must outlive `rec_` and `skia_typeface_`. Faces keep
  // the actual data backing the `rec_` and `skia_typeface_` alive via
  // this member while the `rec_` and `skia_typeface_` is still using it.
  RetainPtr<CFX_ReadOnlySpanStream> font_stream_;

#if defined(PDF_ENABLE_FREETYPE)
  ScopedFXFTFaceRec const rec_;
#endif
#if defined(PDF_USE_SKIA)
  sk_sp<SkTypeface> skia_typeface_;
#endif  // defined(PDF_USE_SKIA)
#if defined(PDF_ENABLE_FONTATIONS)
  std::unique_ptr<SkrifaFontHolder> const skrifa_font_;
  std::optional<size_t> selected_charmap_index_;
#endif  // defined(PDF_ENABLE_FONTATIONS)
  fxge::FontEncoding selected_encoding_ = fxge::FontEncoding::kNone;
};

#endif  // CORE_FXGE_CFX_FACE_H_
