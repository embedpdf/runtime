// Copyright 2026 CloudPDF LTD
// SPDX-License-Identifier: Apache-2.0

// Captures and their imports (public/epdf_capture.h). A delete captures the
// layer's versions of what it removes; an import puts them back at the same
// numbers, positions and links, also after the layer was saved and reopened
// in between, which drops everything the delete left behind. An import never
// replaces a version the layer holds, and never copies the uploaded file's
// originals.

#include <stdint.h>

#include <list>
#include <string>
#include <vector>

#include "core/fpdfapi/page/cpdf_annotcontext.h"
#include "core/fpdfapi/parser/cpdf_array.h"
#include "core/fpdfapi/parser/cpdf_dictionary.h"
#include "core/fpdfapi/parser/cpdf_document.h"
#include "core/fpdfapi/parser/cpdf_document_view_scope.h"
#include "core/fpdfapi/parser/cpdf_layer_document.h"
#include "core/fpdfapi/parser/cpdf_name.h"
#include "core/fpdfapi/parser/cpdf_number.h"
#include "core/fpdfapi/parser/cpdf_reference.h"
#include "core/fpdfapi/parser/cpdf_stream.h"
#include "core/fpdfapi/parser/cpdf_stream_acc.h"
#include "core/fpdfapi/parser/cpdf_string.h"
#include "fpdfsdk/cpdfsdk_helpers.h"
#include "fpdfsdk/epdf_edit_test_util.h"
#include "public/cpp/fpdf_scopers.h"
#include "public/epdf_annot.h"
#include "public/epdf_attachment.h"
#include "public/epdf_capture.h"
#include "public/epdf_edit.h"
#include "public/epdf_form.h"
#include "public/epdf_layer.h"
#include "public/epdf_named_pages.h"
#include "public/epdf_outline.h"
#include "public/epdf_save.h"
#include "public/epdf_view.h"
#include "public/fpdf_annot.h"
#include "public/fpdf_attachment.h"
#include "public/fpdf_edit.h"
#include "public/fpdf_save.h"
#include "public/fpdf_transformpage.h"
#include "public/fpdfview.h"
#include "testing/embedder_test.h"
#include "testing/embedpdf_layer_mode.h"
#include "testing/fx_string_testhelpers.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"

using testing::ElementsAre;

namespace {

constexpr unsigned long kRaised = 40;

// The objects of the document below.
constexpr uint32_t kFileSquare = 5;
constexpr uint32_t kFileNote = 6;
constexpr uint32_t kFilePopup = 7;
constexpr uint32_t kFileReply = 8;
constexpr uint32_t kMergedField = 9;
constexpr uint32_t kFileSquareAp = 10;
constexpr uint32_t kGroupField = 12;
constexpr uint32_t kChildField = 13;
constexpr uint32_t kChildWidget = 14;

// Two pages and a form. The first page holds, from the file: a blue square
// with an appearance (5, its stream 10), a note (6) with its popup (7) and a
// reply to it (8), a merged text field and widget `name` (9), and the widget
// (14) of `group.child` (13), the only kid of `group` (12). The second page
// is empty.
std::string MakeDocument() {
  return MakePdf({
      "<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [9 0 R 12 0 R] "
      "/DA (/Helv 0 Tf 0 g) /DR << /Font << /Helv << /Type /Font "
      "/Subtype /Type1 /BaseFont /Helvetica >> >> >> >> >>",
      "<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 300] /Contents 11 0 R "
      "/Resources << >> /Annots [5 0 R 6 0 R 7 0 R 8 0 R 9 0 R 14 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 300] /Contents 11 0 R "
      "/Resources << >> >>",
      "<< /Type /Annot /Subtype /Square /Rect [20 200 80 260] /C [0 0 1] "
      "/P 3 0 R /AP << /N 10 0 R >> >>",
      "<< /Type /Annot /Subtype /Text /Rect [120 220 140 240] /Contents (Note) "
      "/T (Ann) /Popup 7 0 R /P 3 0 R >>",
      "<< /Type /Annot /Subtype /Popup /Rect [150 180 250 240] /Parent 6 0 R "
      "/P 3 0 R >>",
      "<< /Type /Annot /Subtype /Text /Rect [120 220 140 240] "
      "/Contents (Reply) /T (Bea) /IRT 6 0 R /P 3 0 R >>",
      "<< /Type /Annot /Subtype /Widget /FT /Tx /T (name) /V (Ann) "
      "/Rect [20 20 180 44] /P 3 0 R >>",
      "<< /Type /XObject /Subtype /Form /BBox [0 0 60 60] /Length 23 >>\n"
      "stream\n0 0 1 rg 0 0 60 60 re f\nendstream",
      Stream(""),
      "<< /T (group) /Kids [13 0 R] >>",
      "<< /T (child) /FT /Tx /Parent 12 0 R /Kids [14 0 R] >>",
      "<< /Type /Annot /Subtype /Widget /Parent 13 0 R /Rect [20 60 180 84] "
      "/P 3 0 R >>",
  });
}

CPDF_LayerDocument* LayerOf(FPDF_DOCUMENT doc) {
  return CPDF_LayerDocument::FromDocument(CPDFDocumentFromFPDFDocument(doc));
}

// The object numbers |array| refers to, in order.
std::vector<uint32_t> RefsIn(const CPDF_Array* array) {
  std::vector<uint32_t> refs;
  for (size_t i = 0; array && i < array->size(); ++i) {
    RetainPtr<const CPDF_Object> entry = array->GetObjectAt(i);
    const CPDF_Reference* ref = ToReference(entry.Get());
    refs.push_back(ref ? ref->GetRefObjNum() : 0);
  }
  return refs;
}

// Page |page_index|'s /Annots.
std::vector<uint32_t> Annots(FPDF_DOCUMENT doc, int page_index) {
  CPDF_Document* pdf = CPDFDocumentFromFPDFDocument(doc);
  CPDF_DocumentViewScope view(pdf);
  RetainPtr<const CPDF_Dictionary> page = pdf->GetPageDictionary(page_index);
  return RefsIn(page->GetArrayFor("Annots").Get());
}

// The dictionary |objnum| as the document reads it, or null.
RetainPtr<const CPDF_Dictionary> DictOf(FPDF_DOCUMENT doc, uint32_t objnum) {
  CPDF_Document* pdf = CPDFDocumentFromFPDFDocument(doc);
  CPDF_DocumentViewScope view(pdf);
  return ToDictionary(pdf->GetOrParseIndirectObject(objnum));
}

// The object number |objnum| refers to under |key|, or 0.
uint32_t RefOf(FPDF_DOCUMENT doc, uint32_t objnum, const char* key) {
  RetainPtr<const CPDF_Dictionary> dict = DictOf(doc, objnum);
  RetainPtr<const CPDF_Object> value = dict ? dict->GetObjectFor(key) : nullptr;
  const CPDF_Reference* ref = ToReference(value.Get());
  return ref ? ref->GetRefObjNum() : 0;
}

// The normal appearance stream of the annotation |objnum|, or 0.
uint32_t NormalAppearanceOf(FPDF_DOCUMENT doc, uint32_t objnum) {
  RetainPtr<const CPDF_Dictionary> dict = DictOf(doc, objnum);
  RetainPtr<const CPDF_Dictionary> ap = dict ? dict->GetDictFor("AP") : nullptr;
  RetainPtr<const CPDF_Object> normal = ap ? ap->GetObjectFor("N") : nullptr;
  const CPDF_Reference* ref = ToReference(normal.Get());
  return ref ? ref->GetRefObjNum() : 0;
}

// A stream's bytes as stored, still encoded.
std::string RawBytesOf(FPDF_DOCUMENT doc, uint32_t objnum) {
  CPDF_Document* pdf = CPDFDocumentFromFPDFDocument(doc);
  CPDF_DocumentViewScope view(pdf);
  RetainPtr<const CPDF_Stream> stream =
      ToStream(pdf->GetOrParseIndirectObject(objnum));
  if (!stream) {
    return std::string();
  }
  auto acc = pdfium::MakeRetain<CPDF_StreamAcc>(stream);
  acc->LoadAllDataRaw();
  const ByteStringView bytes(acc->GetSpan());
  return std::string(bytes.unterminated_c_str(), bytes.GetLength());
}

// The colour /C of the annotation |objnum|, as "r g b".
std::string ColorOf(FPDF_DOCUMENT doc, uint32_t objnum) {
  RetainPtr<const CPDF_Dictionary> dict = DictOf(doc, objnum);
  RetainPtr<const CPDF_Array> color = dict ? dict->GetArrayFor("C") : nullptr;
  std::string out;
  for (size_t i = 0; color && i < color->size(); ++i) {
    out += (i ? " " : "") + std::to_string(color->GetFloatAt(i));
  }
  return out;
}

// The bytes of an owned buffer, released.
std::vector<uint8_t> Take(void* buffer, unsigned long size) {
  std::vector<uint8_t> bytes;
  if (buffer) {
    const uint8_t* data = static_cast<const uint8_t*>(buffer);
    // SAFETY: the export reported |size| bytes.
    bytes.assign(data, UNSAFE_BUFFERS(data + size));
    EPDF_FreeBuffer(buffer);
  }
  return bytes;
}

std::vector<uint8_t> ExportAnnots(FPDF_DOCUMENT doc,
                                  int page_index,
                                  std::vector<int> indexes) {
  unsigned long size = 0;
  void* buffer = EPDFPage_ExportAnnotsRawToOwnedBuffer(
      doc, page_index, indexes.data(), static_cast<int>(indexes.size()), &size);
  return Take(buffer, size);
}

bool ImportAnnots(FPDF_DOCUMENT doc,
                  int page_index,
                  const std::vector<uint8_t>& capture) {
  return EPDFPage_ImportAnnotsRaw(doc, page_index, capture.data(),
                                  static_cast<unsigned long>(capture.size()));
}

std::vector<uint8_t> ExportDict(FPDF_DOCUMENT doc,
                                uint32_t objnum,
                                const char* deep_keys) {
  unsigned long size = 0;
  void* buffer =
      EPDFDoc_ExportDictRawToOwnedBuffer(doc, objnum, deep_keys, &size);
  return Take(buffer, size);
}

std::vector<uint8_t> CanonicalDict(FPDF_DOCUMENT doc,
                                   uint32_t objnum,
                                   const char* deep_keys,
                                   const char* skip_keys) {
  unsigned long size = 0;
  void* buffer = EPDFDoc_ExportDictCanonicalToOwnedBuffer(
      doc, objnum, deep_keys, skip_keys, &size);
  return Take(buffer, size);
}

std::vector<uint8_t> FilteredDict(FPDF_DOCUMENT doc,
                                  uint32_t objnum,
                                  const char* metadata_keys,
                                  const char* deep_keys = nullptr,
                                  const char* skip_keys = nullptr) {
  unsigned long size = 0;
  void* buffer = EPDFDoc_ExportDictCanonicalToOwnedBufferEx(
      doc, objnum, deep_keys, skip_keys, metadata_keys, &size);
  return Take(buffer, size);
}

std::vector<uint8_t> UndoGuard(FPDF_DOCUMENT doc,
                               uint32_t objnum,
                               const char* deep_keys = nullptr,
                               const char* skip_keys = nullptr) {
  return FilteredDict(doc, objnum, "UpdatedBy", deep_keys, skip_keys);
}

bool ImportDict(FPDF_DOCUMENT doc, const std::vector<uint8_t>& capture) {
  return EPDFDoc_ImportDictRaw(doc, capture.data(),
                               static_cast<unsigned long>(capture.size()));
}

std::vector<uint8_t> ExportField(FPDF_DOCUMENT doc, uint32_t field_objnum) {
  unsigned long size = 0;
  void* buffer = EPDFForm_ExportFieldRawToOwnedBuffer(doc, field_objnum, &size);
  return Take(buffer, size);
}

bool ImportField(FPDF_DOCUMENT doc, const std::vector<uint8_t>& capture) {
  return EPDFForm_ImportFieldRaw(doc, capture.data(),
                                 static_cast<unsigned long>(capture.size()));
}

// A new form XObject drawing |content|, in the open transaction.
uint32_t NewAppearance(FPDF_DOCUMENT doc, const std::string& content) {
  CPDF_Document* pdf = CPDFDocumentFromFPDFDocument(doc);
  auto dict = pdfium::MakeRetain<CPDF_Dictionary>();
  dict->SetNewFor<CPDF_Name>("Type", "XObject");
  dict->SetNewFor<CPDF_Name>("Subtype", "Form");
  RetainPtr<CPDF_Stream> stream = pdf->NewIndirect<CPDF_Stream>(dict);
  stream->SetData(ByteStringView(content.c_str()).unsigned_span());
  return stream->GetObjNum();
}

// The annotation |objnum|'s dictionary, ready to write.
RetainPtr<CPDF_Dictionary> WritableDict(FPDF_DOCUMENT doc, uint32_t objnum) {
  CPDF_Document* pdf = CPDFDocumentFromFPDFDocument(doc);
  CPDF_DocumentViewScope view(pdf);
  return ToDictionary(pdf->GetMutableIndirectObject(objnum));
}

// Gives the annotation |objnum| the colour |r g b| and a new appearance.
uint32_t Recolor(FPDF_DOCUMENT doc,
                 uint32_t objnum,
                 float r,
                 float g,
                 float b) {
  const uint32_t appearance = NewAppearance(doc, "1 0 0 rg 0 0 60 60 re f");
  RetainPtr<CPDF_Dictionary> dict = WritableDict(doc, objnum);
  auto color = dict->SetNewFor<CPDF_Array>("C");
  color->AppendNew<CPDF_Number>(r);
  color->AppendNew<CPDF_Number>(g);
  color->AppendNew<CPDF_Number>(b);
  auto ap = dict->SetNewFor<CPDF_Dictionary>("AP");
  ap->SetNewFor<CPDF_Reference>("N", CPDFDocumentFromFPDFDocument(doc),
                                appearance);
  return appearance;
}

// Creates a square at |objnum| on page |page_index| with an appearance.
// Returns the appearance's object number.
uint32_t CreateSquare(FPDF_DOCUMENT doc, int page_index, uint32_t objnum) {
  ScopedFPDFAnnotation annot(
      EPDFPage_CreateAnnotRaw(doc, page_index, FPDF_ANNOT_SQUARE, objnum));
  if (!annot) {
    return 0;
  }
  return Recolor(doc, objnum, 0, 1, 0);
}

// Writes |text| as the text field |field_objnum|'s value and draws its
// widgets again, as a value write does.
bool Fill(FPDF_DOCUMENT doc, uint32_t field_objnum, const std::wstring& text) {
  ScopedFPDFWideString value = GetFPDFWideString(text);
  FPDF_WIDESTRING values[] = {value.get()};
  return EPDFForm_SetFieldValue(doc, field_objnum, EPDF_FORM_VALUE_SCALAR,
                                values, 1) &&
         EPDFForm_RedrawFieldWidgets(doc, field_objnum, nullptr, 0, nullptr);
}

// The objects of the document of pages below.
constexpr uint32_t kPageTree = 2;
constexpr uint32_t kCover = 3;
constexpr uint32_t kIntro = 4;
constexpr uint32_t kBody = 5;
constexpr uint32_t kCoverLink = 8;
constexpr uint32_t kIntroSquare = 9;
constexpr uint32_t kSignField = 10;
constexpr uint32_t kSignWidget = 11;

// Three pages, two of them named. The cover (3) links to the body; the
// intro (4) holds a blue square (9, its appearance 12), and nothing points at
// it but the page tree and its name; the body (5) holds the widget (11) of the
// field `sign` (10).
std::string MakePagesDocument() {
  return MakePdf({
      "<< /Type /Catalog /Pages 2 0 R /Names << /Pages << /Names [(Cover) 3 0 "
      "R (Intro) 4 0 R] >> >> /AcroForm << /Fields [10 0 R] >> >>",
      "<< /Type /Pages /Kids [3 0 R 4 0 R 5 0 R] /Count 3 >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 300] /Contents 6 0 R "
      "/Resources << >> /Annots [8 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 300] /Contents 7 0 R "
      "/Resources << >> /Annots [9 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 300] /Contents 6 0 R "
      "/Resources << >> /Annots [11 0 R] >>",
      Stream("0 0 1 rg 0 0 10 10 re f"),
      Stream("1 0 0 rg 0 0 20 20 re f"),
      "<< /Type /Annot /Subtype /Link /Rect [10 10 50 50] /P 3 0 R "
      "/Dest [5 0 R /Fit] >>",
      "<< /Type /Annot /Subtype /Square /Rect [20 200 80 260] /C [0 0 1] "
      "/P 4 0 R /AP << /N 12 0 R >> >>",
      "<< /T (sign) /FT /Tx /Kids [11 0 R] >>",
      "<< /Type /Annot /Subtype /Widget /Parent 10 0 R /Rect [20 20 180 44] "
      "/P 5 0 R >>",
      "<< /Type /XObject /Subtype /Form /BBox [0 0 60 60] /Length 23 >>\n"
      "stream\n0 0 1 rg 0 0 60 60 re f\nendstream",
  });
}

// The pages of |doc| by object number, in page order.
std::vector<uint32_t> PageOrder(FPDF_DOCUMENT doc) {
  std::vector<uint32_t> pages;
  for (int i = 0; i < FPDF_GetPageCount(doc); ++i) {
    pages.push_back(EPDFDoc_GetPageObjectNumberByIndex(doc, i));
  }
  return pages;
}

// The /Names /Pages registrations of |doc|, as "key=page", in tree order.
std::vector<std::wstring> NamedPages(FPDF_DOCUMENT doc) {
  std::vector<std::wstring> entries;
  const int count = EPDFDoc_GetNamedPageCount(doc, EPDF_NAMED_PAGE_TREE_PAGES);
  for (int i = 0; i < count; ++i) {
    const unsigned long length = EPDFDoc_GetNamedPageAt(
        doc, EPDF_NAMED_PAGE_TREE_PAGES, i, nullptr, 0, nullptr, nullptr);
    std::vector<FPDF_WCHAR> buffer = GetFPDFWideStringBuffer(length);
    unsigned int page = 0;
    EPDFDoc_GetNamedPageAt(doc, EPDF_NAMED_PAGE_TREE_PAGES, i, buffer.data(),
                           length, &page, nullptr);
    entries.push_back(GetPlatformWString(buffer.data()) + L"=" +
                      std::to_wstring(page));
  }
  return entries;
}

// Whether |capture| holds the object |objnum|.
bool HoldsObject(const std::vector<uint8_t>& capture, uint32_t objnum) {
  const std::string text(capture.begin(), capture.end());
  return text.find("\n" + std::to_string(objnum) + " 0 obj\n") !=
         std::string::npos;
}

std::vector<uint8_t> ExportPage(FPDF_DOCUMENT doc, uint32_t page_objnum) {
  unsigned long size = 0;
  void* buffer = EPDFPage_ExportRawToOwnedBuffer(doc, page_objnum, &size);
  return Take(buffer, size);
}

bool ImportPage(FPDF_DOCUMENT doc, const std::vector<uint8_t>& capture) {
  return EPDFPage_ImportRaw(doc, capture.data(),
                            static_cast<unsigned long>(capture.size()));
}

}  // namespace

