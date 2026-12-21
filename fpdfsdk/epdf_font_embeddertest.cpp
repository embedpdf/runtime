// Copyright 2026 CloudPDF LTD
// SPDX-License-Identifier: Apache-2.0

#include "public/epdf_font.h"

#include <stdint.h>

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "core/fdrm/fx_crypt_sha.h"
#include "core/fpdfapi/font/cpdf_font.h"
#include "core/fpdfapi/page/cpdf_annotcontext.h"
#include "core/fpdfapi/page/cpdf_docpagedata.h"
#include "core/fpdfapi/parser/cpdf_array.h"
#include "core/fpdfapi/parser/cpdf_dictionary.h"
#include "core/fpdfapi/parser/cpdf_document.h"
#include "core/fpdfapi/parser/cpdf_name.h"
#include "core/fpdfapi/parser/cpdf_number.h"
#include "core/fpdfapi/parser/cpdf_reference.h"
#include "core/fpdfapi/parser/cpdf_stream.h"
#include "core/fpdfapi/parser/cpdf_stream_acc.h"
#include "core/fpdfdoc/cpdf_documentfonts.h"
#include "core/fxcrt/bytestring.h"
#include "core/fxcrt/widestring.h"
#include "core/fxge/cfx_face.h"
#include "core/fxge/cfx_font.h"
#include "core/fxge/cfx_glyphoutline.h"
#include "core/fxge/cfx_sfnt.h"
#include "core/fxge/fx_fontencoding.h"
#include "fpdfsdk/cpdfsdk_helpers.h"
#include "fpdfsdk/epdf_edit_test_util.h"
#include "public/cpp/fpdf_scopers.h"
#include "public/epdf_annot.h"
#include "public/epdf_form.h"
#include "public/epdf_layer.h"
#include "public/fpdf_annot.h"
#include "public/fpdf_edit.h"
#include "testing/embedder_test.h"
#include "testing/embedpdf_form_writes.h"
#include "testing/embedpdf_layer_fixture.h"
#include "testing/embedpdf_layer_mode.h"
#include "testing/fx_string_testhelpers.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "testing/utils/file_util.h"
#include "testing/utils/path_service.h"

namespace {

class ScopedRegisteredFonts {
 public:
  ScopedRegisteredFonts() { EPDFFont_ClearRegisteredFonts(); }
  ~ScopedRegisteredFonts() { EPDFFont_ClearRegisteredFonts(); }
};

std::vector<uint8_t> LoadThirdPartyFont(const char* path) {
  std::string font_path = PathService::GetThirdPartyFilePath(path);
  if (font_path.empty()) {
    ADD_FAILURE() << "Failed to find " << path;
    return {};
  }
  return GetFileContents(font_path.c_str());
}

std::vector<uint8_t> LoadRoboto() {
  return LoadThirdPartyFont("harfbuzz/src/perf/fonts/Roboto-Regular.ttf");
}

// |font| with every table one byte further on, as a font whose tables were
// written back to back is: FreeType reads it, a browser refuses it.
std::vector<uint8_t> WithTablesOffByOne(const std::vector<uint8_t>& font) {
  const size_t count = (size_t{font[4]} << 8) | font[5];
  const size_t tables_start = 12 + count * 16;
  std::vector<uint8_t> moved(font.begin(), font.begin() + tables_start);
  for (size_t i = 0; i < count; ++i) {
    const size_t offset_at = 12 + i * 16 + 8;
    uint32_t offset = 0;
    for (size_t j = 0; j < 4; ++j) {
      offset = (offset << 8) | moved[offset_at + j];
    }
    ++offset;
    for (size_t j = 0; j < 4; ++j) {
      moved[offset_at + j] = static_cast<uint8_t>(offset >> (24 - 8 * j));
    }
  }
  moved.push_back(0);
  moved.insert(moved.end(), font.begin() + tables_start, font.end());
  return moved;
}

// The tables of an sfnt by tag, as written.
std::map<std::string, std::vector<uint8_t>> TablesOf(
    const std::vector<uint8_t>& font) {
  auto u32 = [&](size_t at) {
    return (uint32_t{font[at]} << 24) | (uint32_t{font[at + 1]} << 16) |
           (uint32_t{font[at + 2]} << 8) | font[at + 3];
  };
  std::map<std::string, std::vector<uint8_t>> tables;
  const size_t count = (size_t{font[4]} << 8) | font[5];
  for (size_t i = 0; i < count; ++i) {
    const size_t record = 12 + i * 16;
    const std::string tag(font.begin() + record, font.begin() + record + 4);
    const uint32_t offset = u32(record + 8);
    const uint32_t length = u32(record + 12);
    std::vector<uint8_t> table(font.begin() + offset,
                               font.begin() + offset + length);
    // checkSumAdjustment covers the whole font: it moves with the layout.
    if (tag == "head") {
      std::fill(table.begin() + 8, table.begin() + 12, 0);
    }
    tables[tag] = std::move(table);
  }
  return tables;
}

std::vector<uint8_t> LoadDroidSansFallback() {
  std::string font_path =
      PathService::GetTestFilePath("fonts/DroidSansFallbackFull.ttf");
  if (font_path.empty()) {
    ADD_FAILURE() << "Failed to find DroidSansFallbackFull";
    return {};
  }
  return GetFileContents(font_path.c_str());
}

// Roboto with its OS/2 fsType set to preview-and-print.
std::vector<uint8_t> RobotoPreviewAndPrint() {
  std::vector<uint8_t> font = LoadRoboto();
  if (font.size() < 12) {
    return {};
  }
  const size_t tables = (font[4] << 8) | font[5];
  for (size_t i = 0; i < tables; ++i) {
    const size_t record = 12 + 16 * i;
    if (record + 16 > font.size()) {
      break;
    }
    if (font[record] == 'O' && font[record + 1] == 'S' &&
        font[record + 2] == '/' && font[record + 3] == '2') {
      const size_t offset = (static_cast<size_t>(font[record + 8]) << 24) |
                            (font[record + 9] << 16) |
                            (font[record + 10] << 8) | font[record + 11];
      font[offset + 8] = 0x00;
      font[offset + 9] = 0x04;  // fsType: preview-and-print
      return font;
    }
  }
  return {};
}

std::wstring Utf16Of(std::vector<FPDF_WCHAR> buffer) {
  return GetPlatformWString(buffer.data());
}

std::wstring FaceFamily(EPDF_FONT_FACES faces, int face) {
  const unsigned long length = EPDFFontFaces_GetFamily(faces, face, nullptr, 0);
  if (length == 0) {
    return L"";
  }
  std::vector<FPDF_WCHAR> buffer = GetFPDFWideStringBuffer(length);
  EPDFFontFaces_GetFamily(faces, face, buffer.data(), length);
  return Utf16Of(std::move(buffer));
}

std::string ProgramPostScriptName(EPDF_FONT_FACES faces,
                                  int face,
                                  int program) {
  const unsigned long length =
      EPDFFontFaces_GetProgramPostScriptName(faces, face, program, nullptr, 0);
  if (length == 0) {
    return "";
  }
  std::vector<char> buffer(length);
  EPDFFontFaces_GetProgramPostScriptName(faces, face, program, buffer.data(),
                                         length);
  return std::string(buffer.data());
}

struct FoundProgram {
  int face = -1;
  int program = -1;
};

// The first program of the first face named |family|.
std::optional<FoundProgram> FindProgram(EPDF_FONT_FACES faces,
                                        const std::wstring& family) {
  for (int face = 0; face < EPDFFontFaces_Count(faces); ++face) {
    if (FaceFamily(faces, face) != family) {
      continue;
    }
    if (EPDFFontFaces_CountPrograms(faces, face) > 0) {
      return FoundProgram{face, 0};
    }
  }
  return std::nullopt;
}

bool HasFace(EPDF_FONT_FACES faces, const std::wstring& family) {
  for (int face = 0; face < EPDFFontFaces_Count(faces); ++face) {
    if (FaceFamily(faces, face) == family) {
      return true;
    }
  }
  return false;
}

std::vector<std::wstring> MissingCharacters(FPDF_DOCUMENT document) {
  std::vector<std::wstring> missing;
  for (int i = 0; i < EPDFDoc_CountMissingCharacters(document); ++i) {
    const unsigned long length =
        EPDFDoc_GetMissingCharacter(document, i, nullptr, 0);
    std::vector<FPDF_WCHAR> buffer = GetFPDFWideStringBuffer(length);
    EPDFDoc_GetMissingCharacter(document, i, buffer.data(), length);
    missing.push_back(Utf16Of(std::move(buffer)));
  }
  return missing;
}

// The widget's normal appearance stream, decoded.
std::string NormalAppearanceOf(FPDF_ANNOTATION annot) {
  CPDF_AnnotContext* context = CPDFAnnotContextFromFPDFAnnotation(annot);
  RetainPtr<const CPDF_Dictionary> ap =
      context->GetAnnotDict()->GetDictFor("AP");
  RetainPtr<const CPDF_Stream> normal = ap ? ap->GetStreamFor("N") : nullptr;
  if (!normal) {
    return std::string();
  }
  auto access = pdfium::MakeRetain<CPDF_StreamAcc>(normal);
  access->LoadAllDataFiltered();
  const pdfium::span<const uint8_t> data = access->GetSpan();
  return std::string(data.begin(), data.end());
}

// Whether the widget's appearance names a registered font among its fonts.
bool AppearanceUsesRegisteredFont(FPDF_ANNOTATION annot, EPDF_FONT_ID id) {
  CPDF_AnnotContext* context = CPDFAnnotContextFromFPDFAnnotation(annot);
  RetainPtr<const CPDF_Dictionary> ap =
      context->GetAnnotDict()->GetDictFor("AP");
  RetainPtr<const CPDF_Stream> normal = ap ? ap->GetStreamFor("N") : nullptr;
  RetainPtr<const CPDF_Dictionary> resources =
      normal ? normal->GetDict()->GetDictFor("Resources") : nullptr;
  RetainPtr<const CPDF_Dictionary> fonts =
      resources ? resources->GetDictFor("Font") : nullptr;
  return fonts &&
         fonts->KeyExist(ByteString::Format("ERegF%u", id).AsStringView());
}

ByteString DefaultAppearanceFontName(FPDF_ANNOTATION annot) {
  CPDF_AnnotContext* context = CPDFAnnotContextFromFPDFAnnotation(annot);
  const ByteString da = context->GetAnnotDict()->GetByteStringFor("DA");
  // "0 g /EDocF12 12 Tf": the name after the slash.
  std::optional<size_t> slash = da.Find('/');
  if (!slash.has_value()) {
    return ByteString();
  }
  ByteString rest = da.Substr(*slash + 1);
  std::optional<size_t> space = rest.Find(' ');
  return space.has_value() ? rest.First(*space) : rest;
}

// The object number of the program the appearance's |alias| font embeds.
uint32_t AppearanceFontProgram(FPDF_ANNOTATION annot, const ByteString& alias) {
  CPDF_AnnotContext* context = CPDFAnnotContextFromFPDFAnnotation(annot);
  RetainPtr<const CPDF_Dictionary> ap =
      context->GetAnnotDict()->GetDictFor("AP");
  RetainPtr<const CPDF_Stream> normal = ap ? ap->GetStreamFor("N") : nullptr;
  RetainPtr<const CPDF_Dictionary> resources =
      normal ? normal->GetDict()->GetDictFor("Resources") : nullptr;
  RetainPtr<const CPDF_Dictionary> fonts =
      resources ? resources->GetDictFor("Font") : nullptr;
  RetainPtr<const CPDF_Dictionary> font =
      fonts ? fonts->GetDictFor(alias.AsStringView()) : nullptr;
  if (!font || font->GetNameFor("Subtype") != "Type0") {
    return 0;
  }
  RetainPtr<const CPDF_Array> descendants =
      font->GetArrayFor("DescendantFonts");
  RetainPtr<const CPDF_Dictionary> descendant =
      descendants ? descendants->GetDictAt(0) : nullptr;
  RetainPtr<const CPDF_Dictionary> descriptor =
      descendant ? descendant->GetDictFor("FontDescriptor") : nullptr;
  RetainPtr<const CPDF_Stream> program =
      descriptor ? descriptor->GetStreamFor("FontFile2") : nullptr;
  return program ? program->GetObjNum() : 0;
}

class EPDFFontEmbedderTest : public EmbedderTest {
 protected:
  // A page with a text field whose widget writes with |font_id|, filled
  // with |value|: under the default embedding policy, the font's whole
  // program goes into the document.
  uint32_t AddRegisteredFontField(FPDF_PAGE page,
                                  EPDF_FONT_ID font_id,
                                  const wchar_t* name,
                                  float top,
                                  const std::wstring& value) {
    ScopedFPDFAnnotation annot(EPDFPage_CreateAnnot(page, FPDF_ANNOT_WIDGET));
    EXPECT_TRUE(annot);
    const FS_RECTF rect{50.0f, top, 350.0f, top - 30.0f};
    EXPECT_TRUE(FPDFAnnot_SetRect(annot.get(), &rect));
    EXPECT_TRUE(EPDFAnnot_SetDefaultAppearanceRegisteredFont(
        annot.get(), font_id, 12.0f, 0, 0, 0));
    return AttachAndFill(annot.get(), name, value);
  }