class EPDFCaptureEmbedderTest : public EmbedderTest {
 protected:
  void SetUp() override {
    EmbedderTest::SetUp();
    input_ = MakeDocument();
    base_ = EPDF_LoadMemBaseDocument(input_.data(), input_.size(), nullptr);
    ASSERT_TRUE(base_);
  }

  void TearDown() override {
    EPDF_ReleaseBaseDocument(base_);
    EmbedderTest::TearDown();
  }

  ScopedFPDFDocument OpenLayer() {
    ScopedFPDFDocument layer(
        EPDFLayer_OpenLayer(base_, nullptr, nullptr, nullptr));
    if (layer && !EPDFLayer_RaiseLastObjectNumber(layer.get(), kRaised)) {
      return nullptr;
    }
    return layer;
  }

  // The layer saved and opened again: what nothing reaches is gone.
  ScopedFPDFDocument Reopen(FPDF_DOCUMENT layer) {
    ClearString();
    EXPECT_TRUE(EPDFLayer_SaveLayerArtifact(layer, this, nullptr));
    artifact_ = GetString();
    FPDF_FILEACCESS access = {};
    access.m_FileLen = artifact_.size();
    access.m_GetBlock = GetBlockFromString;
    access.m_Param = &artifact_;
    EPDFLayerOpenStatus status = EPDFLayerOpenStatus_kOpenFailed;
    ScopedFPDFDocument reopened(
        EPDFLayer_OpenLayerArtifact(base_, &access, nullptr, &status));
    EXPECT_EQ(EPDFLayerOpenStatus_kSuccess, status);
    return reopened;
  }

  std::string input_;
  std::string artifact_;
  EPDF_BASE_DOCUMENT base_ = nullptr;
};

// Layer-made annotations come back at their numbers and positions, their
// appearance with them, also when a save and reopen dropped everything the
// delete left behind.
TEST_F(EPDFCaptureEmbedderTest, DeletedLayerAnnotationsComeBack) {
  for (bool reopen : {false, true}) {
    SCOPED_TRACE(reopen ? "reopened between delete and import"
                        : "same session");
    ScopedFPDFDocument layer = OpenLayer();
    ASSERT_TRUE(layer);
    ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
    const uint32_t first_ap = CreateSquare(layer.get(), 1, 20);
    const uint32_t second_ap = CreateSquare(layer.get(), 1, 21);
    ASSERT_TRUE(first_ap && second_ap);
    ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
    const std::string first_bytes = RawBytesOf(layer.get(), first_ap);

    ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
    const std::vector<uint8_t> capture = ExportAnnots(layer.get(), 1, {0});
    ASSERT_FALSE(capture.empty());
    ASSERT_TRUE(EPDFPage_RemoveAnnotRaw(layer.get(), 1, 0));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
    EXPECT_THAT(Annots(layer.get(), 1), ElementsAre(21));
    EXPECT_FALSE(DictOf(layer.get(), 20));

    ScopedFPDFDocument target = reopen ? Reopen(layer.get()) : std::move(layer);
    ASSERT_TRUE(target);
    if (reopen) {
      EXPECT_TRUE(RawBytesOf(target.get(), first_ap).empty());
    }
    ASSERT_TRUE(EPDFLayer_BeginTransaction(target.get()));
    ASSERT_TRUE(ImportAnnots(target.get(), 1, capture));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(target.get()));
    EXPECT_THAT(Annots(target.get(), 1), ElementsAre(20, 21));
    EXPECT_EQ(first_ap, NormalAppearanceOf(target.get(), 20));
    EXPECT_EQ(first_bytes, RawBytesOf(target.get(), first_ap));
    EXPECT_EQ("0.000000 1.000000 0.000000", ColorOf(target.get(), 20));
  }
}

// A note from the file goes with its popup and its reply, and comes back
// with them, in place and linked. None was edited, so each comes back as the
// file's original: the capture holds no copy, and the layer no version.
TEST_F(EPDFCaptureEmbedderTest, FileAnnotationsComeBackAsTheOriginals) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const std::vector<uint8_t> capture = ExportAnnots(layer.get(), 0, {1, 2, 3});
  ASSERT_FALSE(capture.empty());
  const std::string text(capture.begin(), capture.end());
  EXPECT_EQ(std::string::npos, text.find(" obj"));
  for (int index : {3, 2, 1}) {
    ASSERT_TRUE(EPDFPage_RemoveAnnotRaw(layer.get(), 0, index));
  }
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  EXPECT_THAT(Annots(layer.get(), 0),
              ElementsAre(kFileSquare, kMergedField, kChildWidget));

  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(ImportAnnots(layer.get(), 0, capture));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  EXPECT_THAT(Annots(layer.get(), 0),
              ElementsAre(kFileSquare, kFileNote, kFilePopup, kFileReply,
                          kMergedField, kChildWidget));
  EXPECT_EQ(kFilePopup, RefOf(layer.get(), kFileNote, "Popup"));
  EXPECT_EQ(kFileNote, RefOf(layer.get(), kFilePopup, "Parent"));
  EXPECT_EQ(kFileNote, RefOf(layer.get(), kFileReply, "IRT"));
  for (uint32_t objnum : {kFileNote, kFilePopup, kFileReply}) {
    EXPECT_FALSE(LayerOf(layer.get())->FindLayerVersion(objnum));
  }
}

// The review's case: a square from the file, recoloured by the layer with a
// new appearance, then deleted. The import brings back the edit and its
// appearance over the original, after a save and reopen too.
TEST_F(EPDFCaptureEmbedderTest, EditedFileAnnotationComesBackWithItsEdits) {
  for (bool reopen : {false, true}) {
    SCOPED_TRACE(reopen ? "reopened between delete and import"
                        : "same session");
    ScopedFPDFDocument layer = OpenLayer();
    ASSERT_TRUE(layer);
    ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
    const uint32_t appearance = Recolor(layer.get(), kFileSquare, 1, 0, 0);
    ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
    const std::string bytes = RawBytesOf(layer.get(), appearance);

    ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
    const std::vector<uint8_t> capture = ExportAnnots(layer.get(), 0, {0});
    ASSERT_TRUE(EPDFPage_RemoveAnnotRaw(layer.get(), 0, 0));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
    // The layer stopped referencing the square; the original shows through.
    EXPECT_EQ("0.000000 0.000000 1.000000", ColorOf(layer.get(), kFileSquare));

    ScopedFPDFDocument target = reopen ? Reopen(layer.get()) : std::move(layer);
    ASSERT_TRUE(target);
    ASSERT_TRUE(EPDFLayer_BeginTransaction(target.get()));
    ASSERT_TRUE(ImportAnnots(target.get(), 0, capture));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(target.get()));
    EXPECT_EQ(kFileSquare, Annots(target.get(), 0)[0]);
    EXPECT_EQ("1.000000 0.000000 0.000000", ColorOf(target.get(), kFileSquare));
    EXPECT_EQ(appearance, NormalAppearanceOf(target.get(), kFileSquare));
    EXPECT_EQ(bytes, RawBytesOf(target.get(), appearance));
    // The file's original appearance is untouched and was never copied.
    EXPECT_FALSE(LayerOf(target.get())->FindLayerVersion(kFileSquareAp));
  }
}