  uint32_t AttachAndFill(FPDF_ANNOTATION annot,
                         const wchar_t* name,
                         const std::wstring& value) {
    // The annotation's own document: the harness's, or a layer a test opened.
    FPDF_DOCUMENT document = FPDFDocumentFromCPDFDocument(
        CPDFAnnotContextFromFPDFAnnotation(annot)->GetPage()->GetDocument());
    ScopedFPDFWideString field_name = GetFPDFWideString(name);
    const uint32_t field = EPDFForm_CreateField(
        document, 4 /* EPDF_FORMFIELD_FAMILY_TEXT */, field_name.get(), 0);
    EXPECT_GT(field, 0u);
    EXPECT_TRUE(EPDFForm_AttachWidget(document, field,
                                      EPDFAnnot_GetObjectNumber(annot), nullptr,
                                      nullptr, 0));
    EXPECT_TRUE(embedpdf_test::FillTextField(document, field, value));
    EXPECT_TRUE(EPDFAnnot_GenerateFormFieldAP(annot));
    return field;
  }
};

}  // namespace

// The registry hands out a font's program as the writer embeds it, its
// hash, the characters it maps and the order fallbacks are tried in.
TEST_F(EPDFFontEmbedderTest, RegisteredFontProgramCoverageAndFallbackOrder) {
  ScopedRegisteredFonts scoped_fonts;
  std::vector<uint8_t> roboto = LoadRoboto();
  ASSERT_FALSE(roboto.empty());
  const EPDF_FONT_ID regular = EPDFFont_RegisterMemFont64(
      "Roboto", /*weight=*/400, /*italic=*/0, roboto.data(), roboto.size());
  const EPDF_FONT_ID bold =
      EPDFFont_RegisterMemFont64("Roboto Heavy", /*weight=*/700, /*italic=*/0,
                                 roboto.data(), roboto.size());
  ASSERT_NE(0u, regular);
  ASSERT_NE(0u, bold);

  ASSERT_EQ(roboto.size(), EPDFFont_GetProgramData(regular, nullptr, 0));
  std::vector<uint8_t> bytes(roboto.size());
  ASSERT_EQ(roboto.size(),
            EPDFFont_GetProgramData(regular, bytes.data(), bytes.size()));
  EXPECT_EQ(roboto, bytes);

  unsigned char hash[32] = {};
  ASSERT_TRUE(EPDFFont_GetProgramHash(regular, hash));
  const DataVector<uint8_t> expected = CryptSha256Generate(roboto);
  EXPECT_EQ(std::vector<uint8_t>(expected.begin(), expected.end()),
            std::vector<uint8_t>(hash, hash + 32));
  EXPECT_FALSE(EPDFFont_GetProgramHash(9999, hash));

  const unsigned long range_count = EPDFFont_GetCoverage(regular, nullptr, 0);
  ASSERT_GT(range_count, 0u);
  std::vector<uint32_t> ranges(range_count * 2);
  ASSERT_EQ(range_count,
            EPDFFont_GetCoverage(regular, ranges.data(), range_count));
  bool covers_a = false;
  for (unsigned long i = 0; i < range_count; ++i) {
    covers_a |= ranges[2 * i] <= 'A' && 'A' < ranges[2 * i] + ranges[2 * i + 1];
  }
  EXPECT_TRUE(covers_a);

  float ascent = 0;
  float descent = 0;
  ASSERT_TRUE(EPDFFont_GetMetrics(regular, &ascent, &descent));
  EXPECT_GT(ascent, 0.5f);
  EXPECT_GT(descent, 0.0f);
  EXPECT_GT(EPDFFont_GetPostScriptName(regular, nullptr, 0), 1u);
  EXPECT_EQ(EPDF_FONT_FORMAT_TRUETYPE, EPDFFont_GetProgramFormat(regular));
  EXPECT_EQ(-1, EPDFFont_GetProgramFormat(9999));

  ASSERT_TRUE(EPDFFont_AddFallbackFont(regular, /*tier=*/0));
  ASSERT_TRUE(EPDFFont_AddFallbackFont(bold, /*tier=*/0));
  EPDF_FONT_ID order[2] = {};
  ASSERT_EQ(2u, EPDFFont_GetFallbackOrder(700, false, order, 2));
  EXPECT_EQ(bold, order[0]);
  EXPECT_EQ(regular, order[1]);
  ASSERT_EQ(2u, EPDFFont_GetFallbackOrder(400, false, order, 2));
  EXPECT_EQ(regular, order[0]);
  EXPECT_EQ(bold, order[1]);

  // A lower tier comes first, whatever the style: moved to tier 1, the
  // regular font follows the bold one for regular text too.
  ASSERT_TRUE(EPDFFont_AddFallbackFont(regular, /*tier=*/1));
  ASSERT_EQ(2u, EPDFFont_GetFallbackOrder(400, false, order, 2));
  EXPECT_EQ(bold, order[0]);
  EXPECT_EQ(regular, order[1]);
}

// The last resort maps every code point but the controls and the surrogates
// to one box: two ranges, however many code points they hold. It isn't a
// fallback, and goes with the registered fonts.
TEST_F(EPDFFontEmbedderTest, LastResortFont) {
  ScopedRegisteredFonts scoped_fonts;
  std::vector<uint8_t> box = GetFileContents(
      PathService::GetTestFilePath("fonts/last_resort.ttf").c_str());
  ASSERT_FALSE(box.empty());
  const EPDF_FONT_ID last_resort = EPDFFont_RegisterMemFont64(
      "Last Resort", /*weight=*/400, /*italic=*/0, box.data(), box.size());
  ASSERT_NE(0u, last_resort);
  uint32_t ranges[4] = {};
  ASSERT_EQ(2u, EPDFFont_GetCoverage(last_resort, ranges, 2));
  EXPECT_EQ(0x20u, ranges[0]);
  EXPECT_EQ(0xD800u - 0x20u, ranges[1]);
  EXPECT_EQ(0xE000u, ranges[2]);
  EXPECT_EQ(0x110000u - 0xE000u, ranges[3]);

  EXPECT_EQ(0u, EPDFFont_GetLastResortFont());
  EXPECT_FALSE(EPDFFont_SetLastResortFont(9999));
  ASSERT_TRUE(EPDFFont_SetLastResortFont(last_resort));
  EXPECT_EQ(last_resort, EPDFFont_GetLastResortFont());
  EPDFFont_ClearFallbackFonts();
  EXPECT_EQ(last_resort, EPDFFont_GetLastResortFont());
  EXPECT_EQ(0u, EPDFFont_GetFallbackOrder(400, false, nullptr, 0));
  ASSERT_TRUE(EPDFFont_SetLastResortFont(0));
  EXPECT_EQ(0u, EPDFFont_GetLastResortFont());
  ASSERT_TRUE(EPDFFont_SetLastResortFont(last_resort));
  EPDFFont_ClearRegisteredFonts();
  EXPECT_EQ(0u, EPDFFont_GetLastResortFont());
}

// A whole program the document holds is listed with its facts, and its bytes
// and coverage are handed out by object number; nothing else is.
TEST_F(EPDFFontEmbedderTest, ListsADocumentProgramAndHandsOutItsBytes) {
  ScopedRegisteredFonts scoped_fonts;
  std::vector<uint8_t> roboto = LoadRoboto();
  ASSERT_FALSE(roboto.empty());
  const EPDF_FONT_ID roboto_id = EPDFFont_RegisterMemFont64(
      "Roboto", /*weight=*/400, /*italic=*/0, roboto.data(), roboto.size());
  ASSERT_NE(0u, roboto_id);

  ASSERT_TRUE(OpenDocumentFromMemory(EmptyPdf()));
  ScopedFPDFPage page(FPDFPage_New(document(), 0, 400, 400));
  ASSERT_TRUE(page);
  AddRegisteredFontField(page.get(), roboto_id, L"name", 320.0f, L"hello");

  EPDF_FONT_FACES faces = EPDFFontFaces_Load(document());
  ASSERT_TRUE(faces);
  std::optional<FoundProgram> found = FindProgram(faces, L"Roboto");
  ASSERT_TRUE(found.has_value());
  const unsigned long objnum =
      EPDFFontFaces_GetProgramObjNum(faces, found->face, found->program);
  EXPECT_NE(0u, objnum);
  EXPECT_EQ(400, EPDFFontFaces_GetWeight(faces, found->face));
  EXPECT_FALSE(EPDFFontFaces_IsItalic(faces, found->face));
  EXPECT_EQ(EPDF_FONT_FORMAT_TRUETYPE,
            EPDFFontFaces_GetProgramFormat(faces, found->face, found->program));
  EXPECT_EQ(EPDF_FONT_EMBEDDED_WHOLE, EPDFFontFaces_GetProgramEmbedded(
                                          faces, found->face, found->program));
  EXPECT_EQ(EPDF_FONT_EMBEDDING_INSTALLABLE,
            EPDFFontFaces_GetProgramEmbeddingPermission(faces, found->face,
                                                        found->program));
  EXPECT_TRUE(
      EPDFFontFaces_ProgramMapsUnicode(faces, found->face, found->program));
  EXPECT_FALSE(
      ProgramPostScriptName(faces, found->face, found->program).empty());
  unsigned char hash[32] = {};
  unsigned char registered_hash[32] = {};
  ASSERT_TRUE(
      EPDFFontFaces_GetProgramHash(faces, found->face, found->program, hash));
  ASSERT_TRUE(EPDFFont_GetProgramHash(roboto_id, registered_hash));
  EXPECT_EQ(std::vector<uint8_t>(registered_hash, registered_hash + 32),
            std::vector<uint8_t>(hash, hash + 32));
  // A browser loads it as it is.
  unsigned char display_hash[32] = {};
  ASSERT_TRUE(EPDFFontFaces_GetProgramDisplayHash(
      faces, found->face, found->program, display_hash));
  EXPECT_EQ(std::vector<uint8_t>(hash, hash + 32),
            std::vector<uint8_t>(display_hash, display_hash + 32));
  float ascent = 0;
  float descent = 0;
  EXPECT_TRUE(EPDFFontFaces_GetProgramMetrics(
      faces, found->face, found->program, &ascent, &descent));
  EPDFFontFaces_Close(faces);

  ASSERT_EQ(roboto.size(),
            EPDFDoc_GetFontProgramData(document(), objnum, nullptr, 0));
  std::vector<uint8_t> bytes(roboto.size());
  ASSERT_EQ(roboto.size(), EPDFDoc_GetFontProgramData(
                               document(), objnum, bytes.data(), bytes.size()));
  EXPECT_EQ(roboto, bytes);
  ASSERT_EQ(roboto.size(),
            EPDFDoc_GetFontDisplayProgramData(document(), display_hash,
                                              bytes.data(), bytes.size()));
  EXPECT_EQ(roboto, bytes);
  EXPECT_GT(EPDFDoc_GetFontDisplayProgramCoverage(document(), display_hash,
                                                  nullptr, 0),
            0u);
  // The catalog is an object, not a font program.
  EXPECT_EQ(0u, EPDFDoc_GetFontProgramData(document(), 1, nullptr, 0));
}

// A program whose tables don't start on four-byte boundaries goes to a
// browser realigned: the same tables, where the font format puts them, under
// a hash of their own. The engine writes with the program as it is.
TEST_F(EPDFFontEmbedderTest, RealignsAProgramABrowserWouldRefuse) {
  ScopedRegisteredFonts scoped_fonts;
  std::vector<uint8_t> roboto = LoadRoboto();
  ASSERT_FALSE(roboto.empty());
  ASSERT_TRUE(SfntTablesAligned(roboto));
  const std::vector<uint8_t> misaligned = WithTablesOffByOne(roboto);
  ASSERT_FALSE(SfntTablesAligned(misaligned));
  const EPDF_FONT_ID font_id =
      EPDFFont_RegisterMemFont64("Roboto", /*weight=*/400, /*italic=*/0,
                                 misaligned.data(), misaligned.size());
  ASSERT_NE(0u, font_id);

  ASSERT_TRUE(OpenDocumentFromMemory(EmptyPdf()));
  ScopedFPDFPage page(FPDFPage_New(document(), 0, 400, 400));
  ASSERT_TRUE(page);
  AddRegisteredFontField(page.get(), font_id, L"name", 320.0f, L"hello");

  EPDF_FONT_FACES faces = EPDFFontFaces_Load(document());
  ASSERT_TRUE(faces);
  std::optional<FoundProgram> found = FindProgram(faces, L"Roboto");
  ASSERT_TRUE(found.has_value());
  const unsigned long objnum =
      EPDFFontFaces_GetProgramObjNum(faces, found->face, found->program);
  ASSERT_NE(0u, objnum);
  EXPECT_TRUE(
      EPDFFontFaces_ProgramMapsUnicode(faces, found->face, found->program));
  unsigned char hash[32] = {};
  unsigned char display_hash[32] = {};
  ASSERT_TRUE(
      EPDFFontFaces_GetProgramHash(faces, found->face, found->program, hash));
  ASSERT_TRUE(EPDFFontFaces_GetProgramDisplayHash(
      faces, found->face, found->program, display_hash));
  EPDFFontFaces_Close(faces);

  // The document holds the program as it was registered.
  std::vector<uint8_t> program(misaligned.size());
  ASSERT_EQ(misaligned.size(),
            EPDFDoc_GetFontProgramData(document(), objnum, program.data(),
                                       program.size()));
  EXPECT_EQ(misaligned, program);

  const unsigned long length =
      EPDFDoc_GetFontDisplayProgramData(document(), display_hash, nullptr, 0);
  ASSERT_GT(length, 0u);
  std::vector<uint8_t> display(length);
  ASSERT_EQ(length,
            EPDFDoc_GetFontDisplayProgramData(document(), display_hash,
                                              display.data(), display.size()));
  EXPECT_TRUE(SfntTablesAligned(display));
  EXPECT_EQ(TablesOf(misaligned), TablesOf(display));
  // Named by its own bytes, not the program's.
  const DataVector<uint8_t> display_sha256 = CryptSha256Generate(display);
  EXPECT_EQ(std::vector<uint8_t>(display_sha256.begin(), display_sha256.end()),
            std::vector<uint8_t>(display_hash, display_hash + 32));
  EXPECT_NE(std::vector<uint8_t>(hash, hash + 32),
            std::vector<uint8_t>(display_hash, display_hash + 32));
  // The whole font, padded to whole words, sums to the constant head's
  // adjustment makes it.
  ASSERT_EQ(0u, display.size() % 4);
  uint32_t sum = 0;
  for (size_t i = 0; i < display.size(); i += 4) {
    sum += (uint32_t{display[i]} << 24) | (uint32_t{display[i + 1]} << 16) |
           (uint32_t{display[i + 2]} << 8) | display[i + 3];
  }
  EXPECT_EQ(0xb1b0afbau, sum);
  // A browser draws the characters the program's own cmap maps.
  const unsigned long range_count = EPDFDoc_GetFontDisplayProgramCoverage(
      document(), display_hash, nullptr, 0);
  std::vector<uint32_t> ranges(range_count * 2);
  EPDFDoc_GetFontDisplayProgramCoverage(document(), display_hash, ranges.data(),
                                        range_count);
  auto covers = [&](uint32_t scalar) {
    for (size_t i = 0; i + 1 < ranges.size(); i += 2) {
      if (scalar >= ranges[i] && scalar < ranges[i] + ranges[i + 1]) {
        return true;
      }
    }
    return false;
  };
  EXPECT_TRUE(covers('A'));
  EXPECT_TRUE(covers(0xe9));
}

// A widget writes with a document program by its object number: /DA names a
// session alias, the appearance embeds that very program, characters it
// lacks are reported, and the box's font reads back as that program.
TEST_F(EPDFFontEmbedderTest, WidgetWritesWithADocumentProgram) {
  ScopedRegisteredFonts scoped_fonts;
  std::vector<uint8_t> roboto = LoadRoboto();
  ASSERT_FALSE(roboto.empty());
  const EPDF_FONT_ID roboto_id = EPDFFont_RegisterMemFont64(
      "Roboto", /*weight=*/400, /*italic=*/0, roboto.data(), roboto.size());
  ASSERT_NE(0u, roboto_id);

  ASSERT_TRUE(OpenDocumentFromMemory(EmptyPdf()));
  ScopedFPDFPage page(FPDFPage_New(document(), 0, 400, 400));
  ASSERT_TRUE(page);
  AddRegisteredFontField(page.get(), roboto_id, L"first", 320.0f, L"hello");
  EPDF_FONT_FACES faces = EPDFFontFaces_Load(document());
  std::optional<FoundProgram> found = FindProgram(faces, L"Roboto");
  ASSERT_TRUE(found.has_value());
  const unsigned long objnum =
      EPDFFontFaces_GetProgramObjNum(faces, found->face, found->program);
  const std::string postscript_name =
      ProgramPostScriptName(faces, found->face, found->program);
  EPDFFontFaces_Close(faces);

  // The font is the document's alone now.
  EPDFFont_ClearRegisteredFonts();

  ScopedFPDFAnnotation annot(
      EPDFPage_CreateAnnot(page.get(), FPDF_ANNOT_WIDGET));
  ASSERT_TRUE(annot);
  const FS_RECTF rect{50.0f, 250.0f, 350.0f, 220.0f};
  ASSERT_TRUE(FPDFAnnot_SetRect(annot.get(), &rect));
  EXPECT_FALSE(
      EPDFAnnot_SetDefaultAppearanceDocumentFont(annot.get(), 1, 12, 0, 0, 0));
  ASSERT_TRUE(EPDFAnnot_SetDefaultAppearanceDocumentFont(annot.get(), objnum,
                                                         12, 0, 0, 0));
  const ByteString alias = DefaultAppearanceFontName(annot.get());
  EXPECT_EQ(ByteString::Format("EDocF%lu", objnum), alias);

  EPDFDoc_ClearMissingCharacters(document());
  const uint32_t second =
      AttachAndFill(annot.get(), L"second", L"\x03A9 and \x4E2D");
  EXPECT_EQ(objnum, AppearanceFontProgram(annot.get(), alias));
  EXPECT_EQ(std::vector<std::wstring>{L"\x4E2D"},
            MissingCharacters(document()));

  const unsigned long name_length =
      EPDFAnnot_GetDefaultAppearanceFontPostScriptName(annot.get(), nullptr, 0);
  ASSERT_GT(name_length, 1u);
  std::vector<char> name(name_length);
  EPDFAnnot_GetDefaultAppearanceFontPostScriptName(annot.get(), name.data(),
                                                   name_length);
  EXPECT_EQ(postscript_name, std::string(name.data()));

  int weight = 0;
  FPDF_BOOL italic = true;
  const unsigned long family_length = EPDFAnnot_GetDefaultAppearanceFontFace(
      annot.get(), nullptr, 0, &weight, &italic);
  std::vector<FPDF_WCHAR> family = GetFPDFWideStringBuffer(family_length);
  EPDFAnnot_GetDefaultAppearanceFontFace(annot.get(), family.data(),
                                         family_length, &weight, &italic);
  EXPECT_EQ(L"Roboto", Utf16Of(std::move(family)));
  EXPECT_EQ(400, weight);
  EXPECT_FALSE(italic);

  // Once the appearance exists, /DR holds the composite font over the
  // program, and a new value with a character no earlier one used lays out
  // with the program's own cmap.
  RetainPtr<const CPDF_Dictionary> acroform =
      CPDFDocumentFromFPDFDocument(document())
          ->GetRoot()
          ->GetDictFor("AcroForm");
  RetainPtr<const CPDF_Dictionary> dr_font =
      acroform->GetDictFor("DR")->GetDictFor("Font")->GetDictFor(
          alias.AsStringView());
  ASSERT_TRUE(dr_font);
  EXPECT_EQ("Type0", dr_font->GetNameFor("Subtype"));
  EPDFDoc_ClearMissingCharacters(document());
  ASSERT_TRUE(embedpdf_test::FillTextField(document(), second, L"\x03A8"));
  ASSERT_TRUE(EPDFAnnot_GenerateFormFieldAP(annot.get()));
  EXPECT_EQ(objnum, AppearanceFontProgram(annot.get(), alias));
  EXPECT_TRUE(MissingCharacters(document()).empty());
}

// What a write would draw with, without writing: the standard face, a
// registered font, a substitute, the fallbacks in order, and the characters
// no font has.
TEST_F(EPDFFontEmbedderTest, ResolvesTheFontsAWriteWouldUse) {
  ScopedRegisteredFonts scoped_fonts;
  std::vector<uint8_t> roboto = LoadRoboto();
  std::vector<uint8_t> droid = LoadDroidSansFallback();
  ASSERT_FALSE(roboto.empty());
  ASSERT_FALSE(droid.empty());
  const EPDF_FONT_ID roboto_id = EPDFFont_RegisterMemFont64(
      "Roboto", /*weight=*/400, /*italic=*/0, roboto.data(), roboto.size());
  const EPDF_FONT_ID droid_id =
      EPDFFont_RegisterMemFont64("DroidSansFallbackFull", /*weight=*/400,
                                 /*italic=*/0, droid.data(), droid.size());
  ASSERT_NE(0u, roboto_id);
  ASSERT_NE(0u, droid_id);
  ASSERT_TRUE(EPDFFont_AddFallbackFont(droid_id, /*tier=*/0));

  ASSERT_TRUE(OpenDocumentFromMemory(EmptyPdf()));
  ScopedFPDFWideString text0 = GetFPDFWideString(L"Hello \x4E2D");
  ScopedFPDFWideString text1 = GetFPDFWideString(L"Roboto here");
  ScopedFPDFWideString text2 = GetFPDFWideString(L"X");
  ScopedFPDFWideString family0 = GetFPDFWideString(L"Helvetica");
  ScopedFPDFWideString family1 = GetFPDFWideString(L"Roboto");
  ScopedFPDFWideString family2 = GetFPDFWideString(L"NoSuchFamily");
  FPDF_WIDESTRING texts[] = {text0.get(), text1.get(), text2.get()};
  FPDF_WIDESTRING families[] = {family0.get(), family1.get(), family2.get()};
  const int weights[] = {400, 400, 700};
  const FPDF_BOOL italics[] = {false, false, false};

  EPDF_FONT_RESOLUTION resolution = EPDFDoc_ResolveFonts(
      document(), nullptr, 3, texts, families, weights, italics, nullptr);
  ASSERT_TRUE(resolution);
  EXPECT_EQ(EPDF_FONT_SOURCE_STANDARD,
            EPDFFontResolution_GetSource(resolution, 0));
  char base_font[64] = {};
  EPDFFontResolution_GetBaseFontName(resolution, 0, base_font,
                                     sizeof(base_font));
  EXPECT_STREQ("Helvetica", base_font);
  EXPECT_FALSE(EPDFFontResolution_IsDegraded(resolution, 0));
  EPDF_FONT_ID fallbacks[2] = {};
  ASSERT_EQ(1u, EPDFFontResolution_GetFallbacks(resolution, 0, fallbacks, 2));
  EXPECT_EQ(droid_id, fallbacks[0]);

  EXPECT_EQ(EPDF_FONT_SOURCE_REGISTERED,
            EPDFFontResolution_GetSource(resolution, 1));
  EXPECT_EQ(roboto_id, EPDFFontResolution_GetRegisteredFont(resolution, 1));

  EXPECT_EQ(EPDF_FONT_SOURCE_STANDARD,
            EPDFFontResolution_GetSource(resolution, 2));
  EXPECT_TRUE(EPDFFontResolution_IsDegraded(resolution, 2));
  EXPECT_EQ(700, EPDFFontResolution_GetWeight(resolution, 2));
  EXPECT_EQ(0, EPDFFontResolution_CountMissingCharacters(resolution));
  EPDFFontResolution_Close(resolution);

  // Without the fallback, the CJK character has no font.
  EPDFFont_ClearFallbackFonts();
  resolution = EPDFDoc_ResolveFonts(document(), nullptr, 1, texts, families,
                                    weights, italics, nullptr);
  ASSERT_TRUE(resolution);
  EXPECT_EQ(0u, EPDFFontResolution_GetFallbacks(resolution, 0, nullptr, 0));
  ASSERT_EQ(1, EPDFFontResolution_CountMissingCharacters(resolution));
  const unsigned long length =
      EPDFFontResolution_GetMissingCharacter(resolution, 0, nullptr, 0);
  std::vector<FPDF_WCHAR> missing = GetFPDFWideStringBuffer(length);
  EPDFFontResolution_GetMissingCharacter(resolution, 0, missing.data(), length);
  EXPECT_EQ(L"\x4E2D", Utf16Of(std::move(missing)));
  EPDFFontResolution_Close(resolution);
}