// An object two annotations share, held by the layer and changed after the
// delete, keeps its newer version: the import never replaces what the layer
// holds, and doesn't copy it again.
TEST_F(EPDFCaptureEmbedderTest, ImportNeverReplacesAVersionTheLayerHolds) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const uint32_t shared = NewAppearance(layer.get(), "0 0 1 rg 0 0 9 9 re f");
  for (uint32_t objnum : {20u, 21u}) {
    ScopedFPDFAnnotation annot(
        EPDFPage_CreateAnnotRaw(layer.get(), 1, FPDF_ANNOT_SQUARE, objnum));
    ASSERT_TRUE(annot);
    auto ap =
        WritableDict(layer.get(), objnum)->SetNewFor<CPDF_Dictionary>("AP");
    ap->SetNewFor<CPDF_Reference>(
        "N", CPDFDocumentFromFPDFDocument(layer.get()), shared);
  }
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));

  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const std::vector<uint8_t> capture = ExportAnnots(layer.get(), 1, {0});
  ASSERT_TRUE(EPDFPage_RemoveAnnotRaw(layer.get(), 1, 0));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));

  // The other annotation's use grows the shared object.
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  {
    CPDF_Document* pdf = CPDFDocumentFromFPDFDocument(layer.get());
    CPDF_DocumentViewScope view(pdf);
    RetainPtr<CPDF_Stream> stream =
        ToStream(pdf->GetMutableIndirectObject(shared));
    stream->SetData(
        ByteStringView("0 0 1 rg 0 0 9 9 re f 1 g").unsigned_span());
  }
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));

  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(ImportAnnots(layer.get(), 1, capture));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  EXPECT_THAT(Annots(layer.get(), 1), ElementsAre(20, 21));
  EXPECT_EQ(shared, NormalAppearanceOf(layer.get(), 20));
  EXPECT_EQ("0 0 1 rg 0 0 9 9 re f 1 g", RawBytesOf(layer.get(), shared));
}

// An import in a transaction that aborts leaves the layer as it was.
TEST_F(EPDFCaptureEmbedderTest, AbortedImportLeavesNothing) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(CreateSquare(layer.get(), 1, 20));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const std::vector<uint8_t> capture = ExportAnnots(layer.get(), 1, {0});
  ASSERT_TRUE(EPDFPage_RemoveAnnotRaw(layer.get(), 1, 0));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));

  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(ImportAnnots(layer.get(), 1, capture));
  EXPECT_THAT(Annots(layer.get(), 1), ElementsAre(20));
  ASSERT_TRUE(EPDFLayer_AbortTransaction(layer.get()));
  EXPECT_TRUE(Annots(layer.get(), 1).empty());
  EXPECT_FALSE(DictOf(layer.get(), 20));

  // And the capture still applies afterwards.
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(ImportAnnots(layer.get(), 1, capture));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  EXPECT_THAT(Annots(layer.get(), 1), ElementsAre(20));
}

// What an import refuses, before writing anything: no transaction, the wrong
// page, bytes that aren't a capture, a number the layer never handed out.
TEST_F(EPDFCaptureEmbedderTest, ImportRefusesWhatDoesNotFit) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(CreateSquare(layer.get(), 1, 30));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const std::vector<uint8_t> capture = ExportAnnots(layer.get(), 1, {0});
  ASSERT_TRUE(EPDFPage_RemoveAnnotRaw(layer.get(), 1, 0));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));

  EXPECT_FALSE(ImportAnnots(layer.get(), 1, capture));  // no transaction
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  EXPECT_FALSE(ImportAnnots(layer.get(), 0, capture));  // another page
  const std::string garbage = "%EPDF-CAPTURE 1\n<< /Kind /Annots";
  EXPECT_FALSE(
      EPDFPage_ImportAnnotsRaw(layer.get(), 1, garbage.data(), garbage.size()));
  EXPECT_FALSE(ImportDict(layer.get(), capture));  // another kind
  ASSERT_TRUE(EPDFLayer_AbortTransaction(layer.get()));

  // A layer that never handed out 30 can't take it.
  ScopedFPDFDocument fresh(
      EPDFLayer_OpenLayer(base_, nullptr, nullptr, nullptr));
  ASSERT_TRUE(EPDFLayer_RaiseLastObjectNumber(fresh.get(), 20));
  ASSERT_TRUE(EPDFLayer_BeginTransaction(fresh.get()));
  EXPECT_FALSE(ImportAnnots(fresh.get(), 1, capture));
  EXPECT_TRUE(Annots(fresh.get(), 1).empty());
  ASSERT_TRUE(EPDFLayer_AbortTransaction(fresh.get()));
}

// A capture never holds the catalog, the page tree or a page it isn't of:
// one that does (here an annotation capture with a catalog put in) is
// refused whole, and nothing of it is put in.
TEST_F(EPDFCaptureEmbedderTest, ImportRefusesACaptureHoldingTheCatalog) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(CreateSquare(layer.get(), 1, 20));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  std::vector<uint8_t> capture = ExportAnnots(layer.get(), 1, {0});
  ASSERT_FALSE(capture.empty());
  ASSERT_TRUE(EPDFPage_RemoveAnnotRaw(layer.get(), 1, 0));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));

  CPDF_Document* pdf = CPDFDocumentFromFPDFDocument(layer.get());
  const std::string catalog = ObjectGraph(pdf).at(1);
  const std::string forged = "1 0 obj\n<< /Type /Catalog >>\nendobj\n";
  capture.insert(capture.end(), forged.begin(), forged.end());
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  EXPECT_FALSE(ImportAnnots(layer.get(), 1, capture));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  EXPECT_EQ(catalog, ObjectGraph(pdf).at(1));
  EXPECT_TRUE(Annots(layer.get(), 1).empty());
}

// A dictionary's canonical bytes change only with what it reads as: not
// when a key the caller leaves out changes (the page turned and turned back
// writes /Rotate 0), nor when a save encodes its streams again (a reopen),
// but when what it holds changes (its square recoloured).
TEST_F(EPDFCaptureEmbedderTest, CanonicalBytesChangeOnlyWithWhatReads) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(CreateSquare(layer.get(), 1, 20));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  const std::vector<uint8_t> before =
      CanonicalDict(layer.get(), 4, "Annots", "Parent Rotate");
  ASSERT_FALSE(before.empty());

  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(EPDFDoc_SetPageRotationByObjectNumber(layer.get(), 4, 1));
  ASSERT_TRUE(EPDFDoc_SetPageRotationByObjectNumber(layer.get(), 4, 0));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  EXPECT_EQ(before, CanonicalDict(layer.get(), 4, "Annots", "Parent Rotate"));
  const std::vector<uint8_t> stored = ExportDict(layer.get(), 4, "Annots");

  ScopedFPDFDocument reopened = Reopen(layer.get());
  ASSERT_TRUE(reopened);
  // The save encoded the square's appearance: its stored bytes differ.
  EXPECT_NE(stored, ExportDict(reopened.get(), 4, "Annots"));
  EXPECT_EQ(before,
            CanonicalDict(reopened.get(), 4, "Annots", "Parent Rotate"));

  ASSERT_TRUE(EPDFLayer_BeginTransaction(reopened.get()));
  ASSERT_TRUE(Recolor(reopened.get(), 20, 1, 0, 0));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(reopened.get()));
  EXPECT_NE(before,
            CanonicalDict(reopened.get(), 4, "Annots", "Parent Rotate"));
}

// Bob undoes his move of Ann's square. Only the editor differs. Ann can
// still undo her earlier edit, and its raw capture still restores her name.
TEST_F(EPDFCaptureEmbedderTest, UndoGuardIgnoresOnlyTheEditor) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  FPDF_DOCUMENT doc = layer.get();
  ASSERT_TRUE(EPDFLayer_BeginTransaction(doc));
  ASSERT_TRUE(CreateSquare(doc, 1, 20));
  auto metadata =
      WritableDict(doc, 20)->SetNewFor<CPDF_Dictionary>("EMBD_Metadata");
  metadata->SetNewFor<CPDF_String>("UpdatedBy", "Ann");
  metadata->SetNewFor<CPDF_String>("UserID", "Ann");
  ASSERT_TRUE(EPDFLayer_CommitTransaction(doc));
  // Reopen computes the file hash. Include it in both raw captures.
  unsigned char sha256[32] = {};
  ASSERT_TRUE(EPDFLayer_GetBaseSha256(doc, sha256));
  const auto raw = ExportDict(doc, 20, "AP");
  const auto canonical = CanonicalDict(doc, 20, nullptr, nullptr);
  const auto guard = UndoGuard(doc, 20);
  const auto page_guard = [](FPDF_DOCUMENT document) {
    return UndoGuard(document, 4, "Annots Contents Resources", "Parent Rotate");
  };
  const auto page = page_guard(doc);
  ASSERT_FALSE(guard.empty());
  ASSERT_FALSE(page.empty());
  EXPECT_EQ(raw, ExportDict(doc, 20, "AP"));

  ASSERT_TRUE(EPDFLayer_BeginTransaction(doc));
  WritableDict(doc, 20)
      ->GetMutableDictFor("EMBD_Metadata")
      ->SetNewFor<CPDF_String>("UpdatedBy", "Bob");
  ASSERT_TRUE(EPDFDoc_SetPageRotationByObjectNumber(doc, 4, 1));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(doc));
  EXPECT_EQ(guard, UndoGuard(doc, 20));
  EXPECT_EQ(page, page_guard(doc));
  EXPECT_NE(raw, ExportDict(doc, 20, "AP"));
  EXPECT_NE(canonical, CanonicalDict(doc, 20, nullptr, nullptr));
  ScopedFPDFDocument reopened = Reopen(doc);
  ASSERT_TRUE(reopened);
  EXPECT_EQ(page, page_guard(reopened.get()));

  for (const char* key : {"UserID", "CreatedBy", "GroupID", "CustomJSON",
                          "ImportedBy", "VendorKey"}) {
    SCOPED_TRACE(key);
    ASSERT_TRUE(EPDFLayer_BeginTransaction(doc));
    WritableDict(doc, 20)
        ->GetMutableDictFor("EMBD_Metadata")
        ->SetNewFor<CPDF_String>(key, "changed");
    EXPECT_NE(guard, UndoGuard(doc, 20));
    EXPECT_NE(page, page_guard(doc));
    ASSERT_TRUE(EPDFLayer_AbortTransaction(doc));
  }
  for (const char* key : {"M", "Contents", "UpdatedBy"}) {
    SCOPED_TRACE(key);
    ASSERT_TRUE(EPDFLayer_BeginTransaction(doc));
    WritableDict(doc, 20)->SetNewFor<CPDF_String>(key, "changed");
    EXPECT_NE(guard, UndoGuard(doc, 20));
    ASSERT_TRUE(EPDFLayer_AbortTransaction(doc));
  }
  ASSERT_TRUE(EPDFLayer_BeginTransaction(doc));
  ASSERT_TRUE(Recolor(doc, 20, 1, 0, 0));
  EXPECT_NE(page, page_guard(doc));
  ASSERT_TRUE(ImportDict(doc, raw));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(doc));
  EXPECT_EQ(raw, ExportDict(doc, 20, "AP"));
  EXPECT_EQ(canonical, CanonicalDict(doc, 20, nullptr, nullptr));
}

// Two annotations can refer to the same metadata. A write belongs to one
// annotation, including when it removes a key. Aborting the write must
// restore the shared reference and its original contents.
TEST_F(EPDFCaptureEmbedderTest, MetadataWritesLeaveOtherAnnotationsAlone) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  FPDF_DOCUMENT doc = layer.get();
  CPDF_Document* pdf = CPDFDocumentFromFPDFDocument(doc);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(doc));
  auto shared = pdf->NewIndirect<CPDF_Dictionary>();
  const uint32_t number = shared->GetObjNum();
  shared->SetNewFor<CPDF_String>("UpdatedBy", "Ann");
  shared->SetNewFor<CPDF_String>("UserID", "Ann");
  for (uint32_t annot : {kFileSquare, kFileNote}) {
    WritableDict(doc, annot)
        ->SetNewFor<CPDF_Reference>("EMBD_Metadata", pdf, number);
  }
  ASSERT_TRUE(EPDFLayer_CommitTransaction(doc));
  const auto raw = ExportDict(doc, kFileSquare, "EMBD_Metadata");
  ASSERT_FALSE(raw.empty());
  const auto square = UndoGuard(doc, kFileSquare);
  const auto page = UndoGuard(doc, 3, "Annots");
  ASSERT_FALSE(square.empty());
  ASSERT_FALSE(page.empty());
  EXPECT_EQ(raw, ExportDict(doc, kFileSquare, "EMBD_Metadata"));
  EXPECT_EQ(number, RefOf(doc, kFileSquare, "EMBD_Metadata"));
  for (bool clear : {false, true}) {
    SCOPED_TRACE(clear);
    ASSERT_TRUE(EPDFLayer_BeginTransaction(doc));
    {
      ScopedFPDFAnnotation annot(EPDFPage_GetAnnotRaw(doc, 0, 0));
      ASSERT_TRUE(annot);
      ASSERT_TRUE(EPDFAnnot_ClearEmbedMetadataKey(annot.get(), "Absent"));
      EXPECT_EQ(number, RefOf(doc, kFileSquare, "EMBD_Metadata"));
      if (clear) {
        ASSERT_TRUE(EPDFAnnot_ClearEmbedMetadataKey(annot.get(), "UpdatedBy"));
      } else {
        ASSERT_TRUE(EPDFAnnot_SetEmbedMetadataString(
            annot.get(), "UpdatedBy", GetFPDFWideString(L"Bob").get()));
      }
    }
    EXPECT_EQ(0u, RefOf(doc, kFileSquare, "EMBD_Metadata"));
    EXPECT_EQ(number, RefOf(doc, kFileNote, "EMBD_Metadata"));
    EXPECT_EQ("Ann", DictOf(doc, number)->GetByteStringFor("UpdatedBy"));
    auto changed = DictOf(doc, kFileSquare)->GetDictFor("EMBD_Metadata");
    ASSERT_TRUE(changed);
    EXPECT_EQ("Ann", changed->GetByteStringFor("UserID"));
    EXPECT_EQ(clear ? "" : "Bob", changed->GetByteStringFor("UpdatedBy"));
    EXPECT_EQ(square, UndoGuard(doc, kFileSquare));
    EXPECT_EQ(page, UndoGuard(doc, 3, "Annots"));
    ASSERT_TRUE(EPDFLayer_AbortTransaction(doc));
    EXPECT_EQ(raw, ExportDict(doc, kFileSquare, "EMBD_Metadata"));
  }
}