// A family the document holds as a whole program, and nobody registered,
// resolves to that program, which a browser loads under the hash the faces
// list for it.
TEST_F(EPDFFontEmbedderTest, ResolvesADocumentProgram) {
  ScopedRegisteredFonts scoped_fonts;
  std::vector<uint8_t> roboto = LoadRoboto();
  ASSERT_FALSE(roboto.empty());
  const EPDF_FONT_ID roboto_id = EPDFFont_RegisterMemFont64(
      "Roboto", /*weight=*/400, /*italic=*/0, roboto.data(), roboto.size());
  ASSERT_NE(0u, roboto_id);
  ASSERT_TRUE(OpenDocumentFromMemory(EmptyPdf()));
  ScopedFPDFPage page(FPDFPage_New(document(), 0, 400, 400));
  ASSERT_TRUE(page);
  AddRegisteredFontField(page.get(), roboto_id, L"name", 320.0f, L"hello");
  EPDF_FONT_FACES faces = EPDFFontFaces_Load(document());
  std::optional<FoundProgram> found = FindProgram(faces, L"Roboto");
  ASSERT_TRUE(found.has_value());
  const unsigned long objnum =
      EPDFFontFaces_GetProgramObjNum(faces, found->face, found->program);
  unsigned char listed_hash[32] = {};
  ASSERT_TRUE(EPDFFontFaces_GetProgramDisplayHash(faces, found->face,
                                                  found->program, listed_hash));
  EPDFFontFaces_Close(faces);
  EPDFFont_ClearRegisteredFonts();

  ScopedFPDFWideString text = GetFPDFWideString(L"Hi");
  ScopedFPDFWideString family = GetFPDFWideString(L"Roboto");
  FPDF_WIDESTRING texts[] = {text.get()};
  FPDF_WIDESTRING families[] = {family.get()};
  const int weights[] = {400};
  const FPDF_BOOL italics[] = {false};
  EPDF_FONT_RESOLUTION resolution = EPDFDoc_ResolveFonts(
      document(), nullptr, 1, texts, families, weights, italics, nullptr);
  ASSERT_TRUE(resolution);
  EXPECT_EQ(EPDF_FONT_SOURCE_DOCUMENT_PROGRAM,
            EPDFFontResolution_GetSource(resolution, 0));
  EXPECT_EQ(objnum, EPDFFontResolution_GetProgramObjNum(resolution, 0));
  unsigned char hash[32] = {};
  ASSERT_TRUE(EPDFFontResolution_GetProgramDisplayHash(resolution, 0, hash));
  EXPECT_EQ(std::vector<uint8_t>(listed_hash, listed_hash + 32),
            std::vector<uint8_t>(hash, hash + 32));
  EPDFFontResolution_Close(resolution);
}

// The walk finds fonts wherever a drawing can use them: inherited page
// resources, a form XObject (that names itself), every appearance state, a
// field's own /DR, the form's /DR, and a Type 3 font's resources.
TEST_F(EPDFFontEmbedderTest, FindsFontsWhereverADrawingUsesThem) {
  const std::string pdf = MakePdf({
      "<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [8 0 R] "
      "/DR << /Font << /FDR 9 0 R >> >> >> >>",
      "<< /Type /Pages /Kids [3 0 R] /Count 1 /Resources << /Font << /FInh 10 "
      "0 R /FT3 14 0 R >> /XObject << /X1 4 0 R >> >> >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 300] /Annots [5 0 R] "
      ">>",
      "<< /Type /XObject /Subtype /Form /BBox [0 0 10 10] /Resources << /Font "
      "<< /FX 11 0 R >> /XObject << /Self 4 0 R >> >> /Length 0 >>\n"
      "stream\n\nendstream",
      "<< /Type /Annot /Subtype /Square /Rect [10 10 50 50] /AP << /N << /On "
      "6 0 R /Off 7 0 R >> >> >>",
      "<< /BBox [0 0 10 10] /Resources << /Font << /FOn 12 0 R >> >> /Length "
      "0 >>\nstream\n\nendstream",
      Stream(""),
      "<< /T (field) /FT /Tx /DR << /Font << /FField 13 0 R >> >> >>",
      "<< /Type /Font /Subtype /Type1 /BaseFont /Courier >>",
      "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
      "<< /Type /Font /Subtype /Type1 /BaseFont /Times-Roman >>",
      "<< /Type /Font /Subtype /Type1 /BaseFont /Symbol >>",
      "<< /Type /Font /Subtype /Type1 /BaseFont /ZapfDingbats >>",
      "<< /Type /Font /Subtype /Type3 /FontBBox [0 0 1 1] /FontMatrix [1 0 0 1 "
      "0 0] /CharProcs << >> /Encoding << /Differences [] >> /FirstChar 0 "
      "/LastChar 0 /Widths [0] /Resources << /Font << /FG 15 0 R >> >> >>",
      "<< /Type /Font /Subtype /TrueType /BaseFont /Georgia >>",
  });
  embedpdf_test::ScopedTestDocument doc(
      embedpdf_test::LoadMemDocumentForTest(pdf.data(), pdf.size(), nullptr));
  ASSERT_TRUE(doc);
  EPDF_FONT_FACES faces = EPDFFontFaces_Load(doc.get());
  ASSERT_TRUE(faces);
  for (const wchar_t* family : {L"Courier", L"Helvetica", L"Times", L"Symbol",
                                L"ZapfDingbats", L"Georgia"}) {
    EXPECT_TRUE(HasFace(faces, family)) << family;
  }
  std::optional<FoundProgram> georgia = FindProgram(faces, L"Georgia");
  ASSERT_TRUE(georgia.has_value());
  EXPECT_EQ(EPDF_FONT_FORMAT_NONE, EPDFFontFaces_GetProgramFormat(
                                       faces, georgia->face, georgia->program));
  EXPECT_EQ(
      EPDF_FONT_EMBEDDED_NONE,
      EPDFFontFaces_GetProgramEmbedded(faces, georgia->face, georgia->program));
  EXPECT_EQ(0u, EPDFFontFaces_GetProgramObjNum(faces, georgia->face,
                                               georgia->program));
  EXPECT_EQ(-1, EPDFFontFaces_GetProgramEmbeddingPermission(
                    faces, georgia->face, georgia->program));
  unsigned char hash[32] = {};
  EXPECT_FALSE(EPDFFontFaces_GetProgramHash(faces, georgia->face,
                                            georgia->program, hash));
  EXPECT_FALSE(EPDFFontFaces_GetProgramDisplayHash(faces, georgia->face,
                                                   georgia->program, hash));
  bool type3 = false;
  for (int face = 0; face < EPDFFontFaces_Count(faces); ++face) {
    for (int program = 0; program < EPDFFontFaces_CountPrograms(faces, face);
         ++program) {
      type3 |= EPDFFontFaces_GetProgramFormat(faces, face, program) ==
               EPDF_FONT_FORMAT_TYPE3;
    }
  }
  EXPECT_TRUE(type3);
  EPDFFontFaces_Close(faces);
}

namespace {

// Three pages: the first two share a resource dictionary with Helvetica, the
// third has its own with Times.
std::string ThreePagesOfFonts() {
  return MakePdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Kids [3 0 R 4 0 R 5 0 R] /Count 3 >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Resources 6 0 R "
      ">>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Resources 6 0 R "
      ">>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Resources << "
      "/Font << /F1 8 0 R >> >> >>",
      "<< /Font << /F1 7 0 R >> >>",
      "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
      "<< /Type /Font /Subtype /Type1 /BaseFont /Times-Roman >>",
  });
}

// A fresh layer over |pdf|, which must outlive it.
ScopedFPDFDocument OpenLayerOver(const std::string& pdf) {
  EPDF_BASE_DOCUMENT base =
      EPDF_LoadMemBaseDocument(pdf.data(), pdf.size(), nullptr);
  EXPECT_TRUE(base);
  ScopedFPDFDocument layer(
      EPDFLayer_OpenLayer(base, nullptr, nullptr, nullptr));
  EPDF_ReleaseBaseDocument(base);
  return layer;
}

std::vector<uint8_t> FontsFingerprint(FPDF_DOCUMENT document) {
  std::vector<uint8_t> fingerprint(32);
  EXPECT_TRUE(EPDFDoc_GetFontsFingerprint(document, fingerprint.data()));
  return fingerprint;
}

bool ListsFace(FPDF_DOCUMENT document, const std::wstring& family) {
  EPDF_FONT_FACES faces = EPDFFontFaces_Load(document);
  const bool listed = HasFace(faces, family);
  EPDFFontFaces_Close(faces);
  return listed;
}

// Gives page |page_objnum|'s resources a Courier font, as a write that adds
// text in it would.
void AddCourierTo(FPDF_DOCUMENT document, uint32_t page_objnum) {
  CPDF_Document* doc = CPDFDocumentFromFPDFDocument(document);
  auto font = doc->NewIndirect<CPDF_Dictionary>();
  font->SetNewFor<CPDF_Name>("Type", "Font");
  font->SetNewFor<CPDF_Name>("Subtype", "Type1");
  font->SetNewFor<CPDF_Name>("BaseFont", "Courier");
  RetainPtr<CPDF_Dictionary> page =
      ToDictionary(doc->GetMutableIndirectObject(page_objnum));
  ASSERT_TRUE(page);
  page->GetMutableDictFor("Resources")
      ->GetOrCreateDictFor("Font")
      ->SetNewFor<CPDF_Reference>("F9", doc, font->GetObjNum());
}

}  // namespace

// On a layer, a list after a write walks only the places the write touched:
// a page, or every page that reads a dictionary it changed.
TEST_F(EPDFFontEmbedderTest, AListAfterAWriteWalksOnlyWhatItTouched) {
  const std::string pdf = ThreePagesOfFonts();
  ScopedFPDFDocument layer = OpenLayerOver(pdf);
  ASSERT_TRUE(layer);
  const CPDF_DocumentFonts* index =
      CPDF_DocumentFonts::For(CPDFDocumentFromFPDFDocument(layer.get()));

  const std::vector<uint8_t> before = FontsFingerprint(layer.get());
  EXPECT_EQ(4u, index->places_walked());  // the AcroForm and three pages
  EXPECT_EQ(before, FontsFingerprint(layer.get()));
  EXPECT_EQ(4u, index->places_walked());

  // Courier on the third page: that page is walked again, nothing else.
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  AddCourierTo(layer.get(), 5);
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  const std::vector<uint8_t> with_courier = FontsFingerprint(layer.get());
  EXPECT_NE(before, with_courier);
  EXPECT_EQ(5u, index->places_walked());
  EXPECT_TRUE(ListsFace(layer.get(), L"Courier"));

  // A write that changes no font keeps the fingerprint.
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  {
    ScopedFPDFPage page(FPDF_LoadPage(layer.get(), 0));
    FPDFPage_SetRotation(page.get(), 1);
  }
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  EXPECT_EQ(with_courier, FontsFingerprint(layer.get()));
  EXPECT_EQ(6u, index->places_walked());

  // The shared resource dictionary changed: both pages that read it.
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  {
    CPDF_Document* doc = CPDFDocumentFromFPDFDocument(layer.get());
    RetainPtr<CPDF_Dictionary> shared =
        ToDictionary(doc->GetMutableIndirectObject(6));
    ASSERT_TRUE(shared);
    shared->GetMutableDictFor("Font")->RemoveFor("F1");
  }
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  EXPECT_NE(with_courier, FontsFingerprint(layer.get()));
  EXPECT_EQ(8u, index->places_walked());
  EXPECT_FALSE(ListsFace(layer.get(), L"Helvetica"));
}

// A write rolled back leaves the fonts as they were, though a list during it
// saw its font.
TEST_F(EPDFFontEmbedderTest, AWriteRolledBackChangesNoFonts) {
  const std::string pdf = ThreePagesOfFonts();
  ScopedFPDFDocument layer = OpenLayerOver(pdf);
  ASSERT_TRUE(layer);
  const std::vector<uint8_t> before = FontsFingerprint(layer.get());

  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  AddCourierTo(layer.get(), 3);
  EXPECT_NE(before, FontsFingerprint(layer.get()));
  EXPECT_TRUE(ListsFace(layer.get(), L"Courier"));
  ASSERT_TRUE(EPDFLayer_AbortTransaction(layer.get()));

  EXPECT_EQ(before, FontsFingerprint(layer.get()));
  EXPECT_FALSE(ListsFace(layer.get(), L"Courier"));
}

// A change made outside any transaction is seen: everything is walked again.
TEST_F(EPDFFontEmbedderTest, AChangeOutsideATransactionIsSeen) {
  const std::string pdf = ThreePagesOfFonts();
  ScopedFPDFDocument layer = OpenLayerOver(pdf);
  ASSERT_TRUE(layer);
  const std::vector<uint8_t> before = FontsFingerprint(layer.get());

  AddCourierTo(layer.get(), 4);
  EXPECT_NE(before, FontsFingerprint(layer.get()));
  EXPECT_TRUE(ListsFace(layer.get(), L"Courier"));
}

// A plain document says nothing of what changed: it is walked whole each
// time.
TEST_F(EPDFFontEmbedderTest, APlainDocumentIsWalkedWholeEachTime) {
  const std::string pdf = ThreePagesOfFonts();
  // Plain in layer mode too: a layer would say what changed.
  ScopedFPDFDocument doc(FPDF_LoadMemDocument(pdf.data(), pdf.size(), nullptr));
  ASSERT_TRUE(doc);
  const CPDF_DocumentFonts* index =
      CPDF_DocumentFonts::For(CPDFDocumentFromFPDFDocument(doc.get()));
  const std::vector<uint8_t> before = FontsFingerprint(doc.get());
  EXPECT_EQ(before, FontsFingerprint(doc.get()));
  EXPECT_EQ(2u, index->places_walked());
  AddCourierTo(doc.get(), 5);
  EXPECT_NE(before, FontsFingerprint(doc.get()));
}

// A free text drawn with no font for a character reports it once; marks,
// line breaks and zero width characters are never reported.
TEST_F(EPDFFontEmbedderTest, FreeTextReportsCharactersNoFontHas) {
  ScopedRegisteredFonts scoped_fonts;
  ASSERT_TRUE(OpenDocumentFromMemory(EmptyPdf()));
  ScopedFPDFPage page(FPDFPage_New(document(), 0, 400, 400));
  ASSERT_TRUE(page);
  ScopedFPDFAnnotation annot(
      FPDFPage_CreateAnnot(page.get(), FPDF_ANNOT_FREETEXT));
  ASSERT_TRUE(annot);
  const FS_RECTF rect{50.0f, 250.0f, 350.0f, 320.0f};
  ASSERT_TRUE(FPDFAnnot_SetRect(annot.get(), &rect));
  ScopedFPDFWideString contents = GetFPDFWideString(L"a\x4E2D\x200B b\r\x4E2D");
  ASSERT_TRUE(
      FPDFAnnot_SetStringValue(annot.get(), "Contents", contents.get()));
  EPDFDoc_ClearMissingCharacters(document());
  ASSERT_TRUE(EPDFAnnot_GenerateAppearance(annot.get()));
  EXPECT_EQ(std::vector<std::wstring>{L"\x4E2D"},
            MissingCharacters(document()));
  EPDFDoc_ClearMissingCharacters(document());
  EXPECT_EQ(0, EPDFDoc_CountMissingCharacters(document()));
}

// A registered font not authorized for editing never lays out a box's new
// text, even when the box's /DR font was written with it: the box keeps the
// font dictionary it has.
TEST_F(EPDFFontEmbedderTest, UnauthorizedRegisteredFontDoesNotTakeOverABox) {
  ScopedRegisteredFonts scoped_fonts;
  std::vector<uint8_t> font = RobotoPreviewAndPrint();
  ASSERT_FALSE(font.empty());
  EPDF_FONT_ID font_id = EPDFFont_RegisterMemFont64(
      "RobotoPP", /*weight=*/400, /*italic=*/0, font.data(), font.size());
  ASSERT_NE(0u, font_id);
  ASSERT_EQ(EPDF_FONT_EMBEDDING_PREVIEW_AND_PRINT,
            EPDFFont_GetEmbeddingPermission(font_id));
  ASSERT_TRUE(EPDFFont_AuthorizeEditing(font_id));

  ASSERT_TRUE(OpenDocumentFromMemory(EmptyPdf()));
  ScopedFPDFPage page(FPDFPage_New(document(), 0, 400, 400));
  ASSERT_TRUE(page);
  ScopedFPDFAnnotation annot(
      EPDFPage_CreateAnnot(page.get(), FPDF_ANNOT_WIDGET));
  ASSERT_TRUE(annot);
  const FS_RECTF rect{50.0f, 320.0f, 350.0f, 290.0f};
  ASSERT_TRUE(FPDFAnnot_SetRect(annot.get(), &rect));
  ASSERT_TRUE(EPDFAnnot_SetDefaultAppearanceRegisteredFont(annot.get(), font_id,
                                                           12, 0, 0, 0));
  AttachAndFill(annot.get(), L"name", L"hello");

  // The same font again, this time not authorized.
  EPDFFont_ClearRegisteredFonts();
  font_id = EPDFFont_RegisterMemFont64("RobotoPP", /*weight=*/400,
                                       /*italic=*/0, font.data(), font.size());
  ASSERT_NE(0u, font_id);
  ASSERT_FALSE(EPDFFont_IsEditingAuthorized(font_id));

  ScopedFPDFWideString text = GetFPDFWideString(L"hello");
  ScopedFPDFWideString family = GetFPDFWideString(L"RobotoPP");
  FPDF_WIDESTRING texts[] = {text.get()};
  FPDF_WIDESTRING families[] = {family.get()};
  const int weights[] = {400};
  const FPDF_BOOL italics[] = {false};
  EPDF_FONT_RESOLUTION resolution = EPDFDoc_ResolveFonts(
      document(), annot.get(), 1, texts, families, weights, italics, nullptr);
  ASSERT_TRUE(resolution);
  EXPECT_EQ(EPDF_FONT_SOURCE_DOCUMENT_FONT,
            EPDFFontResolution_GetSource(resolution, 0));
  EPDFFontResolution_Close(resolution);
}

namespace {

std::vector<uint8_t> LoadTestFont(const char* path) {
  std::string font_path = PathService::GetTestFilePath(path);
  if (font_path.empty()) {
    ADD_FAILURE() << "Failed to find " << path;
    return {};
  }
  return GetFileContents(font_path.c_str());
}

// A form whose field writes with a simple font (a |font_subtype| font) over
// |program| (embedded under |font_file|, with |file_subtype| as the stream's
// /Subtype when it has one), WinAnsi-encoded, every character 600 wide but
// "D" 700.
std::string FormWithFieldFont(const std::vector<uint8_t>& program,
                              const char* font_file,
                              const char* file_subtype,
                              const char* base_font,
                              const char* font_subtype = "Type1") {
  std::string widths;
  for (int code = 32; code <= 126; ++code) {
    widths += code == 'D' ? "700 " : "600 ";
  }
  const std::string data(program.begin(), program.end());
  std::string file = "<< ";
  if (file_subtype) {
    file += std::string("/Subtype /") + file_subtype + " ";
  }
  file += "/Length " + std::to_string(data.size()) + " >>\nstream\n" + data +
          "\nendstream";
  return MakePdf({
      "<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [5 0 R] /DR << "
      "/Font << /FKept 6 0 R >> >> >> >>",
      "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 300] /Annots [5 0 R] "
      ">>",
      file,
      "<< /Type /Annot /Subtype /Widget /FT /Tx /T (kept) /P 3 0 R /Rect [20 "
      "200 280 230] /DA (/FKept 12 Tf 0 g) /V (AB) >>",
      std::string("<< /Type /Font /Subtype /") + font_subtype + " /BaseFont /" +
          base_font + " /FirstChar 32 /LastChar 126 /Widths [" + widths +
          "] /Encoding /WinAnsiEncoding /FontDescriptor 7 0 R >>",
      std::string("<< /Type /FontDescriptor /FontName /") + base_font +
          " /Flags 32 /FontBBox [0 -250 1000 900] /ItalicAngle 0 /Ascent 900 "
          "/Descent -250 /CapHeight 700 /StemV 80 /" +
          font_file + " 4 0 R >>",
  });
}

// An outline with zero-length lines left out: a contour's closing line is
// written by one program and implied by another.
std::vector<CFX_GlyphOutline::Segment> Drawn(const CFX_GlyphOutline& outline) {
  std::vector<CFX_GlyphOutline::Segment> drawn;
  CFX_PointF pen;
  for (const CFX_GlyphOutline::Segment& segment : outline.segments) {
    const CFX_PointF end = segment.op == CFX_GlyphOutline::Op::kCubic
                               ? segment.points[2]
                               : segment.points[0];
    if (segment.op == CFX_GlyphOutline::Op::kLine && end == pen) {
      continue;
    }
    pen = end;
    drawn.push_back(segment);
  }
  return drawn;
}

void ExpectSameOutline(const CFX_GlyphOutline& expected,
                       const CFX_GlyphOutline& actual) {
  const std::vector<CFX_GlyphOutline::Segment> left = Drawn(expected);
  const std::vector<CFX_GlyphOutline::Segment> right = Drawn(actual);
  ASSERT_EQ(left.size(), right.size());
  ASSERT_FALSE(left.empty());
  for (size_t i = 0; i < left.size(); ++i) {
    ASSERT_EQ(left[i].op, right[i].op) << i;
    const size_t points = left[i].op == CFX_GlyphOutline::Op::kCubic ? 3 : 1;
    for (size_t j = 0; j < points; ++j) {
      EXPECT_NEAR(left[i].points[j].x, right[i].points[j].x, 0.01) << i;
      EXPECT_NEAR(left[i].points[j].y, right[i].points[j].y, 0.01) << i;
    }
  }
}

bool Covers(const std::vector<uint32_t>& ranges, uint32_t scalar) {
  for (size_t i = 0; i + 1 < ranges.size(); i += 2) {
    if (ranges[i] <= scalar && scalar < ranges[i] + ranges[i + 1]) {
      return true;
    }
  }
  return false;
}

// The field font of a form from FormWithFieldFont(), as the engine sees it,
// and its display program: an OpenType font a browser loads, with the same
// glyphs, reached by exactly the characters the engine writes, at the
// advances it lays them out with.
void ExpectDisplayProgramDrawsTheKeptFont(const std::string& pdf,
                                          int expected_format) {
  embedpdf_test::ScopedTestDocument doc(
      embedpdf_test::LoadMemDocumentForTest(pdf.data(), pdf.size(), nullptr));
  ASSERT_TRUE(doc);
  EPDF_FONT_FACES faces = EPDFFontFaces_Load(doc.get());
  ASSERT_TRUE(faces);
  std::optional<FoundProgram> found;
  for (int face = 0; face < EPDFFontFaces_Count(faces) && !found; ++face) {
    for (int program = 0; program < EPDFFontFaces_CountPrograms(faces, face);
         ++program) {
      if (EPDFFontFaces_GetProgramFormat(faces, face, program) ==
          expected_format) {
        found = FoundProgram{face, program};
        break;
      }
    }
  }
  ASSERT_TRUE(found.has_value());
  EXPECT_FALSE(
      EPDFFontFaces_ProgramMapsUnicode(faces, found->face, found->program));
  unsigned char source_hash[32] = {};
  unsigned char display_hash[32] = {};
  ASSERT_TRUE(EPDFFontFaces_GetProgramHash(faces, found->face, found->program,
                                           source_hash));
  ASSERT_TRUE(EPDFFontFaces_GetProgramDisplayHash(
      faces, found->face, found->program, display_hash));
  EXPECT_NE(std::vector<uint8_t>(source_hash, source_hash + 32),
            std::vector<uint8_t>(display_hash, display_hash + 32));
  EPDFFontFaces_Close(faces);

  const unsigned long length =
      EPDFDoc_GetFontDisplayProgramData(doc.get(), display_hash, nullptr, 0);
  ASSERT_GT(length, 0u);
  std::vector<uint8_t> display(length);
  ASSERT_EQ(length, EPDFDoc_GetFontDisplayProgramData(doc.get(), display_hash,
                                                      display.data(), length));
  const DataVector<uint8_t> hashed = CryptSha256Generate(display);
  EXPECT_EQ(std::vector<uint8_t>(display_hash, display_hash + 32),
            std::vector<uint8_t>(hashed.begin(), hashed.end()));
  ASSERT_EQ('O', display[0]);  // 'OTTO': OpenType with CFF outlines

  auto display_font = std::make_unique<CFX_Font>();
  ASSERT_TRUE(display_font->LoadFaceZeroFromSpan(
      display, /*force_vertical=*/false, /*object_tag=*/0));
  RetainPtr<CFX_Face> display_face = display_font->GetFace();
  ASSERT_TRUE(display_face->SelectCharMap(fxge::FontEncoding::kUnicode));

  // The engine's view of the same font.
  CPDF_Document* pdf_doc = CPDFDocumentFromFPDFDocument(doc.get());
  RetainPtr<const CPDF_Dictionary> font_dict = pdf_doc->GetRoot()
                                                   ->GetDictFor("AcroForm")
                                                   ->GetDictFor("DR")
                                                   ->GetDictFor("Font")
                                                   ->GetDictFor("FKept");
  ASSERT_TRUE(font_dict);
  // Read as the engine reads it: GetFont() takes a mutable dictionary but
  // doesn't write it, and a mutable getter would copy it into a layer.
  RetainPtr<CPDF_Font> font = CPDF_DocPageData::FromDocument(pdf_doc)->GetFont(
      pdfium::WrapRetain(const_cast<CPDF_Dictionary*>(font_dict.Get())));
  ASSERT_TRUE(font);
  RetainPtr<CFX_Face> source_face = font->GetFont()->GetFace();

  // Every printable character the font has.
  int compared = 0;
  for (int character = 0x21; character <= 0x7e; ++character) {
    const uint32_t code =
        font->CharCodeFromUnicode(static_cast<wchar_t>(character));
    const uint32_t source_glyph = font->GlyphFromCharCode(code, nullptr);
    if (source_glyph == CFX_Face::kInvalidGlyphIndex || source_glyph == 0) {
      EXPECT_EQ(0u, display_face->GetCharIndex(character)) << character;
      continue;
    }
    ++compared;
    const uint32_t display_glyph = display_face->GetCharIndex(character);
    ASSERT_GT(display_glyph, 0u) << character;
    std::optional<CFX_GlyphOutline> expected =
        source_face->LoadUnscaledGlyphOutline(source_glyph);
    std::optional<CFX_GlyphOutline> actual =
        display_face->LoadUnscaledGlyphOutline(display_glyph);
    ASSERT_TRUE(expected.has_value());
    ASSERT_TRUE(actual.has_value());
    ExpectSameOutline(*expected, *actual);
    ASSERT_EQ(0, display_face->LoadGlyph(display_glyph, /*scale=*/false));
    EXPECT_EQ(character == 'D' ? 700 : 600,
              display_face->GetGlyphTTWidth(display_glyph))
        << character;
  }
  EXPECT_GE(compared, 5);

  // The characters it draws are exactly the ones the engine writes.
  const unsigned long range_count = EPDFDoc_GetFontDisplayProgramCoverage(
      doc.get(), display_hash, nullptr, 0);
  ASSERT_GT(range_count, 0u);
  std::vector<uint32_t> ranges(range_count * 2);
  EPDFDoc_GetFontDisplayProgramCoverage(doc.get(), display_hash, ranges.data(),
                                        range_count);
  for (uint32_t scalar = 1; scalar < 0x3000; ++scalar) {
    const uint32_t code =
        font->CharCodeFromUnicode(static_cast<wchar_t>(scalar));
    const uint32_t glyph = code != CPDF_Font::kInvalidCharCode && code != 0
                               ? font->GlyphFromCharCode(code, nullptr)
                               : CFX_Face::kInvalidGlyphIndex;
    const bool written = glyph != CFX_Face::kInvalidGlyphIndex && glyph != 0 &&
                         !font->UnicodeFromCharCode(code).IsEmpty();
    EXPECT_EQ(written, Covers(ranges, scalar)) << scalar;
    EXPECT_EQ(written, display_face->GetCharIndex(scalar) > 0) << scalar;
  }

  // The same bytes from another opening of the same file, by the hash alone:
  // the document is walked to find it.
  embedpdf_test::ScopedTestDocument again(
      embedpdf_test::LoadMemDocumentForTest(pdf.data(), pdf.size(), nullptr));
  ASSERT_TRUE(again);
  std::vector<uint8_t> rebuilt(length);
  ASSERT_EQ(length, EPDFDoc_GetFontDisplayProgramData(again.get(), display_hash,
                                                      rebuilt.data(), length));
  EXPECT_EQ(display, rebuilt);
}

}  // namespace