TEST_F(EPDFCaptureEmbedderTest, CallerChoosesTheMetadataStrings) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  FPDF_DOCUMENT doc = layer.get();
  EXPECT_TRUE(UndoGuard(doc, 0).empty());
  EXPECT_TRUE(UndoGuard(doc, kFileSquareAp).empty());
  const auto absent = UndoGuard(doc, kFileSquare);
  ASSERT_FALSE(absent.empty());
  const size_t count = LayerOf(doc)->GetPromotedObjectCount();
  ASSERT_TRUE(EPDFLayer_BeginTransaction(doc));
  auto metadata = WritableDict(doc, kFileSquare)
                      ->SetNewFor<CPDF_Dictionary>("EMBD_Metadata");
  EXPECT_EQ(absent, UndoGuard(doc, kFileSquare));
  metadata->SetNewFor<CPDF_String>("Vendor", "one");
  metadata->SetNewFor<CPDF_String>("Other", "two");
  EXPECT_NE(absent, UndoGuard(doc, kFileSquare));
  EXPECT_EQ(absent, FilteredDict(doc, kFileSquare, " Vendor  Other "));
  const auto all = CanonicalDict(doc, kFileSquare, nullptr, nullptr);
  const char* const no_keys[] = {nullptr, "", "  "};
  for (const char* keys : no_keys) {
    EXPECT_EQ(all, FilteredDict(doc, kFileSquare, keys));
  }
  metadata->SetNewFor<CPDF_Number>("SchemaVersion", 1);
  const auto schema = FilteredDict(doc, kFileSquare, "Vendor Other");
  EXPECT_NE(absent, schema);
  metadata->SetNewFor<CPDF_String>("UpdatedBy", "Ann");
  EXPECT_NE(schema, FilteredDict(doc, kFileSquare, "Vendor Other"));
  EXPECT_EQ(schema, FilteredDict(doc, kFileSquare, "Vendor UpdatedBy Other"));
  // Malformed data remains visible, including a non-string under a named key.
  metadata->SetNewFor<CPDF_Number>("UpdatedBy", 1);
  EXPECT_NE(schema, FilteredDict(doc, kFileSquare, "Vendor UpdatedBy Other"));
  WritableDict(doc, kFileSquare)->SetNewFor<CPDF_Number>("EMBD_Metadata", 7);
  EXPECT_EQ(CanonicalDict(doc, kFileSquare, nullptr, nullptr),
            UndoGuard(doc, kFileSquare));
  ASSERT_TRUE(EPDFLayer_AbortTransaction(doc));
  EXPECT_EQ(count, LayerOf(doc)->GetPromotedObjectCount());
}

// The caller chooses which dictionary to compare. For a page the same
// filter reaches every member of /Annots, regardless of subtype, and stops
// short of resources that happen to carry the same metadata.
TEST_F(EPDFCaptureEmbedderTest, FiltersTheRootAndAllAnnotationKinds) {
  for (bool indirect : {false, true}) {
    SCOPED_TRACE(indirect);
    ScopedFPDFDocument layer = OpenLayer();
    ASSERT_TRUE(layer);
    FPDF_DOCUMENT doc = layer.get();
    CPDF_Document* pdf = CPDFDocumentFromFPDFDocument(doc);
    ASSERT_TRUE(EPDFLayer_BeginTransaction(doc));
    auto page = WritableDict(doc, 4);
    auto annots = page->SetNewFor<CPDF_Array>("Annots");
    auto custom = annots->AppendNew<CPDF_Dictionary>();
    custom->SetNewFor<CPDF_Name>("Subtype", "VendorNote");
    custom->SetRectFor("Rect", CFX_FloatRect(1, 2, 10, 20));
    annots->AppendNew<CPDF_Reference>(pdf, kMergedField);
    if (indirect) {
      page->ConvertToIndirectObjectFor("Annots", pdf);
    }
    auto resource = pdf->NewIndirect<CPDF_Dictionary>();
    resource->SetNewFor<CPDF_Name>("Subtype", "Text");
    page->GetMutableDictFor("Resources")
        ->SetNewFor<CPDF_Reference>("Vendor", pdf, resource->GetObjNum());
    auto widget = WritableDict(doc, kMergedField);
    auto field = WritableDict(doc, kChildField);
    const auto before = UndoGuard(doc, 4, "Resources Annots");
    const auto widget_before = UndoGuard(doc, kMergedField);
    const auto field_before = UndoGuard(doc, kChildField);
    ASSERT_FALSE(before.empty());
    auto stamp = [](CPDF_Dictionary* dict) {
      dict->SetNewFor<CPDF_Dictionary>("EMBD_Metadata")
          ->SetNewFor<CPDF_String>("UpdatedBy", "Bob");
    };
    stamp(page.Get());
    stamp(custom.Get());
    stamp(widget.Get());
    stamp(field.Get());
    EXPECT_EQ(before, UndoGuard(doc, 4, "Resources Annots"));
    EXPECT_EQ(widget_before, UndoGuard(doc, kMergedField));
    EXPECT_EQ(field_before, UndoGuard(doc, kChildField));
    EXPECT_NE(widget_before,
              CanonicalDict(doc, kMergedField, nullptr, nullptr));
    EXPECT_NE(field_before, CanonicalDict(doc, kChildField, nullptr, nullptr));

    stamp(resource.Get());
    EXPECT_NE(before, UndoGuard(doc, 4, "Resources Annots"));
    resource->RemoveFor("EMBD_Metadata");
    EXPECT_EQ(before, UndoGuard(doc, 4, "Resources Annots"));

    // The widget still protects the value of the field it shares.
    widget->SetNewFor<CPDF_String>("V", "new value");
    EXPECT_NE(before, UndoGuard(doc, 4, "Resources Annots"));
    EXPECT_NE(widget_before, UndoGuard(doc, kMergedField));
    ASSERT_TRUE(EPDFLayer_AbortTransaction(doc));
  }
}

// An indirect string reached only by a skipped key goes away with that key.
// The same string under another key must still be followed.
TEST_F(EPDFCaptureEmbedderTest, FollowsOnlyRetainedMetadataReferences) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  FPDF_DOCUMENT doc = layer.get();
  CPDF_Document* pdf = CPDFDocumentFromFPDFDocument(doc);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(doc));
  auto editor = pdf->NewIndirect<CPDF_String>("Bob");
  const uint32_t number = editor->GetObjNum();
  auto metadata = WritableDict(doc, kFileSquare)
                      ->SetNewFor<CPDF_Dictionary>("EMBD_Metadata");
  metadata->SetNewFor<CPDF_Reference>("UpdatedBy", pdf, number);
  EXPECT_TRUE(HoldsObject(CanonicalDict(doc, 3, "Annots", nullptr), number));
  EXPECT_FALSE(HoldsObject(UndoGuard(doc, 3, "Annots"), number));
  metadata->SetNewFor<CPDF_Reference>("Other", pdf, number);
  EXPECT_TRUE(HoldsObject(UndoGuard(doc, 3, "Annots"), number));
  ASSERT_TRUE(EPDFLayer_AbortTransaction(doc));
}

// A dictionary captured before an update comes back exactly: every key as it
// was, none added, and the appearance under a deep key with its bytes, also
// after a save and reopen dropped the old appearance.
TEST_F(EPDFCaptureEmbedderTest, DictionaryComesBackAsItWas) {
  for (bool reopen : {false, true}) {
    SCOPED_TRACE(reopen ? "reopened between update and import"
                        : "same session");
    ScopedFPDFDocument layer = OpenLayer();
    ASSERT_TRUE(layer);
    ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
    const uint32_t before_ap = CreateSquare(layer.get(), 1, 20);
    ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
    const std::string before_bytes = RawBytesOf(layer.get(), before_ap);

    ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
    const std::vector<uint8_t> capture = ExportDict(layer.get(), 20, "AP");
    ASSERT_FALSE(capture.empty());
    const uint32_t after_ap = Recolor(layer.get(), 20, 1, 0, 0);
    WritableDict(layer.get(), 20)->SetNewFor<CPDF_String>("Contents", "later");
    ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
    ASSERT_NE(before_ap, after_ap);

    ScopedFPDFDocument target = reopen ? Reopen(layer.get()) : std::move(layer);
    ASSERT_TRUE(target);
    if (reopen) {
      EXPECT_TRUE(RawBytesOf(target.get(), before_ap).empty());
    }
    ASSERT_TRUE(EPDFLayer_BeginTransaction(target.get()));
    ASSERT_TRUE(ImportDict(target.get(), capture));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(target.get()));
    EXPECT_EQ("0.000000 1.000000 0.000000", ColorOf(target.get(), 20));
    EXPECT_FALSE(DictOf(target.get(), 20)->KeyExist("Contents"));
    EXPECT_EQ(before_ap, NormalAppearanceOf(target.get(), 20));
    EXPECT_EQ(before_bytes, RawBytesOf(target.get(), before_ap));
  }
}

// A dictionary a save dropped, once nothing reached it, comes back whole,
// with the objects under its deep keys.
TEST_F(EPDFCaptureEmbedderTest, DroppedDictionaryComesBackWhole) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const uint32_t appearance = CreateSquare(layer.get(), 1, 20);
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  const std::string bytes = RawBytesOf(layer.get(), appearance);
  const std::vector<uint8_t> capture = ExportDict(layer.get(), 20, "AP");

  // Taken off the page without deleting the object: nothing reaches it.
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  {
    CPDF_Document* pdf = CPDFDocumentFromFPDFDocument(layer.get());
    CPDF_DocumentViewScope view(pdf);
    RetainPtr<CPDF_Dictionary> page = pdf->GetMutablePageDictionary(1);
    page->GetMutableArrayFor("Annots")->RemoveAt(0);
  }
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  ScopedFPDFDocument reopened = Reopen(layer.get());
  ASSERT_TRUE(reopened);
  ASSERT_FALSE(DictOf(reopened.get(), 20));

  ASSERT_TRUE(EPDFLayer_BeginTransaction(reopened.get()));
  ASSERT_TRUE(ImportDict(reopened.get(), capture));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(reopened.get()));
  EXPECT_EQ("Square", DictOf(reopened.get(), 20)->GetNameFor("Subtype"));
  EXPECT_EQ(appearance, NormalAppearanceOf(reopened.get(), 20));
  EXPECT_EQ(bytes, RawBytesOf(reopened.get(), appearance));
}

// A field filled in a second time comes back as its first fill left it: the
// redraw gave its widget a new appearance and left the one it had as it
// read, so the capture taken before the write brings the widget back naming
// that one, with its bytes, also after a save and reopen dropped it.
TEST_F(EPDFCaptureEmbedderTest, RedrawnFieldComesBackWithItsAppearance) {
  for (bool reopen : {false, true}) {
    SCOPED_TRACE(reopen ? "reopened between redraw and import"
                        : "same session");
    ScopedFPDFDocument layer = OpenLayer();
    ASSERT_TRUE(layer);
    ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
    ASSERT_TRUE(Fill(layer.get(), kMergedField, L"Bea"));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
    const uint32_t before_ap = NormalAppearanceOf(layer.get(), kMergedField);
    ASSERT_NE(0u, before_ap);
    const std::string before_bytes = RawBytesOf(layer.get(), before_ap);
    ASSERT_FALSE(before_bytes.empty());

    ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
    const std::vector<uint8_t> capture =
        ExportDict(layer.get(), kMergedField, "AP MK");
    ASSERT_FALSE(capture.empty());
    ASSERT_TRUE(Fill(layer.get(), kMergedField, L"Cyrus"));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
    const uint32_t after_ap = NormalAppearanceOf(layer.get(), kMergedField);
    ASSERT_NE(0u, after_ap);
    EXPECT_NE(before_ap, after_ap);
    EXPECT_NE(before_bytes, RawBytesOf(layer.get(), after_ap));
    EXPECT_EQ(before_bytes, RawBytesOf(layer.get(), before_ap));

    ScopedFPDFDocument target = reopen ? Reopen(layer.get()) : std::move(layer);
    ASSERT_TRUE(target);
    if (reopen) {
      EXPECT_TRUE(RawBytesOf(target.get(), before_ap).empty());
    }
    ASSERT_TRUE(EPDFLayer_BeginTransaction(target.get()));
    ASSERT_TRUE(ImportDict(target.get(), capture));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(target.get()));
    EXPECT_EQ(L"Bea",
              DictOf(target.get(), kMergedField)->GetUnicodeTextFor("V"));
    EXPECT_EQ(before_ap, NormalAppearanceOf(target.get(), kMergedField));
    EXPECT_EQ(before_bytes, RawBytesOf(target.get(), before_ap));
  }
}