// A field whose /DA font is a simple font over a program that can author
// text writes new text with that program, through its own cmap: the font's
// WinAnsi encoding can't reach "Ω", the program has it.
TEST_F(EPDFFontEmbedderTest, SimpleFieldFontWritesThroughItsProgram) {
  std::vector<uint8_t> roboto = LoadRoboto();
  ASSERT_FALSE(roboto.empty());
  const std::string pdf = FormWithFieldFont(roboto, "FontFile2", nullptr,
                                            "Roboto-Regular", "TrueType");
  embedpdf_test::ScopedTestDocument doc(
      embedpdf_test::LoadMemDocumentForTest(pdf.data(), pdf.size(), nullptr));
  ASSERT_TRUE(doc);
  ScopedFPDFPage page(FPDF_LoadPage(doc.get(), 0));
  ASSERT_TRUE(page);
  ScopedFPDFAnnotation annot(FPDFPage_GetAnnot(page.get(), 0));
  ASSERT_TRUE(annot);
  const uint32_t field = EPDFAnnot_GetObjectNumber(annot.get());
  ASSERT_EQ(5u, field);

  EPDFDoc_ClearMissingCharacters(doc.get());
  ASSERT_TRUE(embedpdf_test::FillTextField(doc.get(), field, L"A\u03A9B"));
  ASSERT_TRUE(EPDFAnnot_GenerateFormFieldAP(annot.get()));
  EXPECT_EQ(0, EPDFDoc_CountMissingCharacters(doc.get()));
  // The appearance draws with the field's own program, the one /DR embeds.
  EXPECT_EQ(4u, AppearanceFontProgram(annot.get(),
                                      DefaultAppearanceFontName(annot.get())));
}

// A form's field font that is bare CFF, which a browser can't load, gets a
// display program it can.
TEST_F(EPDFFontEmbedderTest, BuildsADisplayProgramForABareCffFont) {
  std::vector<uint8_t> cff = LoadTestFont("fonts/foxit_fixed.cff");
  ASSERT_FALSE(cff.empty());
  ExpectDisplayProgramDrawsTheKeptFont(
      FormWithFieldFont(cff, "FontFile3", "Type1C", "FoxitFixed"),
      EPDF_FONT_FORMAT_CFF);
}

// So does one that is Type 1.
TEST_F(EPDFFontEmbedderTest, BuildsADisplayProgramForAType1Font) {
  std::vector<uint8_t> type1 =
      LoadThirdPartyFont("skia/resources/fonts/Roboto2-Regular.pfb");
  ASSERT_FALSE(type1.empty());
  ExpectDisplayProgramDrawsTheKeptFont(
      FormWithFieldFont(type1, "FontFile", nullptr, "Roboto2-Regular"),
      EPDF_FONT_FORMAT_TYPE1);
}

namespace {

// A simple font over FoxitFixed's bare CFF program, object 4: every character
// |width| wide, described by font descriptor |descriptor|.
std::string FoxitFixedFont(int width, int descriptor) {
  std::string widths;
  for (int code = 32; code <= 126; ++code) {
    widths += std::to_string(width) + " ";
  }
  return "<< /Type /Font /Subtype /Type1 /BaseFont /FoxitFixed /FirstChar 32 "
         "/LastChar 126 /Widths [" +
         widths + "] /Encoding /WinAnsiEncoding /FontDescriptor " +
         std::to_string(descriptor) + " 0 R >>";
}

constexpr char kFoxitFixedDescriptor[] =
    "<< /Type /FontDescriptor /FontName /FoxitFixed /Flags 32 /FontBBox [0 "
    "-250 1000 900] /ItalicAngle 0 /Ascent 900 /Descent -250 /CapHeight 700 "
    "/StemV 80 /FontFile3 4 0 R >>";

// A text field on page 3 whose /DA names |font_alias|.
std::string FoxitFixedField(const char* name,
                            const char* font_alias,
                            int bottom) {
  return std::string("<< /Type /Annot /Subtype /Widget /FT /Tx /T (") + name +
         ") /Rect [10 " + std::to_string(bottom) + " 200 " +
         std::to_string(bottom + 30) + "] /DA (/" + font_alias +
         " 12 Tf 0 g) /P 3 0 R >>";
}

// The advance of |c| in the OpenType font |program|, in font units, or -1.
int AdvanceOf(pdfium::span<const uint8_t> program, wchar_t c) {
  auto font = std::make_unique<CFX_Font>();
  if (!font->LoadFaceZeroFromSpan(program, /*force_vertical=*/false,
                                  /*object_tag=*/0)) {
    return -1;
  }
  RetainPtr<CFX_Face> face = font->GetFace();
  if (!face->SelectCharMap(fxge::FontEncoding::kUnicode)) {
    return -1;
  }
  const int glyph = face->GetCharIndex(c);
  if (glyph <= 0 || face->LoadGlyph(glyph, /*scale=*/false) != 0) {
    return -1;
  }
  return face->GetGlyphTTWidth(glyph);
}

}  // namespace

// Two font dictionaries that share one bare CFF program but give it other
// widths are two display programs: each draws at its own dictionary's
// advances, under a hash of its own. The program is still one stream. A field
// in either font resolves to the display program its own dictionary reads.
TEST_F(EPDFFontEmbedderTest,
       ADisplayProgramIsTheProgramAsItsDictionaryReadsIt) {
  std::vector<uint8_t> cff = LoadTestFont("fonts/foxit_fixed.cff");
  ASSERT_FALSE(cff.empty());
  const std::string pdf = MakePdf({
      "<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [9 0 R 10 0 R] "
      "/DR << /Font << /FNarrow 5 0 R /FWide 6 0 R >> >> >> >>",
      "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 300] /Annots [9 0 R 10 "
      "0 R] >>",
      Stream("/Subtype /Type1C", std::string(cff.begin(), cff.end())),
      FoxitFixedFont(600, 7),
      FoxitFixedFont(900, 8),
      kFoxitFixedDescriptor,
      kFoxitFixedDescriptor,
      FoxitFixedField("narrow", "FNarrow", 200),
      FoxitFixedField("wide", "FWide", 100),
  });
  embedpdf_test::ScopedTestDocument doc(
      embedpdf_test::LoadMemDocumentForTest(pdf.data(), pdf.size(), nullptr));
  ASSERT_TRUE(doc);

  EPDF_FONT_FACES faces = EPDFFontFaces_Load(doc.get());
  ASSERT_TRUE(faces);
  std::vector<std::vector<uint8_t>> display_hashes;
  std::vector<std::vector<uint8_t>> source_hashes;
  for (int face = 0; face < EPDFFontFaces_Count(faces); ++face) {
    for (int program = 0; program < EPDFFontFaces_CountPrograms(faces, face);
         ++program) {
      if (EPDFFontFaces_GetProgramFormat(faces, face, program) !=
          EPDF_FONT_FORMAT_CFF) {
        continue;
      }
      EXPECT_EQ(4u, EPDFFontFaces_GetProgramObjNum(faces, face, program));
      unsigned char hash[32] = {};
      ASSERT_TRUE(EPDFFontFaces_GetProgramHash(faces, face, program, hash));
      source_hashes.emplace_back(hash, hash + 32);
      ASSERT_TRUE(
          EPDFFontFaces_GetProgramDisplayHash(faces, face, program, hash));
      display_hashes.emplace_back(hash, hash + 32);
    }
  }
  EPDFFontFaces_Close(faces);
  ASSERT_EQ(2u, display_hashes.size());
  EXPECT_EQ(source_hashes[0], source_hashes[1]);
  EXPECT_NE(display_hashes[0], display_hashes[1]);

  // Each draws "A" at the advance its dictionary gives it, in walk order.
  const int expected_advance[] = {600, 900};
  for (size_t i = 0; i < 2; ++i) {
    const unsigned long length = EPDFDoc_GetFontDisplayProgramData(
        doc.get(), display_hashes[i].data(), nullptr, 0);
    ASSERT_GT(length, 0u);
    std::vector<uint8_t> display(length);
    ASSERT_EQ(length,
              EPDFDoc_GetFontDisplayProgramData(
                  doc.get(), display_hashes[i].data(), display.data(), length));
    const DataVector<uint8_t> hashed = CryptSha256Generate(display);
    EXPECT_EQ(display_hashes[i],
              std::vector<uint8_t>(hashed.begin(), hashed.end()));
    EXPECT_EQ(expected_advance[i], AdvanceOf(display, 'A')) << i;
    EXPECT_GT(EPDFDoc_GetFontDisplayProgramCoverage(
                  doc.get(), display_hashes[i].data(), nullptr, 0),
              0u);
  }

  // A hash no program has finds nothing.
  const unsigned char unknown[32] = {};
  EXPECT_EQ(0u,
            EPDFDoc_GetFontDisplayProgramData(doc.get(), unknown, nullptr, 0));

  // Each field draws its text in its own font: the same stream, read by its
  // own dictionary.
  ScopedFPDFPage page(FPDF_LoadPage(doc.get(), 0));
  ASSERT_TRUE(page);
  ScopedFPDFWideString text = GetFPDFWideString(L"Hello");
  ScopedFPDFWideString family = GetFPDFWideString(L"FoxitFixed");
  FPDF_WIDESTRING texts[] = {text.get()};
  FPDF_WIDESTRING families[] = {family.get()};
  const int weights[] = {400};
  const FPDF_BOOL italics[] = {false};
  const int programs[] = {0};
  for (int i = 0; i < 2; ++i) {
    ScopedFPDFAnnotation annot(FPDFPage_GetAnnot(page.get(), i));
    ASSERT_TRUE(annot);
    EPDF_FONT_RESOLUTION resolution = EPDFDoc_ResolveFonts(
        doc.get(), annot.get(), 1, texts, families, weights, italics, programs);
    ASSERT_TRUE(resolution);
    EXPECT_EQ(EPDF_FONT_SOURCE_DOCUMENT_FONT,
              EPDFFontResolution_GetSource(resolution, 0))
        << i;
    EXPECT_EQ(4u, EPDFFontResolution_GetProgramObjNum(resolution, 0)) << i;
    unsigned char hash[32] = {};
    ASSERT_TRUE(EPDFFontResolution_GetProgramDisplayHash(resolution, 0, hash))
        << i;
    EXPECT_EQ(display_hashes[i], std::vector<uint8_t>(hash, hash + 32)) << i;
    EPDFFontResolution_Close(resolution);
  }
}

namespace {

// What the font list says of a family's first program.
struct ListedProgram {
  unsigned long objnum = 0;
  std::vector<uint8_t> hash;
  std::vector<uint8_t> display_hash;

  bool operator==(const ListedProgram&) const = default;
};

ListedProgram ListedProgramOf(FPDF_DOCUMENT document,
                              const std::wstring& family) {
  ListedProgram listed;
  EPDF_FONT_FACES faces = EPDFFontFaces_Load(document);
  std::optional<FoundProgram> found = FindProgram(faces, family);
  if (found.has_value()) {
    listed.objnum =
        EPDFFontFaces_GetProgramObjNum(faces, found->face, found->program);
    unsigned char hash[32] = {};
    if (EPDFFontFaces_GetProgramHash(faces, found->face, found->program,
                                     hash)) {
      listed.hash.assign(hash, hash + 32);
    }
    if (EPDFFontFaces_GetProgramDisplayHash(faces, found->face, found->program,
                                            hash)) {
      listed.display_hash.assign(hash, hash + 32);
    }
  }
  EPDFFontFaces_Close(faces);
  return listed;
}

// The display program |display_hash| of |document|, or nothing.
std::vector<uint8_t> DisplayProgram(FPDF_DOCUMENT document,
                                    const std::vector<uint8_t>& display_hash) {
  const unsigned long length = EPDFDoc_GetFontDisplayProgramData(
      document, display_hash.data(), nullptr, 0);
  std::vector<uint8_t> program(length);
  if (length > 0) {
    EPDFDoc_GetFontDisplayProgramData(document, display_hash.data(),
                                      program.data(), length);
  }
  return program;
}

// What resolve says the first field on page 0 would draw |family| with.
struct ResolvedProgram {
  int source = -1;
  unsigned long objnum = 0;
  std::vector<uint8_t> display_hash;

  bool operator==(const ResolvedProgram&) const = default;
};

ResolvedProgram ResolveFirstField(FPDF_DOCUMENT document,
                                  const wchar_t* family_name) {
  ResolvedProgram resolved;
  ScopedFPDFPage page(FPDF_LoadPage(document, 0));
  ScopedFPDFAnnotation annot(page ? FPDFPage_GetAnnot(page.get(), 0) : nullptr);
  if (!annot) {
    return resolved;
  }
  ScopedFPDFWideString text = GetFPDFWideString(L"Hello");
  ScopedFPDFWideString family = GetFPDFWideString(family_name);
  FPDF_WIDESTRING texts[] = {text.get()};
  FPDF_WIDESTRING families[] = {family.get()};
  const int weights[] = {400};
  const FPDF_BOOL italics[] = {false};
  EPDF_FONT_RESOLUTION resolution = EPDFDoc_ResolveFonts(
      document, annot.get(), 1, texts, families, weights, italics, nullptr);
  if (!resolution) {
    return resolved;
  }
  resolved.source = EPDFFontResolution_GetSource(resolution, 0);
  resolved.objnum = EPDFFontResolution_GetProgramObjNum(resolution, 0);
  unsigned char hash[32] = {};
  if (EPDFFontResolution_GetProgramDisplayHash(resolution, 0, hash)) {
    resolved.display_hash.assign(hash, hash + 32);
  }
  EPDFFontResolution_Close(resolution);
  return resolved;
}

// Gives font |objnum| of |document| the width |width| for every character.
void SetWidths(FPDF_DOCUMENT document, uint32_t objnum, int width) {
  CPDF_Document* doc = CPDFDocumentFromFPDFDocument(document);
  RetainPtr<CPDF_Dictionary> font =
      ToDictionary(doc->GetMutableIndirectObject(objnum));
  ASSERT_TRUE(font);
  auto widths = font->SetNewFor<CPDF_Array>("Widths");
  for (int code = 32; code <= 126; ++code) {
    widths->AppendNew<CPDF_Number>(width);
  }
}

}  // namespace

// A font a write embeds on a layer reads the same once the layer is saved and
// reopened over its base, as a session reopens its saved changes: the same
// program, bytes and display program, and the field written in it resolves
// as it did. Without the registered font, the field resolves to the program
// the layer holds. Reading it there copies nothing into the layer.
TEST_F(EPDFFontEmbedderTest, AFontWrittenOnALayerReadsTheSameReopened) {
  ScopedRegisteredFonts scoped_fonts;
  std::vector<uint8_t> roboto = LoadRoboto();
  ASSERT_FALSE(roboto.empty());
  const EPDF_FONT_ID roboto_id = EPDFFont_RegisterMemFont64(
      "Roboto", /*weight=*/400, /*italic=*/0, roboto.data(), roboto.size());
  ASSERT_NE(0u, roboto_id);

  const std::string pdf = MakePdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 400 400] >>",
  });
  embedpdf_test::LayerFixture doc;
  ASSERT_TRUE(doc.OpenBytes(std::vector<uint8_t>(pdf.begin(), pdf.end())));
  ASSERT_TRUE(EPDFLayer_BeginTransaction(doc.layer));
  {
    ScopedFPDFPage page(FPDF_LoadPage(doc.layer, 0));
    ASSERT_TRUE(page);
    AddRegisteredFontField(page.get(), roboto_id, L"name", 320.0f, L"hello");
  }
  ASSERT_TRUE(EPDFLayer_CommitTransaction(doc.layer));
  const ListedProgram written = ListedProgramOf(doc.layer, L"Roboto");
  ASSERT_NE(0u, written.objnum);
  ASSERT_FALSE(written.display_hash.empty());
  const ResolvedProgram resolved = ResolveFirstField(doc.layer, L"Roboto");
  ASSERT_NE(-1, resolved.source);

  const std::vector<uint8_t> delta = doc.SaveDelta();
  ASSERT_FALSE(delta.empty());
  ASSERT_TRUE(doc.Reopen(delta));
  const unsigned long ingested = EPDFLayer_GetPromotedObjectCount(doc.layer);

  EXPECT_EQ(written, ListedProgramOf(doc.layer, L"Roboto"));
  std::vector<uint8_t> bytes(roboto.size());
  ASSERT_EQ(roboto.size(),
            EPDFDoc_GetFontProgramData(doc.layer, written.objnum, bytes.data(),
                                       bytes.size()));
  EXPECT_EQ(roboto, bytes);
  EXPECT_EQ(roboto, DisplayProgram(doc.layer, written.display_hash));
  EXPECT_EQ(resolved, ResolveFirstField(doc.layer, L"Roboto"));

  EPDFFont_ClearRegisteredFonts();
  const ResolvedProgram kept = ResolveFirstField(doc.layer, L"Roboto");
  EXPECT_EQ(EPDF_FONT_SOURCE_DOCUMENT_PROGRAM, kept.source);
  EXPECT_EQ(written.objnum, kept.objnum);
  EXPECT_EQ(written.display_hash, kept.display_hash);
  EXPECT_EQ(ingested, EPDFLayer_GetPromotedObjectCount(doc.layer));
}

// A write to a font's dictionary on a layer gives the font the display
// program its new dictionary reads, from a list during the write on; rolled
// back, the old one is back. Once no dictionary reads a display program, its
// hash finds nothing. Reading the fonts copies nothing into the layer.
TEST_F(EPDFFontEmbedderTest, AWriteToAFontsWidthsGivesItANewDisplayProgram) {
  std::vector<uint8_t> cff = LoadTestFont("fonts/foxit_fixed.cff");
  ASSERT_FALSE(cff.empty());
  const std::string pdf = MakePdf({
      "<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [7 0 R] /DR << "
      "/Font << /FFixed 5 0 R >> >> >> >>",
      "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 300] /Annots [7 0 R] "
      ">>",
      Stream("/Subtype /Type1C", std::string(cff.begin(), cff.end())),
      FoxitFixedFont(600, 6),
      kFoxitFixedDescriptor,
      FoxitFixedField("fixed", "FFixed", 200),
  });
  ScopedFPDFDocument layer = OpenLayerOver(pdf);
  ASSERT_TRUE(layer);

  const ListedProgram narrow = ListedProgramOf(layer.get(), L"FoxitFixed");
  ASSERT_EQ(4u, narrow.objnum);
  ASSERT_FALSE(narrow.display_hash.empty());
  EXPECT_EQ(600,
            AdvanceOf(DisplayProgram(layer.get(), narrow.display_hash), 'A'));
  EXPECT_EQ(narrow.display_hash,
            ResolveFirstField(layer.get(), L"FoxitFixed").display_hash);
  EXPECT_EQ(0ul, EPDFLayer_GetPromotedObjectCount(layer.get()));

  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  SetWidths(layer.get(), 5, 900);
  const ListedProgram during = ListedProgramOf(layer.get(), L"FoxitFixed");
  EXPECT_NE(narrow.display_hash, during.display_hash);
  ASSERT_TRUE(EPDFLayer_AbortTransaction(layer.get()));
  EXPECT_EQ(narrow, ListedProgramOf(layer.get(), L"FoxitFixed"));
  EXPECT_TRUE(DisplayProgram(layer.get(), during.display_hash).empty());

  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  SetWidths(layer.get(), 5, 900);
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  const ListedProgram wide = ListedProgramOf(layer.get(), L"FoxitFixed");
  EXPECT_EQ(narrow.objnum, wide.objnum);
  EXPECT_EQ(narrow.hash, wide.hash);
  ASSERT_FALSE(wide.display_hash.empty());
  EXPECT_NE(narrow.display_hash, wide.display_hash);
  EXPECT_EQ(900,
            AdvanceOf(DisplayProgram(layer.get(), wide.display_hash), 'A'));
  EXPECT_EQ(wide.display_hash,
            ResolveFirstField(layer.get(), L"FoxitFixed").display_hash);
  // No dictionary reads the program 600 wide any more.
  EXPECT_TRUE(DisplayProgram(layer.get(), narrow.display_hash).empty());
}

// A form field draws each cluster in the first font that has it: Hebrew
// typed into a Helvetica field comes from the fallback, in bidi order, under
// ActualText, and nothing is reported missing.
TEST_F(EPDFFontEmbedderTest, WidgetDrawsEachClusterInAFontThatHasIt) {
  ScopedRegisteredFonts scoped_fonts;
  std::vector<uint8_t> arimo =
      LoadThirdPartyFont("test_fonts/test_fonts/Arimo-Regular.ttf");
  ASSERT_FALSE(arimo.empty());
  const EPDF_FONT_ID arimo_id = EPDFFont_RegisterMemFont64(
      "Arimo", /*weight=*/400, /*italic=*/0, arimo.data(), arimo.size());
  ASSERT_NE(0u, arimo_id);
  ASSERT_TRUE(EPDFFont_AddFallbackFont(arimo_id, /*tier=*/0));

  ASSERT_TRUE(OpenDocumentFromMemory(EmptyPdf()));
  ScopedFPDFPage page(FPDFPage_New(document(), 0, 400, 400));
  ScopedFPDFAnnotation annot(
      EPDFPage_CreateAnnot(page.get(), FPDF_ANNOT_WIDGET));
  ASSERT_TRUE(annot);
  const FS_RECTF rect{50.0f, 300.0f, 350.0f, 270.0f};
  ASSERT_TRUE(FPDFAnnot_SetRect(annot.get(), &rect));
  ASSERT_TRUE(EPDFAnnot_SetDefaultAppearance(annot.get(), FPDF_FONT_HELVETICA,
                                             12.0f, 0, 0, 0));
  EPDFDoc_ClearMissingCharacters(document());
  AttachAndFill(annot.get(), L"hebrew", L"Hello \x05E9\x05DC\x05D5\x05DD 123");

  EXPECT_TRUE(AppearanceUsesRegisteredFont(annot.get(), arimo_id));
  const std::string stream = NormalAppearanceOf(annot.get());
  EXPECT_NE(std::string::npos,
            stream.find("/Span <</ActualText <FEFF05E905DC05D505DD>>> BDC"))
      << stream;
  // Left to right: the Latin, the digits, then the Hebrew.
  const size_t hello = stream.find("(Hello ) Tj");
  const size_t digits = stream.find("(123) Tj");
  const size_t hebrew = stream.find("/ActualText");
  ASSERT_NE(std::string::npos, hello) << stream;
  ASSERT_NE(std::string::npos, digits) << stream;
  EXPECT_LT(hello, digits);
  EXPECT_LT(digits, hebrew);
  EXPECT_EQ(0, EPDFDoc_CountMissingCharacters(document()));
}