// A widget may name a stream the file holds, which another annotation names
// too. A redraw never opens it for writing, so the layer holds no version of
// it, and the capture taken before the write brings the widget back naming it.
TEST_F(EPDFCaptureEmbedderTest, RedrawnFieldLeavesTheFilesAppearanceAlone) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  const std::string file_bytes = RawBytesOf(layer.get(), kFileSquareAp);
  ASSERT_FALSE(file_bytes.empty());
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  WritableDict(layer.get(), kMergedField)
      ->SetNewFor<CPDF_Dictionary>("AP")
      ->SetNewFor<CPDF_Reference>(
          "N", CPDFDocumentFromFPDFDocument(layer.get()), kFileSquareAp);
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));

  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const std::vector<uint8_t> capture =
      ExportDict(layer.get(), kMergedField, "AP MK");
  ASSERT_FALSE(capture.empty());
  ASSERT_TRUE(Fill(layer.get(), kMergedField, L"Bea"));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  const uint32_t drawn = NormalAppearanceOf(layer.get(), kMergedField);
  EXPECT_NE(0u, drawn);
  EXPECT_NE(kFileSquareAp, drawn);
  EXPECT_FALSE(LayerOf(layer.get())->FindLayerVersion(kFileSquareAp));
  EXPECT_EQ(kFileSquareAp, NormalAppearanceOf(layer.get(), kFileSquare));
  EXPECT_EQ(file_bytes, RawBytesOf(layer.get(), kFileSquareAp));

  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(ImportDict(layer.get(), capture));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  EXPECT_EQ(L"Ann", DictOf(layer.get(), kMergedField)->GetUnicodeTextFor("V"));
  EXPECT_EQ(kFileSquareAp, NormalAppearanceOf(layer.get(), kMergedField));
  EXPECT_EQ(file_bytes, RawBytesOf(layer.get(), kFileSquareAp));
}

// A rollover appearance that is the normal one follows a redraw to the new
// stream, and comes back with it: the capture taken before the write puts
// /AP back whole, naming under both keys the stream it named.
TEST_F(EPDFCaptureEmbedderTest, RedrawnFieldComesBackWithItsSameAppearances) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  // The stream the field's /AP names under |key|, or 0.
  auto named = [&layer](const char* key) -> uint32_t {
    RetainPtr<const CPDF_Dictionary> dict = DictOf(layer.get(), kMergedField);
    RetainPtr<const CPDF_Dictionary> ap =
        dict ? dict->GetDictFor("AP") : nullptr;
    RetainPtr<const CPDF_Object> entry = ap ? ap->GetObjectFor(key) : nullptr;
    const CPDF_Reference* ref = ToReference(entry.Get());
    return ref ? ref->GetRefObjNum() : 0;
  };

  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(Fill(layer.get(), kMergedField, L"Bea"));
  const uint32_t before_ap = named("N");
  ASSERT_NE(0u, before_ap);
  WritableDict(layer.get(), kMergedField)
      ->GetMutableDictFor("AP")
      ->SetNewFor<CPDF_Reference>(
          "R", CPDFDocumentFromFPDFDocument(layer.get()), before_ap);
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  const std::string before_bytes = RawBytesOf(layer.get(), before_ap);

  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const std::vector<uint8_t> capture =
      ExportDict(layer.get(), kMergedField, "AP MK");
  ASSERT_FALSE(capture.empty());
  ASSERT_TRUE(Fill(layer.get(), kMergedField, L"Cyrus"));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  const uint32_t after_ap = named("N");
  ASSERT_NE(0u, after_ap);
  EXPECT_NE(before_ap, after_ap);
  EXPECT_EQ(after_ap, named("R"));
  EXPECT_EQ(before_bytes, RawBytesOf(layer.get(), before_ap));

  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(ImportDict(layer.get(), capture));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  EXPECT_EQ(before_ap, named("N"));
  EXPECT_EQ(before_ap, named("R"));
  EXPECT_EQ(before_bytes, RawBytesOf(layer.get(), before_ap));
}

// A dictionary captured without deep keys holds no objects: what it refers
// to is kept as it is.
TEST_F(EPDFCaptureEmbedderTest, ShallowDictionaryHoldsNoObjects) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(CreateSquare(layer.get(), 1, 20));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  const std::vector<uint8_t> capture = ExportDict(layer.get(), 20, nullptr);
  const std::string text(capture.begin(), capture.end());
  EXPECT_EQ(std::string::npos, text.find(" obj"));
  EXPECT_FALSE(ExportDict(layer.get(), 4000, nullptr).size());
}

// A field whose delete prunes its parent comes back into the tree: the
// parent into /AcroForm /Fields, the field into the parent's /Kids, the
// widget onto its page, linked to the field.
TEST_F(EPDFCaptureEmbedderTest, FieldWithPrunedParentComesBack) {
  for (bool reopen : {false, true}) {
    SCOPED_TRACE(reopen ? "reopened between delete and import"
                        : "same session");
    ScopedFPDFDocument layer = OpenLayer();
    ASSERT_TRUE(layer);
    ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
    const std::vector<uint8_t> capture = ExportField(layer.get(), kChildField);
    ASSERT_FALSE(capture.empty());
    uint32_t detached[4] = {};
    unsigned long count = 0;
    ASSERT_TRUE(
        EPDFForm_DeleteField(layer.get(), kChildField, detached, 4, &count));
    ASSERT_EQ(1u, count);
    ASSERT_TRUE(EPDFPage_RemoveAnnotRaw(layer.get(), 0, 5));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
    {
      CPDF_Document* pdf = CPDFDocumentFromFPDFDocument(layer.get());
      CPDF_DocumentViewScope view(pdf);
      EXPECT_THAT(RefsIn(pdf->GetRoot()
                             ->GetDictFor("AcroForm")
                             ->GetArrayFor("Fields")
                             .Get()),
                  ElementsAre(kMergedField));
    }

    ScopedFPDFDocument target = reopen ? Reopen(layer.get()) : std::move(layer);
    ASSERT_TRUE(target);
    ASSERT_TRUE(EPDFLayer_BeginTransaction(target.get()));
    ASSERT_TRUE(ImportField(target.get(), capture));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(target.get()));
    CPDF_Document* pdf = CPDFDocumentFromFPDFDocument(target.get());
    CPDF_DocumentViewScope view(pdf);
    EXPECT_THAT(RefsIn(pdf->GetRoot()
                           ->GetDictFor("AcroForm")
                           ->GetArrayFor("Fields")
                           .Get()),
                ElementsAre(kMergedField, kGroupField));
    EXPECT_THAT(
        RefsIn(DictOf(target.get(), kGroupField)->GetArrayFor("Kids").Get()),
        ElementsAre(kChildField));
    EXPECT_THAT(
        RefsIn(DictOf(target.get(), kChildField)->GetArrayFor("Kids").Get()),
        ElementsAre(kChildWidget));
    EXPECT_EQ(kChildField, RefOf(target.get(), kChildWidget, "Parent"));
    EXPECT_EQ(kChildWidget, Annots(target.get(), 0)[5]);
  }
}

// A merged field and widget is one object: it goes back into /Fields and
// onto its page.
TEST_F(EPDFCaptureEmbedderTest, MergedFieldComesBack) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const std::vector<uint8_t> capture = ExportField(layer.get(), kMergedField);
  ASSERT_FALSE(capture.empty());
  uint32_t detached[4] = {};
  unsigned long count = 0;
  ASSERT_TRUE(
      EPDFForm_DeleteField(layer.get(), kMergedField, detached, 4, &count));
  ASSERT_TRUE(EPDFPage_RemoveAnnotRaw(layer.get(), 0, 4));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));

  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(ImportField(layer.get(), capture));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  CPDF_Document* pdf = CPDFDocumentFromFPDFDocument(layer.get());
  CPDF_DocumentViewScope view(pdf);
  EXPECT_THAT(
      RefsIn(
          pdf->GetRoot()->GetDictFor("AcroForm")->GetArrayFor("Fields").Get()),
      ElementsAre(kMergedField, kGroupField));
  EXPECT_THAT(Annots(layer.get(), 0),
              ElementsAre(kFileSquare, kFileNote, kFilePopup, kFileReply,
                          kMergedField, kChildWidget));
  EXPECT_FALSE(DictOf(layer.get(), kMergedField)->KeyExist("Parent"));
}

// A field's own /EMBD_Metadata is part of its capture: deleting the field and
// putting it back keeps it. `group.child` is a field whose widget is a
// separate object, so only the field's dictionary holds it.
TEST_F(EPDFCaptureEmbedderTest, FieldMetadataComesBackWithTheField) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(EPDFForm_SetFieldEmbedMetadataString(
      layer.get(), kChildField, "GroupID", GetFPDFWideString(L"buyer").get()));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));

  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const std::vector<uint8_t> capture = ExportField(layer.get(), kChildField);
  ASSERT_FALSE(capture.empty());
  uint32_t detached[4] = {};
  unsigned long count = 0;
  ASSERT_TRUE(
      EPDFForm_DeleteField(layer.get(), kChildField, detached, 4, &count));
  ASSERT_TRUE(EPDFPage_RemoveAnnotRaw(layer.get(), 0, 5));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));

  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(ImportField(layer.get(), capture));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  RetainPtr<const CPDF_Dictionary> metadata =
      DictOf(layer.get(), kChildField)->GetDictFor("EMBD_Metadata");
  ASSERT_TRUE(metadata);
  EXPECT_EQ(L"buyer", metadata->GetUnicodeTextFor("GroupID"));
  EXPECT_FALSE(DictOf(layer.get(), kChildWidget)->KeyExist("EMBD_Metadata"));
}

// A field that isn't terminal has no capture.
TEST_F(EPDFCaptureEmbedderTest, NonTerminalFieldHasNoCapture) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  EXPECT_TRUE(ExportField(layer.get(), kGroupField).empty());
}

// Captures are for layers: a plain document has none.
TEST_F(EPDFCaptureEmbedderTest, PlainDocumentHasNoCaptures) {
  // Plain in layer mode too: the test is about a plain document.
  ScopedFPDFDocument doc(
      FPDF_LoadMemDocument(input_.data(), input_.size(), nullptr));
  ASSERT_TRUE(doc);
  EXPECT_TRUE(ExportAnnots(doc.get(), 0, {0}).empty());
  EXPECT_TRUE(ExportDict(doc.get(), kFileSquare, "AP").empty());
  EXPECT_TRUE(ExportField(doc.get(), kMergedField).empty());
}

// Pages (EPDFPage_ExportRawToOwnedBuffer and EPDFPage_ImportRaw), over the
// document of pages above.
class EPDFPageCaptureEmbedderTest : public EmbedderTest {
 protected:
  void SetUp() override {
    EmbedderTest::SetUp();
    input_ = MakePagesDocument();
    base_ = EPDF_LoadMemBaseDocument(input_.data(), input_.size(), nullptr);
    ASSERT_TRUE(base_);
  }

  void TearDown() override {
    EPDF_ReleaseBaseDocument(base_);
    EmbedderTest::TearDown();
  }

  ScopedFPDFDocument OpenLayer() {
    ScopedFPDFDocument layer(
        EPDFLayer_OpenLayer(base_, nullptr, nullptr, nullptr));
    if (layer && !EPDFLayer_RaiseLastObjectNumber(layer.get(), kRaised)) {
      return nullptr;
    }
    return layer;
  }

  // The layer saved and opened again: what nothing reaches is gone. Each
  // artifact stays alive as long as the test, for the documents reading it.
  ScopedFPDFDocument Reopen(FPDF_DOCUMENT layer) {
    ClearString();
    EXPECT_TRUE(EPDFLayer_SaveLayerArtifact(layer, this, nullptr));
    std::string& artifact = artifacts_.emplace_back(GetString());
    FPDF_FILEACCESS access = {};
    access.m_FileLen = artifact.size();
    access.m_GetBlock = GetBlockFromString;
    access.m_Param = &artifact;
    EPDFLayerOpenStatus status = EPDFLayerOpenStatus_kOpenFailed;
    ScopedFPDFDocument reopened(
        EPDFLayer_OpenLayerArtifact(base_, &access, nullptr, &status));
    EXPECT_EQ(EPDFLayerOpenStatus_kSuccess, status);
    return reopened;
  }