// A character no font has is drawn with the last resort, as its box, and
// reported; a supplementary character stays whole.
TEST_F(EPDFFontEmbedderTest, WidgetDrawsWhatNoFontHasWithTheLastResort) {
  ScopedRegisteredFonts scoped_fonts;
  std::vector<uint8_t> box = GetFileContents(
      PathService::GetTestFilePath("fonts/last_resort.ttf").c_str());
  ASSERT_FALSE(box.empty());
  const EPDF_FONT_ID box_id = EPDFFont_RegisterMemFont64(
      "Last Resort", /*weight=*/400, /*italic=*/0, box.data(), box.size());
  ASSERT_NE(0u, box_id);
  ASSERT_TRUE(EPDFFont_SetLastResortFont(box_id));

  ASSERT_TRUE(OpenDocumentFromMemory(EmptyPdf()));
  ScopedFPDFPage page(FPDFPage_New(document(), 0, 400, 400));
  ScopedFPDFAnnotation annot(
      EPDFPage_CreateAnnot(page.get(), FPDF_ANNOT_WIDGET));
  ASSERT_TRUE(annot);
  const FS_RECTF rect{50.0f, 300.0f, 350.0f, 270.0f};
  ASSERT_TRUE(FPDFAnnot_SetRect(annot.get(), &rect));
  ASSERT_TRUE(EPDFAnnot_SetDefaultAppearance(annot.get(), FPDF_FONT_HELVETICA,
                                             12.0f, 0, 0, 0));
  EPDFDoc_ClearMissingCharacters(document());
  // As UTF-16 code units: the test's string helper writes one per wchar_t.
  AttachAndFill(annot.get(), L"boxes",
                L"A\x4E2D"
                L"B\xD83D\xDE00");

  EXPECT_TRUE(AppearanceUsesRegisteredFont(annot.get(), box_id));
  const std::string stream = NormalAppearanceOf(annot.get());
  EXPECT_NE(std::string::npos, stream.find("(A) Tj")) << stream;
  EXPECT_NE(std::string::npos, stream.find("(B) Tj")) << stream;
  EXPECT_NE(std::string::npos, stream.find("<FEFFD83DDE00>")) << stream;
  // UTF-16, as the report hands them out.
  EXPECT_EQ((std::vector<std::wstring>{L"\x4E2D", L"\xD83D\xDE00"}),
            MissingCharacters(document()));
}

// A password field writes stars and nothing else: not the value, and no
// ActualText that would carry it.
TEST_F(EPDFFontEmbedderTest, PasswordFieldWritesOnlyStars) {
  ASSERT_TRUE(OpenDocumentFromMemory(EmptyPdf()));
  ScopedFPDFPage page(FPDFPage_New(document(), 0, 400, 400));
  ScopedFPDFAnnotation annot(
      EPDFPage_CreateAnnot(page.get(), FPDF_ANNOT_WIDGET));
  ASSERT_TRUE(annot);
  const FS_RECTF rect{50.0f, 300.0f, 350.0f, 270.0f};
  ASSERT_TRUE(FPDFAnnot_SetRect(annot.get(), &rect));
  ASSERT_TRUE(EPDFAnnot_SetDefaultAppearance(annot.get(), FPDF_FONT_HELVETICA,
                                             12.0f, 0, 0, 0));
  ScopedFPDFWideString name = GetFPDFWideString(L"secret");
  const uint32_t field = EPDFForm_CreateField(
      document(), 4 /* EPDF_FORMFIELD_FAMILY_TEXT */, name.get(), 0);
  ASSERT_GT(field, 0u);
  ASSERT_TRUE(EPDFForm_AttachWidget(document(), field,
                                    EPDFAnnot_GetObjectNumber(annot.get()),
                                    nullptr, nullptr, 0));
  ASSERT_TRUE(EPDFForm_SetFieldFlags(document(), field, 1u << 13, 0));
  ASSERT_TRUE(embedpdf_test::FillTextField(document(), field, L"hunter2"));
  ASSERT_TRUE(EPDFAnnot_GenerateFormFieldAP(annot.get()));

  const std::string stream = NormalAppearanceOf(annot.get());
  EXPECT_NE(std::string::npos, stream.find("(*******) Tj")) << stream;
  EXPECT_EQ(std::string::npos, stream.find("hunter")) << stream;
  EXPECT_EQ(std::string::npos, stream.find("ActualText")) << stream;
}

namespace {

// One page holding two whole programs that describe themselves alike: neither
// font dictionary has /FontFamily or /FontWeight, and "Thin" isn't a weight
// the name is read for, so both are Mono, 400, upright. Object 5 is
// Mono-Regular's program (Roboto), object 8 Mono-Thin's (Arimo).
constexpr uint32_t kMonoRegular = 5;
constexpr uint32_t kMonoThin = 8;

std::string TwoProgramsDescribedAlike() {
  const std::vector<uint8_t> regular = LoadRoboto();
  const std::vector<uint8_t> thin =
      LoadThirdPartyFont("test_fonts/test_fonts/Arimo-Regular.ttf");
  auto program = [](const std::vector<uint8_t>& bytes) {
    return Stream("/Length1 " + std::to_string(bytes.size()),
                  std::string(bytes.begin(), bytes.end()));
  };
  auto descriptor = [](const std::string& name, uint32_t file) {
    return "<< /Type /FontDescriptor /FontName /" + name +
           " /Flags 32 /FontBBox [0 -300 1000 900] /ItalicAngle 0 /Ascent 900 "
           "/Descent -300 /CapHeight 700 /StemV 80 /FontFile2 " +
           std::to_string(file) + " 0 R >>";
  };
  auto font = [](const std::string& name, uint32_t descriptor) {
    return "<< /Type /Font /Subtype /TrueType /BaseFont /" + name +
           " /FirstChar 32 /LastChar 32 /Widths [250] /Encoding "
           "/WinAnsiEncoding /FontDescriptor " +
           std::to_string(descriptor) + " 0 R >>";
  };
  return MakePdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 400 400] /Contents 4 0 R "
      "/Resources << /Font << /F1 7 0 R /F2 10 0 R >> >> >>",
      Stream("BT /F1 12 Tf 40 300 Td ( ) Tj /F2 12 Tf ( ) Tj ET"),
      program(regular),
      descriptor("Mono-Regular", kMonoRegular),
      font("Mono-Regular", 6),
      program(thin),
      descriptor("Mono-Thin", kMonoThin),
      font("Mono-Thin", 9),
  });
}

// The programs of the Type 0 fonts |annot|'s appearance draws with.
std::vector<uint32_t> AppearanceFontPrograms(FPDF_ANNOTATION annot) {
  CPDF_AnnotContext* context = CPDFAnnotContextFromFPDFAnnotation(annot);
  RetainPtr<const CPDF_Dictionary> ap =
      context->GetAnnotDict()->GetDictFor("AP");
  RetainPtr<const CPDF_Stream> normal = ap ? ap->GetStreamFor("N") : nullptr;
  RetainPtr<const CPDF_Dictionary> resources =
      normal ? normal->GetDict()->GetDictFor("Resources") : nullptr;
  RetainPtr<const CPDF_Dictionary> fonts =
      resources ? resources->GetDictFor("Font") : nullptr;
  std::vector<uint32_t> programs;
  if (!fonts) {
    return programs;
  }
  CPDF_DictionaryLocker locker(fonts);
  for (const auto& [alias, value] : locker) {
    const uint32_t program = AppearanceFontProgram(annot, alias);
    if (program != 0) {
      programs.push_back(program);
    }
  }
  std::ranges::sort(programs);
  return programs;
}

}  // namespace

// A run can name the program a write would use: two programs that describe
// themselves alike are one face to their family, never to their program.
TEST_F(EPDFFontEmbedderTest, ResolvesTheProgramARunNames) {
  ScopedRegisteredFonts scoped_fonts;
  const std::string pdf = TwoProgramsDescribedAlike();
  embedpdf_test::ScopedTestDocument doc(
      embedpdf_test::LoadMemDocumentForTest(pdf.data(), pdf.size(), nullptr));
  ASSERT_TRUE(doc);
  ScopedFPDFWideString text = GetFPDFWideString(L"Hello");
  ScopedFPDFWideString family = GetFPDFWideString(L"Mono");
  FPDF_WIDESTRING texts[] = {text.get(), text.get()};
  FPDF_WIDESTRING families[] = {family.get(), family.get()};
  const int weights[] = {400, 400};
  const FPDF_BOOL italics[] = {false, false};
  const int programs[] = {0, static_cast<int>(kMonoThin)};

  EPDF_FONT_RESOLUTION resolution = EPDFDoc_ResolveFonts(
      doc.get(), nullptr, 2, texts, families, weights, italics, programs);
  ASSERT_TRUE(resolution);
  // By its family, the first of the two the document holds.
  EXPECT_EQ(EPDF_FONT_SOURCE_DOCUMENT_PROGRAM,
            EPDFFontResolution_GetSource(resolution, 0));
  EXPECT_EQ(kMonoRegular, EPDFFontResolution_GetProgramObjNum(resolution, 0));
  // By its program, the one named.
  EXPECT_EQ(EPDF_FONT_SOURCE_DOCUMENT_PROGRAM,
            EPDFFontResolution_GetSource(resolution, 1));
  EXPECT_EQ(kMonoThin, EPDFFontResolution_GetProgramObjNum(resolution, 1));
  EPDFFontResolution_Close(resolution);
}

// A rich text body that names its program draws with it and writes it as the
// /DA font; a run that restates the body's face keeps it, and a run in
// another face finds that face by its family.
TEST_F(EPDFFontEmbedderTest, RichTextDrawsTheProgramItsStyleNames) {
  ScopedRegisteredFonts scoped_fonts;
  const std::string pdf = TwoProgramsDescribedAlike();
  embedpdf_test::ScopedTestDocument doc(
      embedpdf_test::LoadMemDocumentForTest(pdf.data(), pdf.size(), nullptr));
  ASSERT_TRUE(doc);
  ScopedFPDFPage page(FPDF_LoadPage(doc.get(), 0));
  ASSERT_TRUE(page);
  auto box = [&](const std::string& json) {
    ScopedFPDFAnnotation annot(
        FPDFPage_CreateAnnot(page.get(), FPDF_ANNOT_FREETEXT));
    const FS_RECTF rect{50.0f, 320.0f, 350.0f, 250.0f};
    EXPECT_TRUE(FPDFAnnot_SetRect(annot.get(), &rect));
    EXPECT_TRUE(EPDFAnnot_SetRichTextJSON(annot.get(), json.c_str()));
    return annot;
  };
  const std::string mono =
      "\"family\":\"Mono\",\"weight\":400,\"italic\":false";

  // First, while the document holds only its own two: by the family, the
  // first of them (a write adds its /DR entry, which a later one finds first).
  ScopedFPDFAnnotation by_family =
      box("{\"body\":{" + mono +
          "},\"paragraphs\":[{\"runs\":[{\"text\":\"Hello\"}]}]}");
  EXPECT_EQ(kMonoRegular,
            AppearanceFontProgram(by_family.get(),
                                  DefaultAppearanceFontName(by_family.get())));

  ScopedFPDFAnnotation named = box(
      "{\"body\":{" + mono +
      ",\"program\":8},\"paragraphs\":[{\"runs\":[{\"text\":\"Hello\"}]}]}");
  EXPECT_EQ(kMonoThin,
            AppearanceFontProgram(named.get(),
                                  DefaultAppearanceFontName(named.get())));

  ScopedFPDFAnnotation runs =
      box("{\"body\":{" + mono +
          ",\"program\":8},\"paragraphs\":[{\"runs\":[{\"text\":\"A\"},"
          "{\"text\":\"B\",\"style\":{\"family\":\"Mono\"}},"
          "{\"text\":\"C\",\"style\":{\"family\":\"Helvetica\"}}]}]}");
  // Only Mono-Thin among the programs: "B" restates the body's face, and
  // "C" draws in Helvetica.
  EXPECT_EQ(std::vector<uint32_t>{kMonoThin},
            AppearanceFontPrograms(runs.get()));
  EXPECT_NE(std::string::npos, NormalAppearanceOf(runs.get()).find("/Helv"));
}