  // The page tree's /Count.
  int CountOf(FPDF_DOCUMENT doc) {
    RetainPtr<const CPDF_Dictionary> pages = DictOf(doc, kPageTree);
    return pages ? pages->GetIntegerFor("Count") : -1;
  }

  std::string input_;
  std::list<std::string> artifacts_;
  EPDF_BASE_DOCUMENT base_ = nullptr;
};

// A page of the file comes back at its place, with its square and its name.
// The layer turned the page and recoloured the square, so the capture holds
// those edits: they come back also when a save and reopen dropped the
// layer's versions, which nothing reached once the page was gone.
TEST_F(EPDFPageCaptureEmbedderTest, DeletedFilePageComesBackWithItsEdits) {
  for (bool reopen : {false, true}) {
    SCOPED_TRACE(reopen ? "reopened between delete and import"
                        : "same session");
    ScopedFPDFDocument layer = OpenLayer();
    ASSERT_TRUE(layer);
    const std::string blue = ColorOf(layer.get(), kIntroSquare);
    ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
    ASSERT_TRUE(EPDFDoc_SetPageRotationByObjectNumber(layer.get(), kIntro, 1));
    Recolor(layer.get(), kIntroSquare, 1, 0, 0);
    ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
    const std::string red = ColorOf(layer.get(), kIntroSquare);
    ASSERT_NE(blue, red);

    ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
    const std::vector<uint8_t> capture = ExportPage(layer.get(), kIntro);
    ASSERT_FALSE(capture.empty());
    ASSERT_TRUE(EPDFDoc_DeletePageByObjectNumber(layer.get(), kIntro));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
    EXPECT_THAT(PageOrder(layer.get()), ElementsAre(kCover, kBody));
    EXPECT_THAT(NamedPages(layer.get()), ElementsAre(L"Cover=3"));

    ScopedFPDFDocument target = reopen ? Reopen(layer.get()) : std::move(layer);
    ASSERT_TRUE(target);
    if (reopen) {
      EXPECT_EQ(0, DictOf(target.get(), kIntro)->GetIntegerFor("Rotate"));
      EXPECT_EQ(blue, ColorOf(target.get(), kIntroSquare));
    }
    ASSERT_TRUE(EPDFLayer_BeginTransaction(target.get()));
    ASSERT_TRUE(ImportPage(target.get(), capture));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(target.get()));
    EXPECT_THAT(PageOrder(target.get()), ElementsAre(kCover, kIntro, kBody));
    EXPECT_EQ(3, CountOf(target.get()));
    EXPECT_EQ(kPageTree, RefOf(target.get(), kIntro, "Parent"));
    EXPECT_EQ(90, DictOf(target.get(), kIntro)->GetIntegerFor("Rotate"));
    EXPECT_THAT(Annots(target.get(), 1), ElementsAre(kIntroSquare));
    EXPECT_EQ(red, ColorOf(target.get(), kIntroSquare));
    EXPECT_THAT(NamedPages(target.get()), ElementsAre(L"Cover=3", L"Intro=4"));
    ScopedFPDFPage page(FPDF_LoadPage(target.get(), 1));
    ASSERT_TRUE(page);
    EXPECT_EQ(1, FPDFPage_GetRotation(page.get()));
  }
}

// A page the layer made comes back at its number, over the null its delete
// left, with its square, the square's appearance and its name, also when a
// save and reopen dropped all of them; and it saves as itself afterwards.
TEST_F(EPDFPageCaptureEmbedderTest, DeletedLayerPageComesBack) {
  for (bool reopen : {false, true}) {
    SCOPED_TRACE(reopen ? "reopened between delete and import"
                        : "same session");
    ScopedFPDFDocument layer = OpenLayer();
    ASSERT_TRUE(layer);
    ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
    ASSERT_TRUE(EPDFPage_InsertBlankRaw(layer.get(), 3, 300, 300, 20));
    const uint32_t appearance = CreateSquare(layer.get(), 3, 21);
    ASSERT_TRUE(appearance);
    ASSERT_TRUE(EPDFDoc_SetNamedPage(layer.get(),
                                     GetFPDFWideString(L"Appendix").get(), 20));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
    const std::string appearance_bytes = RawBytesOf(layer.get(), appearance);

    ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
    const std::vector<uint8_t> capture = ExportPage(layer.get(), 20);
    ASSERT_FALSE(capture.empty());
    EXPECT_TRUE(HoldsObject(capture, 20));
    EXPECT_TRUE(HoldsObject(capture, 21));
    EXPECT_TRUE(HoldsObject(capture, appearance));
    ASSERT_TRUE(EPDFDoc_DeletePageByObjectNumber(layer.get(), 20));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
    EXPECT_THAT(PageOrder(layer.get()), ElementsAre(kCover, kIntro, kBody));
    EXPECT_FALSE(DictOf(layer.get(), 20));  // the null the delete left

    ScopedFPDFDocument target = reopen ? Reopen(layer.get()) : std::move(layer);
    ASSERT_TRUE(target);
    if (reopen) {
      EXPECT_FALSE(DictOf(target.get(), 21));
      EXPECT_TRUE(RawBytesOf(target.get(), appearance).empty());
    }
    ASSERT_TRUE(EPDFLayer_BeginTransaction(target.get()));
    ASSERT_TRUE(ImportPage(target.get(), capture));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(target.get()));
    EXPECT_THAT(PageOrder(target.get()),
                ElementsAre(kCover, kIntro, kBody, 20u));
    EXPECT_EQ(4, CountOf(target.get()));
    EXPECT_THAT(Annots(target.get(), 3), ElementsAre(21u));
    EXPECT_EQ(appearance, NormalAppearanceOf(target.get(), 21));
    EXPECT_EQ(appearance_bytes, RawBytesOf(target.get(), appearance));
    EXPECT_THAT(NamedPages(target.get()),
                ElementsAre(L"Appendix=20", L"Cover=3", L"Intro=4"));

    ScopedFPDFDocument saved = Reopen(target.get());
    ASSERT_TRUE(saved);
    EXPECT_THAT(PageOrder(saved.get()),
                ElementsAre(kCover, kIntro, kBody, 20u));
    EXPECT_THAT(Annots(saved.get(), 3), ElementsAre(21u));
    EXPECT_EQ(appearance, NormalAppearanceOf(saved.get(), 21));
  }
}

// A delete leaves the form alone, so the page brings its widget back into
// its /Annots, still the kid of its field; the cover's link still names it.
TEST_F(EPDFPageCaptureEmbedderTest, PageComesBackWithItsFieldsWidget) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const std::vector<uint8_t> capture = ExportPage(layer.get(), kBody);
  ASSERT_FALSE(capture.empty());
  ASSERT_TRUE(EPDFDoc_DeletePageByObjectNumber(layer.get(), kBody));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  RetainPtr<const CPDF_Dictionary> field = DictOf(layer.get(), kSignField);
  ASSERT_TRUE(field);
  EXPECT_THAT(RefsIn(field->GetArrayFor("Kids").Get()),
              ElementsAre(kSignWidget));

  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(ImportPage(layer.get(), capture));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  EXPECT_THAT(PageOrder(layer.get()), ElementsAre(kCover, kIntro, kBody));
  EXPECT_THAT(Annots(layer.get(), 2), ElementsAre(kSignWidget));
  EXPECT_EQ(kSignField, RefOf(layer.get(), kSignWidget, "Parent"));
  EXPECT_EQ(kBody, RefOf(layer.get(), kSignWidget, "P"));
  RetainPtr<const CPDF_Dictionary> link = DictOf(layer.get(), kCoverLink);
  ASSERT_TRUE(link);
  EXPECT_THAT(RefsIn(link->GetArrayFor("Dest").Get()), ElementsAre(kBody, 0u));
}

// Its place: after the page it followed while that is still in the page
// tree, wherever that page went since, else first; never twice.
TEST_F(EPDFPageCaptureEmbedderTest, ImportFindsItsPlace) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const std::vector<uint8_t> cover = ExportPage(layer.get(), kCover);
  const std::vector<uint8_t> intro = ExportPage(layer.get(), kIntro);
  const std::vector<uint8_t> body = ExportPage(layer.get(), kBody);
  ASSERT_FALSE(cover.empty());
  ASSERT_FALSE(intro.empty());
  ASSERT_FALSE(body.empty());
  EXPECT_FALSE(ImportPage(layer.get(), intro));  // it's there

  ASSERT_TRUE(EPDFDoc_DeletePageByObjectNumber(layer.get(), kCover));
  ASSERT_TRUE(EPDFDoc_DeletePageByObjectNumber(layer.get(), kIntro));
  ASSERT_TRUE(ImportPage(layer.get(), intro));  // the cover is gone: first
  EXPECT_FALSE(ImportPage(layer.get(), intro));
  EXPECT_THAT(PageOrder(layer.get()), ElementsAre(kIntro, kBody));
  ASSERT_TRUE(ImportPage(layer.get(), cover));  // it was first
  EXPECT_THAT(PageOrder(layer.get()), ElementsAre(kCover, kIntro, kBody));

  // The body follows the intro, wherever the intro is now.
  const int intro_index = 1;
  ASSERT_TRUE(FPDF_MovePages(layer.get(), &intro_index, 1, 0));
  ASSERT_TRUE(EPDFDoc_DeletePageByObjectNumber(layer.get(), kBody));
  ASSERT_TRUE(ImportPage(layer.get(), body));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  EXPECT_THAT(PageOrder(layer.get()), ElementsAre(kIntro, kBody, kCover));
  EXPECT_EQ(3, CountOf(layer.get()));
  EXPECT_THAT(NamedPages(layer.get()), ElementsAre(L"Cover=3", L"Intro=4"));
}

// A key another page took in the meantime stays with that page.
TEST_F(EPDFPageCaptureEmbedderTest, ImportLeavesAKeyAnotherPageTook) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const std::vector<uint8_t> capture = ExportPage(layer.get(), kIntro);
  ASSERT_FALSE(capture.empty());
  ASSERT_TRUE(EPDFDoc_DeletePageByObjectNumber(layer.get(), kIntro));
  ASSERT_TRUE(EPDFDoc_SetNamedPage(layer.get(),
                                   GetFPDFWideString(L"Intro").get(), kBody));
  ASSERT_TRUE(ImportPage(layer.get(), capture));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  EXPECT_THAT(PageOrder(layer.get()), ElementsAre(kCover, kIntro, kBody));
  EXPECT_THAT(NamedPages(layer.get()), ElementsAre(L"Cover=3", L"Intro=5"));
}

// A page comes back with what it took from the page tree, as its own. The
// page tree has two branches of different size, turn and resources; the
// last page of the first branch comes back at its place, which is the start
// of the second branch now, and still reads as the first branch made it.
TEST_F(EPDFPageCaptureEmbedderTest, PageKeepsWhatItInheritedFromItsBranch) {
  EPDF_ReleaseBaseDocument(base_);
  input_ = MakePdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 4 >>",
      "<< /Type /Pages /Parent 2 0 R /Kids [5 0 R 6 0 R] /Count 2 "
      "/MediaBox [0 0 200 100] /Rotate 90 /Resources 9 0 R >>",
      "<< /Type /Pages /Parent 2 0 R /Kids [7 0 R 8 0 R] /Count 2 "
      "/MediaBox [0 0 500 500] /Resources << >> >>",
      "<< /Type /Page /Parent 3 0 R >>",
      "<< /Type /Page /Parent 3 0 R >>",
      "<< /Type /Page /Parent 4 0 R >>",
      "<< /Type /Page /Parent 4 0 R >>",
      "<< /ProcSet [/PDF] >>",
  });
  base_ = EPDF_LoadMemBaseDocument(input_.data(), input_.size(), nullptr);
  ASSERT_TRUE(base_);
  for (bool reopen : {false, true}) {
    SCOPED_TRACE(reopen ? "reopened between delete and import"
                        : "same session");
    ScopedFPDFDocument layer = OpenLayer();
    ASSERT_TRUE(layer);
    ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
    const std::vector<uint8_t> capture = ExportPage(layer.get(), 6);
    ASSERT_FALSE(capture.empty());
    ASSERT_TRUE(EPDFDoc_DeletePageByObjectNumber(layer.get(), 6));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
    EXPECT_THAT(PageOrder(layer.get()), ElementsAre(5, 7, 8));

    ScopedFPDFDocument target = reopen ? Reopen(layer.get()) : std::move(layer);
    ASSERT_TRUE(target);
    ASSERT_TRUE(EPDFLayer_BeginTransaction(target.get()));
    ASSERT_TRUE(ImportPage(target.get(), capture));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(target.get()));
    EXPECT_THAT(PageOrder(target.get()), ElementsAre(5, 6, 7, 8));
    EXPECT_EQ(4u, RefOf(target.get(), 6, "Parent"));  // the other branch
    EXPECT_EQ(9u, RefOf(target.get(), 6, "Resources"));
    ScopedFPDFPage page(FPDF_LoadPage(target.get(), 1));
    ASSERT_TRUE(page);
    EXPECT_EQ(1, FPDFPage_GetRotation(page.get()));
    float left = 0;
    float bottom = 0;
    float right = 0;
    float top = 0;
    ASSERT_TRUE(FPDFPage_GetMediaBox(page.get(), &left, &bottom, &right, &top));
    EXPECT_EQ(200, right);
    EXPECT_EQ(100, top);
    // Turned a quarter, as the first branch turns its pages.
    EXPECT_EQ(100, FPDF_GetPageWidthF(page.get()));
    EXPECT_EQ(200, FPDF_GetPageHeightF(page.get()));
  }
}

// A capture names the file it was taken on when the layer knows the file's
// hash, and never makes the layer work it out.
TEST_F(EPDFPageCaptureEmbedderTest, CaptureNamesItsFileWhenTheHashIsKnown) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  const std::vector<uint8_t> unnamed = ExportPage(layer.get(), kIntro);
  ASSERT_FALSE(unnamed.empty());
  EXPECT_EQ(std::string::npos,
            std::string(unnamed.begin(), unnamed.end()).find("/Base"));
  unsigned char sha256[32] = {};
  ASSERT_TRUE(EPDFLayer_GetBaseSha256(layer.get(), sha256));
  const std::vector<uint8_t> named = ExportPage(layer.get(), kIntro);
  EXPECT_NE(std::string::npos,
            std::string(named.begin(), named.end()).find("/Base"));
  // Both come back into a layer of this file.
  for (const std::vector<uint8_t>* capture : {&unnamed, &named}) {
    ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
    ASSERT_TRUE(EPDFDoc_DeletePageByObjectNumber(layer.get(), kIntro));
    EXPECT_TRUE(ImportPage(layer.get(), *capture));
    ASSERT_TRUE(EPDFLayer_AbortTransaction(layer.get()));
  }
}

// A capture that names its file comes back only into a layer of that file:
// in another file the same numbers are other objects.
TEST_F(EPDFPageCaptureEmbedderTest, ImportRefusesACaptureOfAnotherFile) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  // The layer knows its file's hash, as a host that keeps captures makes it.
  unsigned char sha256[32] = {};
  ASSERT_TRUE(EPDFLayer_GetBaseSha256(layer.get(), sha256));
  const std::vector<uint8_t> capture = ExportPage(layer.get(), kIntro);
  ASSERT_FALSE(capture.empty());

  // The same objects, with other bytes after the end: another file.
  const std::string other = input_ + "% another file\n";
  EPDF_BASE_DOCUMENT other_base =
      EPDF_LoadMemBaseDocument(other.data(), other.size(), nullptr);
  ASSERT_TRUE(other_base);
  {
    ScopedFPDFDocument other_layer(
        EPDFLayer_OpenLayer(other_base, nullptr, nullptr, nullptr));
    ASSERT_TRUE(other_layer);
    ASSERT_TRUE(EPDFLayer_BeginTransaction(other_layer.get()));
    ASSERT_TRUE(EPDFDoc_DeletePageByObjectNumber(other_layer.get(), kIntro));
    EXPECT_FALSE(ImportPage(other_layer.get(), capture));
    ASSERT_TRUE(EPDFLayer_AbortTransaction(other_layer.get()));
  }
  EPDF_ReleaseBaseDocument(other_base);
}

// What goes back into the page tree is what the page's number holds once
// the capture is in. A save drops the null a layer page's delete left, so
// its number is free again; an outline item that took it never becomes a
// page.
TEST_F(EPDFPageCaptureEmbedderTest,
       ImportRefusesWhenItsNumberHoldsSomethingElse) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(EPDFPage_InsertBlankRaw(layer.get(), 3, 300, 300, 20));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const std::vector<uint8_t> capture = ExportPage(layer.get(), 20);
  ASSERT_FALSE(capture.empty());
  ASSERT_TRUE(EPDFDoc_DeletePageByObjectNumber(layer.get(), 20));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));

  ScopedFPDFDocument reopened = Reopen(layer.get());
  ASSERT_TRUE(reopened);
  ASSERT_TRUE(EPDFLayer_RaiseLastObjectNumber(reopened.get(), kRaised));
  ASSERT_TRUE(EPDFLayer_BeginTransaction(reopened.get()));
  ScopedFPDFWideString title = GetFPDFWideString(L"Taken");
  ASSERT_EQ(20u, EPDFOutline_CreateItem(reopened.get(), 20, 0, 0, title.get()));
  EXPECT_FALSE(ImportPage(reopened.get(), capture));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(reopened.get()));
  EXPECT_THAT(PageOrder(reopened.get()), ElementsAre(kCover, kIntro, kBody));
}

// A page that comes back under the node it was under takes nothing as its
// own: its dictionary reads as it did, so what was digested of it still
// matches.
TEST_F(EPDFPageCaptureEmbedderTest, PageBackUnderItsNodeGainsNoKeys) {
  EPDF_ReleaseBaseDocument(base_);
  input_ = MakePdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 /MediaBox [0 0 200 100] "
      "/Resources << >> >>",
      "<< /Type /Page /Parent 2 0 R >>",
      "<< /Type /Page /Parent 2 0 R >>",
  });
  base_ = EPDF_LoadMemBaseDocument(input_.data(), input_.size(), nullptr);
  ASSERT_TRUE(base_);
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  CPDF_Document* pdf = CPDFDocumentFromFPDFDocument(layer.get());
  const std::string before = ObjectGraph(pdf).at(4);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const std::vector<uint8_t> capture = ExportPage(layer.get(), 4);
  ASSERT_FALSE(capture.empty());
  ASSERT_TRUE(EPDFDoc_DeletePageByObjectNumber(layer.get(), 4));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(ImportPage(layer.get(), capture));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  EXPECT_THAT(PageOrder(layer.get()), ElementsAre(3, 4));
  EXPECT_EQ(before, ObjectGraph(pdf).at(4));
}

// A capture holds its page, never another page, the page tree or the
// catalog: the cover links to the body, which the layer turned, and reaches
// the page tree and the catalog, which the delete changed, through a key a
// capture follows.
TEST_F(EPDFPageCaptureEmbedderTest, CaptureHoldsNoOtherPage) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(EPDFDoc_SetPageRotationByObjectNumber(layer.get(), kCover, 1));
  CPDF_Document* pdf = CPDFDocumentFromFPDFDocument(layer.get());
  RetainPtr<CPDF_Array> reach =
      WritableDict(layer.get(), kCover)->SetNewFor<CPDF_Array>("Reach");
  reach->AppendNew<CPDF_Reference>(pdf, 1);
  reach->AppendNew<CPDF_Reference>(pdf, kPageTree);
  ASSERT_TRUE(EPDFDoc_SetPageRotationByObjectNumber(layer.get(), kBody, 2));
  ASSERT_TRUE(EPDFDoc_DeletePageByObjectNumber(layer.get(), kIntro));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  const std::vector<uint8_t> capture = ExportPage(layer.get(), kCover);
  ASSERT_FALSE(capture.empty());
  EXPECT_TRUE(HoldsObject(capture, kCover));
  EXPECT_FALSE(HoldsObject(capture, kBody));
  EXPECT_FALSE(HoldsObject(capture, kPageTree));
  EXPECT_FALSE(HoldsObject(capture, 1));  // the catalog
}

// An import that the transaction then drops leaves the page out.
TEST_F(EPDFPageCaptureEmbedderTest, AbortedImportLeavesThePageOut) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const std::vector<uint8_t> capture = ExportPage(layer.get(), kIntro);
  ASSERT_TRUE(EPDFDoc_DeletePageByObjectNumber(layer.get(), kIntro));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));

  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(ImportPage(layer.get(), capture));
  ASSERT_TRUE(EPDFLayer_AbortTransaction(layer.get()));
  EXPECT_THAT(PageOrder(layer.get()), ElementsAre(kCover, kBody));
  EXPECT_EQ(2, CountOf(layer.get()));
  EXPECT_THAT(NamedPages(layer.get()), ElementsAre(L"Cover=3"));
}

TEST_F(EPDFPageCaptureEmbedderTest, CapturesNeedAPageAndALayer) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  EXPECT_TRUE(ExportPage(layer.get(), 0).empty());
  EXPECT_TRUE(ExportPage(layer.get(), 1).empty());  // the catalog
  EXPECT_TRUE(ExportPage(layer.get(), kPageTree).empty());
  EXPECT_TRUE(ExportPage(layer.get(), kIntroSquare).empty());
  EXPECT_TRUE(ExportPage(layer.get(), 99).empty());
  // Turned, so the capture holds the page: cutting its end leaves an object
  // without `endobj`.
  ASSERT_TRUE(EPDFDoc_SetPageRotationByObjectNumber(layer.get(), kIntro, 1));
  const std::vector<uint8_t> capture = ExportPage(layer.get(), kIntro);
  ASSERT_TRUE(HoldsObject(capture, kIntro));
  const std::vector<uint8_t> annots = ExportAnnots(layer.get(), 1, {0});
  ASSERT_FALSE(annots.empty());

  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(EPDFDoc_DeletePageByObjectNumber(layer.get(), kIntro));
  EXPECT_TRUE(ExportPage(layer.get(), kIntro).empty());  // out of the tree
  EXPECT_FALSE(ImportPage(layer.get(), annots));  // another kind
  const std::vector<uint8_t> cut(capture.begin(), capture.end() - 4);
  EXPECT_FALSE(ImportPage(layer.get(), cut));
  EXPECT_FALSE(ImportPage(layer.get(), {}));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  EXPECT_FALSE(ImportPage(layer.get(), capture));  // outside a transaction
  EXPECT_THAT(PageOrder(layer.get()), ElementsAre(kCover, kBody));

  // Plain in layer mode too: a plain document has no captures.
  ScopedFPDFDocument plain(
      FPDF_LoadMemDocument(input_.data(), input_.size(), nullptr));
  ASSERT_TRUE(plain);
  EXPECT_TRUE(ExportPage(plain.get(), kIntro).empty());
}

namespace {

// One page and two embedded files: a.txt, whose file specification is an
// object of its own (4, its stream 5), and b.txt, whose specification is
// written in the tree (its stream 6).
std::string MakeAttachmentsDocument() {
  return MakePdf({
      "<< /Type /Catalog /Pages 2 0 R /Names << /EmbeddedFiles 7 0 R >> >>",
      "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 300] >>",
      "<< /Type /Filespec /F (a.txt) /UF (a.txt) /EF << /F 5 0 R >> >>",
      "<< /Type /EmbeddedFile /Length 5 >>\nstream\nhello\nendstream",
      "<< /Type /EmbeddedFile /Length 3 >>\nstream\nbye\nendstream",
      "<< /Names [(a.txt) 4 0 R (b.txt) << /Type /Filespec /F (b.txt) "
      "/UF (b.txt) /EF << /F 6 0 R >> >>] >>",
  });
}

// The same files in a tree with two leaves: a.txt in the first, b.txt in
// the second.
std::string MakeAttachmentsTreeDocument() {
  return MakePdf({
      "<< /Type /Catalog /Pages 2 0 R /Names << /EmbeddedFiles 7 0 R >> >>",
      "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 300] >>",
      "<< /Type /Filespec /F (a.txt) /UF (a.txt) /EF << /F 5 0 R >> >>",
      "<< /Type /EmbeddedFile /Length 5 >>\nstream\nhello\nendstream",
      "<< /Type /EmbeddedFile /Length 3 >>\nstream\nbye\nendstream",
      "<< /Kids [8 0 R 9 0 R] >>",
      "<< /Limits [(a.txt) (a.txt)] /Names [(a.txt) 4 0 R] >>",
      "<< /Limits [(b.txt) (b.txt)] /Names [(b.txt) 10 0 R] >>",
      "<< /Type /Filespec /F (b.txt) /UF (b.txt) /EF << /F 6 0 R >> >>",
  });
}

// The keys of |doc|'s embedded files, in tree order.
std::vector<std::wstring> AttachmentKeys(FPDF_DOCUMENT doc) {
  std::vector<std::wstring> keys;
  for (int i = 0; i < FPDFDoc_GetAttachmentCount(doc); ++i) {
    const unsigned long length = EPDFDoc_GetAttachmentKey(doc, i, nullptr, 0);
    std::vector<FPDF_WCHAR> buffer = GetFPDFWideStringBuffer(length);
    EPDFDoc_GetAttachmentKey(doc, i, buffer.data(), length);
    keys.push_back(GetPlatformWString(buffer.data()));
  }
  return keys;
}

// The decoded bytes of the file under |key|, or "(none)".
std::string AttachmentContent(FPDF_DOCUMENT doc, const wchar_t* key) {
  ScopedFPDFWideString name = GetFPDFWideString(key);
  const int index = EPDFDoc_GetAttachmentIndexByKey(doc, name.get());
  FPDF_ATTACHMENT attachment =
      index >= 0 ? FPDFDoc_GetAttachment(doc, index) : nullptr;
  unsigned long length = 0;
  if (!attachment || !FPDFAttachment_GetFile(attachment, nullptr, 0, &length)) {
    return "(none)";
  }
  std::string bytes(length, '\0');
  FPDFAttachment_GetFile(attachment, bytes.data(), length, &length);
  return bytes;
}

bool DeleteAttachment(FPDF_DOCUMENT doc, const wchar_t* key) {
  ScopedFPDFWideString name = GetFPDFWideString(key);
  const int index = EPDFDoc_GetAttachmentIndexByKey(doc, name.get());
  return index >= 0 && FPDFDoc_DeleteAttachment(doc, index);
}

// Adds |key| with |content| and returns its file specification's number.
uint32_t AddAttachment(FPDF_DOCUMENT doc,
                       const wchar_t* key,
                       const std::string& content) {
  ScopedFPDFWideString name = GetFPDFWideString(key);
  FPDF_ATTACHMENT attachment = FPDFDoc_AddAttachment(doc, name.get());
  if (!attachment || !FPDFAttachment_SetFile(attachment, doc, content.data(),
                                             content.size())) {
    return 0;
  }
  return CPDFObjectFromFPDFAttachment(attachment)->GetObjNum();
}

std::vector<uint8_t> ExportAttachment(FPDF_DOCUMENT doc, const wchar_t* key) {
  ScopedFPDFWideString name = GetFPDFWideString(key);
  unsigned long size = 0;
  void* buffer = EPDFAttachment_ExportRawToOwnedBuffer(doc, name.get(), &size);
  return Take(buffer, size);
}

std::vector<uint8_t> CanonicalAttachment(FPDF_DOCUMENT doc,
                                         const wchar_t* key) {
  ScopedFPDFWideString name = GetFPDFWideString(key);
  unsigned long size = 0;
  void* buffer =
      EPDFAttachment_ExportCanonicalToOwnedBuffer(doc, name.get(), &size);
  return Take(buffer, size);
}

bool ImportAttachment(FPDF_DOCUMENT doc, const std::vector<uint8_t>& capture) {
  return EPDFAttachment_ImportRaw(doc, capture.data(),
                                  static_cast<unsigned long>(capture.size()));
}

}  // namespace

class EPDFAttachmentCaptureEmbedderTest : public EmbedderTest {
 protected:
  void TearDown() override {
    if (base_) {
      EPDF_ReleaseBaseDocument(base_);
    }
    EmbedderTest::TearDown();
  }

  ScopedFPDFDocument OpenLayer(std::string bytes = MakeAttachmentsDocument()) {
    input_ = std::move(bytes);
    base_ = EPDF_LoadMemBaseDocument(input_.data(), input_.size(), nullptr);
    if (!base_) {
      return nullptr;
    }
    ScopedFPDFDocument layer(
        EPDFLayer_OpenLayer(base_, nullptr, nullptr, nullptr));
    if (layer && !EPDFLayer_RaiseLastObjectNumber(layer.get(), kRaised)) {
      return nullptr;
    }
    return layer;
  }

  // The layer saved and opened again: what nothing reaches is gone.
  ScopedFPDFDocument Reopen(FPDF_DOCUMENT layer) {
    ClearString();
    EXPECT_TRUE(EPDFLayer_SaveLayerArtifact(layer, this, nullptr));
    artifact_ = GetString();
    FPDF_FILEACCESS access = {};
    access.m_FileLen = artifact_.size();
    access.m_GetBlock = GetBlockFromString;
    access.m_Param = &artifact_;
    EPDFLayerOpenStatus status = EPDFLayerOpenStatus_kOpenFailed;
    ScopedFPDFDocument reopened(
        EPDFLayer_OpenLayerArtifact(base_, &access, nullptr, &status));
    EXPECT_EQ(EPDFLayerOpenStatus_kSuccess, status);
    return reopened;
  }

  std::string input_;
  std::string artifact_;
  EPDF_BASE_DOCUMENT base_ = nullptr;
};

// A file of the uploaded file comes back under its key, with its bytes:
// one whose specification is an object of its own, and one written in the
// tree. Neither was edited, so the capture holds no copy of them.
TEST_F(EPDFAttachmentCaptureEmbedderTest, FileAttachmentsComeBack) {
  for (const wchar_t* key : {L"a.txt", L"b.txt"}) {
    SCOPED_TRACE(GetPlatformString(GetFPDFWideString(key).get()));
    ScopedFPDFDocument layer = OpenLayer();
    ASSERT_TRUE(layer);
    ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
    const std::vector<uint8_t> capture = ExportAttachment(layer.get(), key);
    ASSERT_FALSE(capture.empty());
    ASSERT_TRUE(DeleteAttachment(layer.get(), key));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
    EXPECT_EQ(1u, AttachmentKeys(layer.get()).size());

    ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
    ASSERT_TRUE(ImportAttachment(layer.get(), capture));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
    EXPECT_THAT(AttachmentKeys(layer.get()), ElementsAre(L"a.txt", L"b.txt"));
    EXPECT_EQ("hello", AttachmentContent(layer.get(), L"a.txt"));
    EXPECT_EQ("bye", AttachmentContent(layer.get(), L"b.txt"));
  }
}

// A file the layer added comes back with its bytes, also when a save and
// reopen dropped it, which nothing reached once it was deleted.
TEST_F(EPDFAttachmentCaptureEmbedderTest, LayerAttachmentComesBack) {
  for (bool reopen : {false, true}) {
    SCOPED_TRACE(reopen ? "reopened between delete and import"
                        : "same session");
    ScopedFPDFDocument layer = OpenLayer();
    ASSERT_TRUE(layer);
    ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
    ASSERT_TRUE(AddAttachment(layer.get(), L"c.txt", "made here"));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));

    ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
    const std::vector<uint8_t> capture =
        ExportAttachment(layer.get(), L"c.txt");
    ASSERT_FALSE(capture.empty());
    ASSERT_TRUE(DeleteAttachment(layer.get(), L"c.txt"));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));

    ScopedFPDFDocument target = reopen ? Reopen(layer.get()) : std::move(layer);
    ASSERT_TRUE(target);
    EXPECT_EQ("(none)", AttachmentContent(target.get(), L"c.txt"));
    ASSERT_TRUE(EPDFLayer_BeginTransaction(target.get()));
    ASSERT_TRUE(ImportAttachment(target.get(), capture));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(target.get()));
    EXPECT_THAT(AttachmentKeys(target.get()),
                ElementsAre(L"a.txt", L"b.txt", L"c.txt"));
    EXPECT_EQ("made here", AttachmentContent(target.get(), L"c.txt"));
  }
}

// A file comes back into the leaf of a tree with kids where its key goes.
TEST_F(EPDFAttachmentCaptureEmbedderTest, ComesBackIntoATreeWithKids) {
  ScopedFPDFDocument layer = OpenLayer(MakeAttachmentsTreeDocument());
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const std::vector<uint8_t> capture = ExportAttachment(layer.get(), L"b.txt");
  ASSERT_FALSE(capture.empty());
  ASSERT_TRUE(DeleteAttachment(layer.get(), L"b.txt"));
  ASSERT_TRUE(ImportAttachment(layer.get(), capture));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  EXPECT_THAT(AttachmentKeys(layer.get()), ElementsAre(L"a.txt", L"b.txt"));
  EXPECT_EQ("bye", AttachmentContent(layer.get(), L"b.txt"));
}

// A key another file took since stays with it.
TEST_F(EPDFAttachmentCaptureEmbedderTest, ImportLeavesAKeyAnotherFileTook) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const std::vector<uint8_t> capture = ExportAttachment(layer.get(), L"a.txt");
  ASSERT_TRUE(DeleteAttachment(layer.get(), L"a.txt"));
  ASSERT_TRUE(AddAttachment(layer.get(), L"a.txt", "someone else's"));
  EXPECT_FALSE(ImportAttachment(layer.get(), capture));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  EXPECT_EQ("someone else's", AttachmentContent(layer.get(), L"a.txt"));
}

// What goes back under the key is what the file specification's number
// holds once the capture is in. A save drops a deleted layer file, so its
// number is free again; an outline item that took it never becomes a file.
TEST_F(EPDFAttachmentCaptureEmbedderTest,
       ImportRefusesWhenItsNumberHoldsSomethingElse) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const uint32_t spec = AddAttachment(layer.get(), L"c.txt", "made here");
  ASSERT_TRUE(spec);
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  const std::vector<uint8_t> capture = ExportAttachment(layer.get(), L"c.txt");
  ASSERT_TRUE(DeleteAttachment(layer.get(), L"c.txt"));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));

  ScopedFPDFDocument reopened = Reopen(layer.get());
  ASSERT_TRUE(reopened);
  ASSERT_TRUE(EPDFLayer_RaiseLastObjectNumber(reopened.get(), kRaised));
  ASSERT_TRUE(EPDFLayer_BeginTransaction(reopened.get()));
  ScopedFPDFWideString title = GetFPDFWideString(L"Taken");
  ASSERT_EQ(spec,
            EPDFOutline_CreateItem(reopened.get(), spec, 0, 0, title.get()));
  EXPECT_FALSE(ImportAttachment(reopened.get(), capture));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(reopened.get()));
  EXPECT_THAT(AttachmentKeys(reopened.get()), ElementsAre(L"a.txt", L"b.txt"));
}

// A file reads the same while it is the same file: across a save and reopen,
// and when its capture brought it back. Another file under its key, with the
// same bytes, reads differently.
TEST_F(EPDFAttachmentCaptureEmbedderTest, CanonicalBytesTellTheSameFile) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  ASSERT_TRUE(AddAttachment(layer.get(), L"c.txt", "made here"));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  const std::vector<uint8_t> made = CanonicalAttachment(layer.get(), L"c.txt");
  const std::vector<uint8_t> inline_file =
      CanonicalAttachment(layer.get(), L"b.txt");
  ASSERT_FALSE(made.empty());
  ASSERT_FALSE(inline_file.empty());
  EXPECT_NE(made, CanonicalAttachment(layer.get(), L"a.txt"));

  ScopedFPDFDocument reopened = Reopen(layer.get());
  ASSERT_TRUE(reopened);
  EXPECT_EQ(made, CanonicalAttachment(reopened.get(), L"c.txt"));
  EXPECT_EQ(inline_file, CanonicalAttachment(reopened.get(), L"b.txt"));

  ASSERT_TRUE(EPDFLayer_RaiseLastObjectNumber(reopened.get(), kRaised));
  for (const wchar_t* key : {L"c.txt", L"b.txt"}) {
    SCOPED_TRACE(GetPlatformString(GetFPDFWideString(key).get()));
    const std::vector<uint8_t> before =
        CanonicalAttachment(reopened.get(), key);
    ASSERT_TRUE(EPDFLayer_BeginTransaction(reopened.get()));
    const std::vector<uint8_t> capture = ExportAttachment(reopened.get(), key);
    ASSERT_TRUE(DeleteAttachment(reopened.get(), key));
    EXPECT_TRUE(CanonicalAttachment(reopened.get(), key).empty());
    ASSERT_TRUE(ImportAttachment(reopened.get(), capture));
    ASSERT_TRUE(EPDFLayer_CommitTransaction(reopened.get()));
    EXPECT_EQ(before, CanonicalAttachment(reopened.get(), key));
  }

  ASSERT_TRUE(EPDFLayer_BeginTransaction(reopened.get()));
  ASSERT_TRUE(DeleteAttachment(reopened.get(), L"c.txt"));
  ASSERT_TRUE(AddAttachment(reopened.get(), L"c.txt", "made here"));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(reopened.get()));
  EXPECT_NE(made, CanonicalAttachment(reopened.get(), L"c.txt"));

  EXPECT_TRUE(CanonicalAttachment(reopened.get(), L"none.txt").empty());
  // Plain in layer mode too: a plain document has no captures.
  ScopedFPDFDocument plain(
      FPDF_LoadMemDocument(input_.data(), input_.size(), nullptr));
  ASSERT_TRUE(plain);
  EXPECT_TRUE(CanonicalAttachment(plain.get(), L"a.txt").empty());
}

TEST_F(EPDFAttachmentCaptureEmbedderTest, CapturesNeedAFileAndALayer) {
  ScopedFPDFDocument layer = OpenLayer();
  ASSERT_TRUE(layer);
  EXPECT_TRUE(ExportAttachment(layer.get(), L"none.txt").empty());
  EXPECT_TRUE(ExportAttachment(layer.get(), L"").empty());
  const std::vector<uint8_t> capture = ExportAttachment(layer.get(), L"a.txt");
  ASSERT_FALSE(capture.empty());
  ASSERT_TRUE(DeleteAttachment(layer.get(), L"a.txt"));
  EXPECT_FALSE(
      ImportAttachment(layer.get(), capture));  // outside a transaction
  ASSERT_TRUE(EPDFLayer_BeginTransaction(layer.get()));
  EXPECT_FALSE(ImportAttachment(layer.get(), {}));
  const std::vector<uint8_t> cut(capture.begin(), capture.end() - 4);
  EXPECT_FALSE(ImportAttachment(layer.get(), cut));
  // A capture of another kind, and a file capture as another kind.
  EXPECT_FALSE(EPDFPage_ImportRaw(layer.get(), capture.data(),
                                  static_cast<unsigned long>(capture.size())));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(layer.get()));
  EXPECT_THAT(AttachmentKeys(layer.get()), ElementsAre(L"b.txt"));

  // Plain in layer mode too: a plain document has no captures.
  ScopedFPDFDocument plain(
      FPDF_LoadMemDocument(input_.data(), input_.size(), nullptr));
  ASSERT_TRUE(plain);
  EXPECT_TRUE(ExportAttachment(plain.get(), L"a.txt").empty());
}
