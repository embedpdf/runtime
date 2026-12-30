// Copyright 2026 CloudPDF LTD
// SPDX-License-Identifier: Apache-2.0

#include "public/epdf_form.h"

#include <set>
#include <string>
#include <vector>

#include "constants/annotation_flags.h"
#include "constants/form_fields.h"
#include "constants/form_flags.h"
#include "core/fpdfapi/parser/cpdf_array.h"
#include "core/fpdfapi/parser/cpdf_boolean.h"
#include "core/fpdfapi/parser/cpdf_dictionary.h"
#include "core/fpdfapi/parser/cpdf_document.h"
#include "core/fpdfapi/parser/cpdf_name.h"
#include "core/fpdfapi/parser/cpdf_number.h"
#include "core/fpdfapi/parser/cpdf_reference.h"
#include "core/fpdfapi/parser/cpdf_stream.h"
#include "core/fpdfapi/parser/cpdf_stream_acc.h"
#include "core/fpdfapi/parser/cpdf_string.h"
#include "core/fpdfapi/parser/fpdf_parser_utility.h"
#include "fpdfsdk/cpdfsdk_helpers.h"
#include "fpdfsdk/epdf_edit_test_util.h"
#include "public/epdf_action.h"
#include "public/epdf_annot.h"
#include "public/epdf_layer.h"
#include "public/epdf_save.h"
#include "public/fpdf_annot.h"
#include "public/fpdf_save.h"
#include "public/fpdfview.h"
#include "testing/embedder_test.h"
#include "testing/embedpdf_form_writes.h"
#include "testing/fx_string_testhelpers.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "testing/test_loader.h"
#include "testing/utils/file_util.h"
#include "testing/utils/path_service.h"

namespace {

using WideStringGetter = unsigned long (*)(EPDF_FORM_MODEL,
                                           int,
                                           FPDF_WCHAR*,
                                           unsigned long);

std::wstring GetWideString(WideStringGetter getter,
                           EPDF_FORM_MODEL model,
                           int field_index) {
  unsigned long length_bytes = getter(model, field_index, nullptr, 0);
  if (length_bytes == 0) {
    return std::wstring();
  }
  std::vector<FPDF_WCHAR> buffer = GetFPDFWideStringBuffer(length_bytes);
  EXPECT_EQ(length_bytes,
            getter(model, field_index, buffer.data(), length_bytes));
  return GetPlatformWString(buffer.data());
}

using FieldValueGetter =
    unsigned long (*)(EPDF_FORM_MODEL, int, int, FPDF_WCHAR*, unsigned long);

std::wstring GetFieldValue(FieldValueGetter getter,
                           EPDF_FORM_MODEL model,
                           int field_index,
                           int value_index = 0) {
  unsigned long length_bytes =
      getter(model, field_index, value_index, nullptr, 0);
  if (length_bytes == 0) {
    return std::wstring();
  }
  std::vector<FPDF_WCHAR> buffer = GetFPDFWideStringBuffer(length_bytes);
  EXPECT_EQ(length_bytes, getter(model, field_index, value_index, buffer.data(),
                                 length_bytes));
  return GetPlatformWString(buffer.data());
}

std::wstring GetCurrentFieldValue(EPDF_FORM_MODEL model,
                                  int field_index,
                                  int value_index = 0) {
  return GetFieldValue(EPDFForm_GetFieldValueAt, model, field_index,
                       value_index);
}

std::wstring GetDefaultFieldValue(EPDF_FORM_MODEL model,
                                  int field_index,
                                  int value_index = 0) {
  return GetFieldValue(EPDFForm_GetFieldDefaultValueAt, model, field_index,
                       value_index);
}

std::wstring GetWidgetExportValue(EPDF_FORM_MODEL model,
                                  int field_index,
                                  int widget_index) {
  unsigned long length_bytes = EPDFForm_GetFieldWidgetExportValue(
      model, field_index, widget_index, nullptr, 0);
  if (length_bytes == 0) {
    return std::wstring();
  }
  std::vector<FPDF_WCHAR> buffer = GetFPDFWideStringBuffer(length_bytes);
  EXPECT_EQ(length_bytes,
            EPDFForm_GetFieldWidgetExportValue(model, field_index, widget_index,
                                               buffer.data(), length_bytes));
  return GetPlatformWString(buffer.data());
}

std::string GetWidgetOnState(EPDF_FORM_MODEL model,
                             int field_index,
                             int widget_index) {
  unsigned long length_bytes = EPDFForm_GetFieldWidgetOnState(
      model, field_index, widget_index, nullptr, 0);
  if (length_bytes == 0) {
    return std::string();
  }
  std::vector<char> buffer(length_bytes);
  EXPECT_EQ(length_bytes,
            EPDFForm_GetFieldWidgetOnState(model, field_index, widget_index,
                                           buffer.data(), length_bytes));
  // |length_bytes| includes the trailing NUL.
  return std::string(buffer.data());
}

RetainPtr<const CPDF_Dictionary> GetEffectiveIndirectDictionary(
    FPDF_DOCUMENT document,
    uint32_t object_number) {
  CPDF_Document* doc = CPDFDocumentFromFPDFDocument(document);
  return doc ? ToDictionary(doc->GetOrParseIndirectObject(object_number))
             : nullptr;
}

RetainPtr<CPDF_Dictionary> GetMutableIndirectDictionary(
    FPDF_DOCUMENT document,
    uint32_t object_number) {
  CPDF_Document* doc = CPDFDocumentFromFPDFDocument(document);
  return doc ? ToDictionary(doc->GetMutableIndirectObject(object_number))
             : nullptr;
}

std::wstring GetEffectiveWidgetAppearance(FPDF_DOCUMENT document,
                                          uint32_t widget_object_number) {
  RetainPtr<const CPDF_Dictionary> widget =
      GetEffectiveIndirectDictionary(document, widget_object_number);
  RetainPtr<const CPDF_Dictionary> appearance =
      widget ? widget->GetDictFor("AP") : nullptr;
  RetainPtr<const CPDF_Stream> normal =
      appearance ? appearance->GetStreamFor("N") : nullptr;
  if (!normal) {
    return std::wstring();
  }
  const WideString text = normal->GetUnicodeText();
  return std::wstring(text.c_str(), text.GetLength());
}

int FieldIndexByName(EPDF_FORM_MODEL model, const wchar_t* name) {
  for (int i = 0; i < EPDFForm_CountFields(model); ++i) {
    if (GetWideString(EPDFForm_GetFieldName, model, i) == name) {
      return i;
    }
  }
  return -1;
}

// Write one value (EPDF_FORM_VALUE_SCALAR) as a field's /V or /DV.
bool SetOneValue(FPDF_DOCUMENT document,
                 uint32_t field_objnum,
                 const std::wstring& text) {
  ScopedFPDFWideString value = GetFPDFWideString(text);
  FPDF_WIDESTRING values[] = {value.get()};
  return EPDFForm_SetFieldValue(document, field_objnum, EPDF_FORM_VALUE_SCALAR,
                                values, 1);
}

bool SetOneDefault(FPDF_DOCUMENT document,
                   uint32_t field_objnum,
                   const std::wstring& text) {
  ScopedFPDFWideString value = GetFPDFWideString(text);
  FPDF_WIDESTRING values[] = {value.get()};
  return EPDFForm_SetFieldDefaultValue(document, field_objnum,
                                       EPDF_FORM_VALUE_SCALAR, values, 1);
}

class EPDFFormEmbedderTest : public EmbedderTest {
 protected:
  // A base document plus a fresh empty layer over it, for delta assertions.
  struct LayerDoc {
    std::vector<uint8_t> bytes;
    EPDF_BASE_DOCUMENT base = nullptr;
    FPDF_DOCUMENT layer = nullptr;

    ~LayerDoc() {
      if (layer) {
        FPDF_CloseDocument(layer);
      }
      if (base) {
        EPDF_ReleaseBaseDocument(base);
      }
    }
  };

  bool OpenLayer(const char* file_name, LayerDoc* out) {
    std::string file_path = PathService::GetTestFilePath(file_name);
    if (file_path.empty()) {
      return false;
    }
    out->bytes = GetFileContents(file_path.c_str());
    return OpenLayerOverBytes(out);
  }

  bool OpenLayerFromMemory(const std::string& contents, LayerDoc* out) {
    out->bytes.assign(contents.begin(), contents.end());
    return OpenLayerOverBytes(out);
  }

 private:
  bool OpenLayerOverBytes(LayerDoc* out) {
    if (out->bytes.empty()) {
      return false;
    }
    out->base = EPDF_LoadMemBaseDocument(
        out->bytes.data(), static_cast<int>(out->bytes.size()), nullptr);
    if (!out->base) {
      return false;
    }
    EPDFLayerOpenStatus status;
    out->layer = EPDFLayer_OpenLayer(out->base, nullptr, nullptr, &status);
    return out->layer && status == EPDFLayerOpenStatus_kSuccess;
  }
};

}  // namespace

TEST_F(EPDFFormEmbedderTest, NoFormYieldsEmptyModel) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));
  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  EXPECT_EQ(EPDF_FORMKIND_NONE, EPDFForm_GetFormKind(model));
  EXPECT_FALSE(EPDFForm_GetNeedAppearances(model));
  EXPECT_EQ(0, EPDFForm_CountFields(model));
  EPDFForm_CloseModel(model);
}

TEST_F(EPDFFormEmbedderTest, TextFormModel) {
  ASSERT_TRUE(OpenDocument("text_form.pdf"));
  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  EXPECT_EQ(EPDF_FORMKIND_ACROFORM, EPDFForm_GetFormKind(model));
  ASSERT_EQ(1, EPDFForm_CountFields(model));

  EXPECT_EQ(EPDF_FORMFIELD_FAMILY_TEXT, EPDFForm_GetFieldFamily(model, 0));
  EXPECT_EQ(EPDF_FORMFIELD_ORIGIN_ACROFORM, EPDFForm_GetFieldOrigin(model, 0));
  EXPECT_EQ(L"Text Box", GetWideString(EPDFForm_GetFieldName, model, 0));
  EXPECT_EQ(4u, EPDFForm_GetFieldObjNum(model, 0));

  // Merged field/widget dictionary: one widget sharing the field's object
  // number, placed on the page (object 3).
  ASSERT_EQ(1, EPDFForm_CountFieldWidgets(model, 0));
  EXPECT_EQ(4u, EPDFForm_GetFieldWidgetObjNum(model, 0, 0));
  EXPECT_EQ(3u, EPDFForm_GetFieldWidgetPageObjNum(model, 0, 0));
  FS_RECTF rect;
  ASSERT_TRUE(EPDFForm_GetFieldWidgetRect(model, 0, 0, &rect));
  EXPECT_FLOAT_EQ(100.0f, rect.left);
  EXPECT_FLOAT_EQ(100.0f, rect.bottom);
  EXPECT_FLOAT_EQ(200.0f, rect.right);
  EXPECT_FLOAT_EQ(130.0f, rect.top);
  EXPECT_FALSE(EPDFForm_GetFieldWidgetRect(model, 0, 1, &rect));
  EXPECT_EQ(0, EPDFForm_GetFieldIndexForWidget(model, 4u));
  EXPECT_EQ(0, EPDFForm_GetFieldIndexByObjNum(model, 4u));
  EPDFForm_CloseModel(model);
}

TEST_F(EPDFFormEmbedderTest, TypedValueSnapshotPreservesPdfShapes) {
  ASSERT_TRUE(OpenDocument("listbox_form.pdf"));

  RetainPtr<CPDF_Dictionary> multi =
      GetMutableIndirectDictionary(document(), 12u);
  ASSERT_TRUE(multi);
  RetainPtr<CPDF_Array> defaults =
      multi->SetNewFor<CPDF_Array>(pdfium::form_fields::kDV);
  defaults->AppendNew<CPDF_String>(L"Alpha");
  defaults->AppendNew<CPDF_String>(L"Gamma");

  RetainPtr<CPDF_Dictionary> empty_array =
      GetMutableIndirectDictionary(document(), 9u);
  ASSERT_TRUE(empty_array);
  empty_array->SetNewFor<CPDF_Array>(pdfium::form_fields::kDV);

  RetainPtr<CPDF_Dictionary> malformed =
      GetMutableIndirectDictionary(document(), 10u);
  ASSERT_TRUE(malformed);
  malformed->SetNewFor<CPDF_Number>(pdfium::form_fields::kV, 7);
  malformed->SetNewFor<CPDF_Dictionary>(pdfium::form_fields::kDV);

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);

  int field = EPDFForm_GetFieldIndexByObjNum(model, 12u);
  ASSERT_GE(field, 0);
  EXPECT_EQ(EPDF_FORM_VALUE_ARRAY, EPDFForm_GetFieldValueKind(model, field));
  ASSERT_EQ(2, EPDFForm_CountFieldValues(model, field));
  EXPECT_EQ(L"Epsilon", GetCurrentFieldValue(model, field, 0));
  EXPECT_EQ(L"Gamma", GetCurrentFieldValue(model, field, 1));
  EXPECT_EQ(EPDF_FORM_VALUE_ARRAY,
            EPDFForm_GetFieldDefaultValueKind(model, field));
  ASSERT_EQ(2, EPDFForm_CountFieldDefaultValues(model, field));
  EXPECT_EQ(L"Alpha", GetDefaultFieldValue(model, field, 0));
  EXPECT_EQ(L"Gamma", GetDefaultFieldValue(model, field, 1));
  EXPECT_EQ(0u, EPDFForm_GetFieldValueAt(model, field, 2, nullptr, 0));

  field = EPDFForm_GetFieldIndexByObjNum(model, 9u);
  ASSERT_GE(field, 0);
  EXPECT_EQ(EPDF_FORM_VALUE_SCALAR, EPDFForm_GetFieldValueKind(model, field));
  EXPECT_EQ(L"Banana", GetCurrentFieldValue(model, field));
  EXPECT_EQ(EPDF_FORM_VALUE_ARRAY,
            EPDFForm_GetFieldDefaultValueKind(model, field));
  EXPECT_EQ(0, EPDFForm_CountFieldDefaultValues(model, field));

  field = EPDFForm_GetFieldIndexByObjNum(model, 10u);
  ASSERT_GE(field, 0);
  EXPECT_EQ(EPDF_FORM_VALUE_UNSUPPORTED,
            EPDFForm_GetFieldValueKind(model, field));
  EXPECT_EQ(0, EPDFForm_CountFieldValues(model, field));
  EXPECT_EQ(EPDF_FORM_VALUE_UNSUPPORTED,
            EPDFForm_GetFieldDefaultValueKind(model, field));
  EXPECT_EQ(0, EPDFForm_CountFieldDefaultValues(model, field));

  EXPECT_EQ(EPDF_FORM_VALUE_NONE, EPDFForm_GetFieldValueKind(nullptr, 0));
  EXPECT_EQ(0, EPDFForm_CountFieldValues(nullptr, 0));
  EPDFForm_CloseModel(model);
}

TEST_F(EPDFFormEmbedderTest, ClickFormModel) {
  ASSERT_TRUE(OpenDocument("click_form.pdf"));
  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  EXPECT_EQ(EPDF_FORMKIND_ACROFORM, EPDFForm_GetFormKind(model));
  ASSERT_EQ(4, EPDFForm_CountFields(model));

  // Field 0: merged read-only checkbox, checked via /AS /Yes.
  EXPECT_EQ(L"readOnlyCheckbox",
            GetWideString(EPDFForm_GetFieldName, model, 0));
  EXPECT_EQ(EPDF_FORMFIELD_FAMILY_CHECKBOX, EPDFForm_GetFieldFamily(model, 0));
  EXPECT_TRUE(EPDFForm_GetFieldFlags(model, 0) & 1);  // ReadOnly.
  EXPECT_EQ(L"Yes", GetCurrentFieldValue(model, 0));
  ASSERT_EQ(1, EPDFForm_CountFieldWidgets(model, 0));
  EXPECT_EQ("Yes", GetWidgetOnState(model, 0, 0));
  EXPECT_TRUE(EPDFForm_IsFieldWidgetChecked(model, 0, 0));

  // Field 1: merged checkbox, unchecked.
  EXPECT_EQ(L"checkbox", GetWideString(EPDFForm_GetFieldName, model, 1));
  EXPECT_EQ(EPDF_FORMFIELD_FAMILY_CHECKBOX, EPDFForm_GetFieldFamily(model, 1));
  EXPECT_EQ(L"Off", GetCurrentFieldValue(model, 1));
  EXPECT_FALSE(EPDFForm_IsFieldWidgetChecked(model, 1, 0));

  // Field 2: read-only radio group with three separate widget kids.
  EXPECT_EQ(L"readOnlyRadioButton",
            GetWideString(EPDFForm_GetFieldName, model, 2));
  EXPECT_EQ(EPDF_FORMFIELD_FAMILY_RADIO, EPDFForm_GetFieldFamily(model, 2));
  ASSERT_EQ(3, EPDFForm_CountFieldWidgets(model, 2));
  EXPECT_EQ("value1", GetWidgetOnState(model, 2, 0));
  EXPECT_EQ("value2", GetWidgetOnState(model, 2, 1));
  EXPECT_EQ("value3", GetWidgetOnState(model, 2, 2));
  EXPECT_FALSE(EPDFForm_IsFieldWidgetChecked(model, 2, 0));
  EXPECT_TRUE(EPDFForm_IsFieldWidgetChecked(model, 2, 2));
  EXPECT_EQ(L"value3", GetCurrentFieldValue(model, 2));
  EXPECT_EQ(L"value3", GetWidgetExportValue(model, 2, 2));

  // Field 3: radio group; widgets 13/14/15 all map back to it.
  EXPECT_EQ(L"radioButton", GetWideString(EPDFForm_GetFieldName, model, 3));
  ASSERT_EQ(3, EPDFForm_CountFieldWidgets(model, 3));
  EXPECT_EQ(3, EPDFForm_GetFieldIndexForWidget(model, 13u));
  EXPECT_EQ(3, EPDFForm_GetFieldIndexForWidget(model, 14u));
  EXPECT_EQ(3, EPDFForm_GetFieldIndexForWidget(model, 15u));
  EXPECT_EQ(-1, EPDFForm_GetFieldIndexForWidget(model, 9999u));

  // Everything in this document is properly linked into /AcroForm /Fields.
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(EPDF_FORMFIELD_ORIGIN_ACROFORM,
              EPDFForm_GetFieldOrigin(model, i));
  }
  EPDFForm_CloseModel(model);
}

TEST_F(EPDFFormEmbedderTest, WidgetOnDeletedPageIsOnNoPage) {
  ASSERT_TRUE(OpenDocument("widget_on_deleted_page.pdf"));
  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  ASSERT_EQ(1, EPDFForm_CountFields(model));
  EXPECT_EQ(L"gone", GetWideString(EPDFForm_GetFieldName, model, 0));
  ASSERT_EQ(1, EPDFForm_CountFieldWidgets(model, 0));
  EXPECT_EQ(5u, EPDFForm_GetFieldWidgetObjNum(model, 0, 0));
  // Its /P names a page the page tree no longer holds: it is on no page.
  EXPECT_EQ(0u, EPDFForm_GetFieldWidgetPageObjNum(model, 0, 0));
  EPDFForm_CloseModel(model);
}

TEST_F(EPDFFormEmbedderTest, OrphanWidgetsRecovered) {
  ASSERT_TRUE(OpenDocument("orphan_widgets.pdf"));
  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  EXPECT_EQ(EPDF_FORMKIND_ACROFORM, EPDFForm_GetFormKind(model));

  // /AcroForm /Fields only lists the text field; the checkbox and the whole
  // radio group are reachable through page /Annots alone. Without the sweep
  // this model would contain one field instead of three.
  ASSERT_EQ(3, EPDFForm_CountFields(model));

  EXPECT_EQ(L"linked_text", GetWideString(EPDFForm_GetFieldName, model, 0));
  EXPECT_EQ(EPDF_FORMFIELD_FAMILY_TEXT, EPDFForm_GetFieldFamily(model, 0));
  EXPECT_EQ(EPDF_FORMFIELD_ORIGIN_ACROFORM, EPDFForm_GetFieldOrigin(model, 0));
  EXPECT_EQ(L"hello", GetCurrentFieldValue(model, 0));

  EXPECT_EQ(L"orphan_check", GetWideString(EPDFForm_GetFieldName, model, 1));
  EXPECT_EQ(EPDF_FORMFIELD_FAMILY_CHECKBOX, EPDFForm_GetFieldFamily(model, 1));
  EXPECT_EQ(EPDF_FORMFIELD_ORIGIN_RECOVERED, EPDFForm_GetFieldOrigin(model, 1));
  EXPECT_EQ(5u, EPDFForm_GetFieldObjNum(model, 1));
  ASSERT_EQ(1, EPDFForm_CountFieldWidgets(model, 1));
  EXPECT_EQ("Yes", GetWidgetOnState(model, 1, 0));
  EXPECT_TRUE(EPDFForm_IsFieldWidgetChecked(model, 1, 0));
  EXPECT_EQ(L"Yes", GetCurrentFieldValue(model, 1));

  // The radio group's parent field dictionary is not referenced anywhere in
  // /AcroForm /Fields. The sweep climbs /Parent from the first widget it
  // sees, so BOTH widgets must land on ONE logical field.
  EXPECT_EQ(L"orphan_radio", GetWideString(EPDFForm_GetFieldName, model, 2));
  EXPECT_EQ(EPDF_FORMFIELD_FAMILY_RADIO, EPDFForm_GetFieldFamily(model, 2));
  EXPECT_EQ(EPDF_FORMFIELD_ORIGIN_RECOVERED, EPDFForm_GetFieldOrigin(model, 2));
  EXPECT_EQ(6u, EPDFForm_GetFieldObjNum(model, 2));
  EXPECT_TRUE(EPDFForm_GetFieldFlags(model, 2) & 0x8000);  // Radio.
  ASSERT_EQ(2, EPDFForm_CountFieldWidgets(model, 2));
  EXPECT_EQ(8u, EPDFForm_GetFieldWidgetObjNum(model, 2, 0));
  EXPECT_EQ(9u, EPDFForm_GetFieldWidgetObjNum(model, 2, 1));
  EXPECT_EQ(3u, EPDFForm_GetFieldWidgetPageObjNum(model, 2, 0));
  EXPECT_EQ("a", GetWidgetOnState(model, 2, 0));
  EXPECT_EQ("b", GetWidgetOnState(model, 2, 1));
  EXPECT_TRUE(EPDFForm_IsFieldWidgetChecked(model, 2, 0));
  EXPECT_FALSE(EPDFForm_IsFieldWidgetChecked(model, 2, 1));
  EXPECT_EQ(L"a", GetCurrentFieldValue(model, 2));

  EXPECT_EQ(2, EPDFForm_GetFieldIndexForWidget(model, 8u));
  EXPECT_EQ(2, EPDFForm_GetFieldIndexForWidget(model, 9u));
  EXPECT_EQ(2, EPDFForm_GetFieldIndexByObjNum(model, 6u));
  EPDFForm_CloseModel(model);
}

// A "two-plane" document (the IRS f1040 class): every field exists TWICE
// under one fully qualified name — an orphaned twin inside /AcroForm
// /Fields that no page references, and a standalone merged twin in page
// /Annots that /AcroForm cannot reach. Reads reconcile the planes into ONE
// field, so writes must cover BOTH twins; a write planned from the raw
// field dictionary alone would edit the invisible orphan while the
// on-screen widget never changes.
TEST_F(EPDFFormEmbedderTest, TwoPlaneTwinWidgetsFillTogether) {
  ASSERT_TRUE(OpenDocument("two_plane_form.pdf"));

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  // Two logical fields, not four: the same-FQN twins merge, and each field
  // carries both twin widgets (the orphan first — /Fields loads before the
  // page sweep — then the page twin).
  ASSERT_EQ(2, EPDFForm_CountFields(model));
  const int checkbox = EPDFForm_GetFieldIndexByObjNum(model, 4u);
  ASSERT_GE(checkbox, 0);
  ASSERT_EQ(2, EPDFForm_CountFieldWidgets(model, checkbox));
  EXPECT_EQ(4u, EPDFForm_GetFieldWidgetObjNum(model, checkbox, 0));
  EXPECT_EQ(9u, EPDFForm_GetFieldWidgetObjNum(model, checkbox, 1));
  const int text = EPDFForm_GetFieldIndexByObjNum(model, 5u);
  ASSERT_GE(text, 0);
  ASSERT_EQ(2, EPDFForm_CountFieldWidgets(model, text));
  EXPECT_EQ(10u, EPDFForm_GetFieldWidgetObjNum(model, text, 1));
  EPDFForm_CloseModel(model);

  // Turning the widgets on flips /AS on BOTH twins — above all the page
  // twin, the only one the user can see.
  uint32_t changed[4] = {};
  unsigned long changed_count = 0;
  const FPDF_BOOL both_on[] = {true, true};
  ASSERT_TRUE(EPDFForm_SetFieldWidgetsChecked(document(), 4u, both_on, 2,
                                              changed, 4, &changed_count));
  ASSERT_EQ(2ul, changed_count);
  EXPECT_EQ(4u, changed[0]);
  EXPECT_EQ(9u, changed[1]);
  for (const uint32_t objnum : {4u, 9u}) {
    RetainPtr<const CPDF_Dictionary> widget =
        GetEffectiveIndirectDictionary(document(), objnum);
    ASSERT_TRUE(widget);
    EXPECT_EQ("1", widget->GetNameFor("AS")) << "widget " << objnum;
  }

  model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  const int checked = EPDFForm_GetFieldIndexByObjNum(model, 4u);
  ASSERT_GE(checked, 0);
  EXPECT_TRUE(EPDFForm_IsFieldWidgetChecked(model, checked, 0));
  EXPECT_TRUE(EPDFForm_IsFieldWidgetChecked(model, checked, 1));
  EPDFForm_CloseModel(model);

  // A text value lands on the page twin too, and its new picture shows it —
  // even though this document has no /AcroForm /DR: generation must seed a
  // fallback font instead of vetoing the appearance.
  ASSERT_TRUE(SetOneValue(document(), 5u, L"TWIN"));
  RetainPtr<const CPDF_Dictionary> page_twin =
      GetEffectiveIndirectDictionary(document(), 10u);
  ASSERT_TRUE(page_twin);
  EXPECT_EQ(L"TWIN", page_twin->GetUnicodeTextFor(pdfium::form_fields::kV));
  changed_count = 0;
  ASSERT_TRUE(
      EPDFForm_RedrawFieldWidgets(document(), 5u, changed, 4, &changed_count));
  ASSERT_EQ(2ul, changed_count);
  EXPECT_EQ(5u, changed[0]);
  EXPECT_EQ(10u, changed[1]);
  const std::wstring appearance =
      GetEffectiveWidgetAppearance(document(), 10u);
  EXPECT_NE(std::wstring::npos, appearance.find(L"TWIN")) << appearance;

  // The redraw seeded /DR/Font with the /DA-named font.
  RetainPtr<const CPDF_Dictionary> acroform =
      GetEffectiveIndirectDictionary(document(), 2u);
  ASSERT_TRUE(acroform);
  RetainPtr<const CPDF_Dictionary> dr_dict = acroform->GetDictFor("DR");
  ASSERT_TRUE(dr_dict);
  RetainPtr<const CPDF_Dictionary> dr_font_dict = dr_dict->GetDictFor("Font");
  ASSERT_TRUE(dr_font_dict);
  EXPECT_TRUE(dr_font_dict->KeyExist("Helv"));
}

// Building a form model must be a pure read: over a layer document it must
// not promote a single object into the layer, even while it reconciles
// orphan widgets in memory.
TEST_F(EPDFFormEmbedderTest, LayerModelLoadIsPure) {
  std::string file_path = PathService::GetTestFilePath("orphan_widgets.pdf");
  ASSERT_FALSE(file_path.empty());
  std::vector<uint8_t> contents = GetFileContents(file_path.c_str());
  ASSERT_FALSE(contents.empty());

  EPDF_BASE_DOCUMENT base = EPDF_LoadMemBaseDocument(
      contents.data(), static_cast<int>(contents.size()), nullptr);
  ASSERT_TRUE(base);

  EPDFLayerOpenStatus status;
  FPDF_DOCUMENT layer = EPDFLayer_OpenLayer(base, nullptr, nullptr, &status);
  ASSERT_TRUE(layer);
  EXPECT_EQ(EPDFLayerOpenStatus_kSuccess, status);

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(layer);
  ASSERT_TRUE(model);
  EXPECT_EQ(3, EPDFForm_CountFields(model));
  EXPECT_EQ(EPDF_FORMFIELD_ORIGIN_RECOVERED, EPDFForm_GetFieldOrigin(model, 2));
  EXPECT_EQ(0ul, EPDFLayer_GetPromotedObjectCount(layer));
  EPDFForm_CloseModel(model);

  FPDF_CloseDocument(layer);
  EPDF_ReleaseBaseDocument(base);
}

// A promoted non-terminal field is only reachable through frozen /Fields and
// /Kids references. Rebuilding the model must resolve those references through
// the effective layer view so the child's fully qualified name observes the
// promoted ancestor.
TEST_F(EPDFFormEmbedderTest, LayerModelReadsPromotedFieldAncestor) {
  LayerDoc doc;
  ASSERT_TRUE(OpenLayer("toggle_fields.pdf", &doc));

  ASSERT_TRUE(EPDFForm_SetFieldName(
      doc.layer, 16u, GetFPDFWideString(L"account").get()));
  EXPECT_TRUE(EPDFLayer_IsObjectPromoted(doc.layer, 16u));

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(doc.layer);
  ASSERT_TRUE(model);
  const int field = EPDFForm_GetFieldIndexByObjNum(model, 17u);
  ASSERT_GE(field, 0);
  EXPECT_EQ(L"account.name",
            GetWideString(EPDFForm_GetFieldName, model, field));
  EPDFForm_CloseModel(model);
}

// The radio walkthrough: switching the group promotes exactly the field
// plus the two widgets whose /AS changed - the minimal FDF-shaped delta.
TEST_F(EPDFFormEmbedderTest, WidgetsCheckedOnLayerPromoteOnlyWhatChanged) {
  LayerDoc doc;
  ASSERT_TRUE(OpenLayer("orphan_widgets.pdf", &doc));

  uint32_t changed[4] = {};
  unsigned long changed_count = 0;
  const FPDF_BOOL second_on[] = {false, true};
  ASSERT_TRUE(EPDFForm_SetFieldWidgetsChecked(doc.layer, 6u, second_on, 2,
                                              changed, 4, &changed_count));
  EXPECT_EQ(2ul, changed_count);
  EXPECT_EQ(8u, changed[0]);  // /AS a -> Off
  EXPECT_EQ(9u, changed[1]);  // /AS Off -> b
  ASSERT_TRUE(SetOneValue(doc.layer, 6u, L"b"));
  EXPECT_EQ(3ul, EPDFLayer_GetPromotedObjectCount(doc.layer));
  EXPECT_TRUE(EPDFLayer_IsObjectPromoted(doc.layer, 6u));
  EXPECT_TRUE(EPDFLayer_IsObjectPromoted(doc.layer, 8u));
  EXPECT_TRUE(EPDFLayer_IsObjectPromoted(doc.layer, 9u));

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(doc.layer);
  ASSERT_TRUE(model);
  const int field = EPDFForm_GetFieldIndexByObjNum(model, 6u);
  ASSERT_GE(field, 0);
  EXPECT_EQ(L"b", GetCurrentFieldValue(model, field));
  EXPECT_FALSE(EPDFForm_IsFieldWidgetChecked(model, field, 0));
  EXPECT_TRUE(EPDFForm_IsFieldWidgetChecked(model, field, 1));
  EPDFForm_CloseModel(model);

  // Writing what the file already holds writes nothing and promotes nothing
  // further.
  ASSERT_TRUE(EPDFForm_SetFieldWidgetsChecked(doc.layer, 6u, second_on, 2,
                                              nullptr, 0, &changed_count));
  EXPECT_EQ(0ul, changed_count);
  ASSERT_TRUE(SetOneValue(doc.layer, 6u, L"b"));
  EXPECT_EQ(3ul, EPDFLayer_GetPromotedObjectCount(doc.layer));
}

// A refused write must be side-effect free: zero objects promoted.
TEST_F(EPDFFormEmbedderTest, RefusedValueWritesChangeNothing) {
  LayerDoc doc;
  ASSERT_TRUE(OpenLayer("orphan_widgets.pdf", &doc));

  // One entry per widget, or nothing.
  const FPDF_BOOL one_on[] = {true};
  EXPECT_FALSE(EPDFForm_SetFieldWidgetsChecked(doc.layer, 6u, one_on, 1,
                                               nullptr, 0, nullptr));
  // Not a checkbox or radio group (the text field), or no field at all.
  EXPECT_FALSE(EPDFForm_SetFieldWidgetsChecked(doc.layer, 4u, one_on, 1,
                                               nullptr, 0, nullptr));
  EXPECT_FALSE(EPDFForm_SetFieldWidgetsChecked(doc.layer, 9999u, one_on, 1,
                                               nullptr, 0, nullptr));
  // A value's count must fit its kind, and only a list box takes an array.
  EXPECT_FALSE(EPDFForm_SetFieldValue(doc.layer, 4u, EPDF_FORM_VALUE_SCALAR,
                                      nullptr, 0));
  ScopedFPDFWideString b = GetFPDFWideString(L"b");
  FPDF_WIDESTRING values[] = {b.get()};
  EXPECT_FALSE(
      EPDFForm_SetFieldValue(doc.layer, 4u, EPDF_FORM_VALUE_NONE, values, 1));
  EXPECT_FALSE(
      EPDFForm_SetFieldValue(doc.layer, 6u, EPDF_FORM_VALUE_ARRAY, values, 1));
  EXPECT_FALSE(EPDFForm_SetFieldValue(doc.layer, 6u, 99, values, 1));
  // /I is a choice field's, and a position is never negative.
  const int indices[] = {0};
  EXPECT_FALSE(EPDFForm_SetFieldSelectedIndices(doc.layer, 4u, indices, 1));
  // Only text and choice fields are redrawn from their value.
  EXPECT_FALSE(EPDFForm_RedrawFieldWidgets(doc.layer, 6u, nullptr, 0, nullptr));
  EXPECT_EQ(0ul, EPDFLayer_GetPromotedObjectCount(doc.layer));
}

TEST_F(EPDFFormEmbedderTest, ToggleWidgetsTurnOnTheirOwnState) {
  ASSERT_TRUE(OpenDocument("toggle_fields.pdf"));

  // Radios in unison: the caller turns on both /u1 widgets.
  unsigned long changed_count = 0;
  const FPDF_BOOL u1_on[] = {true, true, false};
  ASSERT_TRUE(EPDFForm_SetFieldWidgetsChecked(document(), 8u, u1_on, 3, nullptr,
                                              0, &changed_count));
  EXPECT_EQ(2ul, changed_count);
  // Switching to /u2 flips all three.
  const FPDF_BOOL u2_on[] = {false, false, true};
  ASSERT_TRUE(EPDFForm_SetFieldWidgetsChecked(document(), 8u, u2_on, 3, nullptr,
                                              0, &changed_count));
  EXPECT_EQ(3ul, changed_count);

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  const int field = EPDFForm_GetFieldIndexByObjNum(model, 8u);
  ASSERT_GE(field, 0);
  EXPECT_FALSE(EPDFForm_IsFieldWidgetChecked(model, field, 0));
  EXPECT_FALSE(EPDFForm_IsFieldWidgetChecked(model, field, 1));
  EXPECT_TRUE(EPDFForm_IsFieldWidgetChecked(model, field, 2));
  EPDFForm_CloseModel(model);
}

// A checkbox's or radio group's value is a name, written as the caller
// gives it: the fork turns no on-state into a position, even for a field
// with /Opt. The export value stays on the widget.
TEST_F(EPDFFormEmbedderTest, ToggleValueIsTheNameItIsGiven) {
  ASSERT_TRUE(OpenDocument("toggle_fields.pdf"));

  const FPDF_BOOL on[] = {true};
  ASSERT_TRUE(EPDFForm_SetFieldWidgetsChecked(document(), 12u, on, 1, nullptr,
                                              0, nullptr));
  ASSERT_TRUE(SetOneValue(document(), 12u, L"On"));
  RetainPtr<const CPDF_Dictionary> dict =
      GetEffectiveIndirectDictionary(document(), 12u);
  ASSERT_TRUE(dict);
  RetainPtr<const CPDF_Object> value =
      dict->GetObjectFor(pdfium::form_fields::kV);
  ASSERT_TRUE(value);
  EXPECT_TRUE(value->IsName());
  EXPECT_EQ("On", value->GetString());

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  const int field = EPDFForm_GetFieldIndexByObjNum(model, 12u);
  ASSERT_GE(field, 0);
  EXPECT_TRUE(EPDFForm_IsFieldWidgetChecked(model, field, 0));
  EXPECT_EQ(L"On", GetCurrentFieldValue(model, field));
  EXPECT_EQ(L"Alpha", GetWidgetExportValue(model, field, 0));
  EPDFForm_CloseModel(model);

  // Clearing: every widget off, and the caller's /Off.
  const FPDF_BOOL off[] = {false};
  ASSERT_TRUE(EPDFForm_SetFieldWidgetsChecked(document(), 12u, off, 1, nullptr,
                                              0, nullptr));
  ASSERT_TRUE(SetOneValue(document(), 12u, L"Off"));
  model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  EXPECT_FALSE(EPDFForm_IsFieldWidgetChecked(
      model, EPDFForm_GetFieldIndexByObjNum(model, 12u), 0));
  EXPECT_EQ(L"Off", GetCurrentFieldValue(
                        model, EPDFForm_GetFieldIndexByObjNum(model, 12u)));
  EPDFForm_CloseModel(model);
}

namespace {

// A radio group (object 4) of two buttons (objects 5 and 6), whose on-states
// are the names `first` and `second` as a file writes them, with the default
// `fallback`.
std::string RadioGroupWithDefault(const std::string& first,
                                  const std::string& second,
                                  const std::string& fallback) {
  const auto button = [](const std::string& state, const char* rect) {
    return "<< /Type /Annot /Subtype /Widget /Parent 4 0 R /P 3 0 R /F 4 "
           "/Rect " +
           std::string(rect) + " /AS /Off /AP << /N << /" + state +
           " 7 0 R /Off 7 0 R >> >> >>";
  };
  return MakePdf({
      "<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [4 0 R] >> >>",
      "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] "
      "/Annots [5 0 R 6 0 R] >>",
      "<< /FT /Btn /Ff 49152 /T (group) /V /Off /DV " + fallback +
          " /Kids [5 0 R 6 0 R] >>",
      button(first, "[20 20 40 40]"),
      button(second, "[60 20 80 40]"),
      Stream("/Type /XObject /Subtype /Form /BBox [0 0 20 20]", ""),
  });
}

// The same group, with its second button as the default.
std::string RadioGroupNamed(const std::string& first,
                            const std::string& second) {
  return RadioGroupWithDefault(first, second, "/" + second);
}

// The bytes of the name `dict` holds under `key`.
ByteString NameBytes(FPDF_DOCUMENT document,
                     uint32_t object_number,
                     const char* key) {
  RetainPtr<const CPDF_Dictionary> dict =
      GetEffectiveIndirectDictionary(document, object_number);
  RetainPtr<const CPDF_Object> value = dict ? dict->GetObjectFor(key) : nullptr;
  return value && value->IsName() ? value->GetString() : ByteString();
}

}  // namespace

// An on-state is a name: bytes in any encoding. It reads as text the value
// writers turn back into the same bytes, so /V names the state /AS shows. The
// default reads as the text of the button it names.
TEST_F(EPDFFormEmbedderTest, AToggleNameInAnyEncodingIsWrittenBack) {
  static constexpr struct {
    const char* first;  // the two names as a file writes them
    const char* second;
    const wchar_t* text;  // what the second reads as
  } kCases[] = {
      // No UTF-8: the bytes past ASCII as the file writes them. Shift_JIS,
      // Latin-1, a sequence cut short beside another, and UTF-16BE.
      {"#82#CD#82#A2", "#82#A2#82#A2", L"#82#A2#82#A2"},
      {"Ja", "#DCber", L"#DCber"},
      {"#E8", "#E9", L"#E9"},
      {"#FE#FF#00J#00a", "#FE#FF#00J#00b", L"#FE#FF#00J#00b"},
      // UTF-8: its text.
      {"Yes", "#E3#81#AF", L"\x306F"},
      // A '#' of the name's own, before two hex digits and elsewhere.
      {"A", "#2341", L"#2341"},
      {"C", "C#23", L"C#"},
  };
  for (const auto& test : kCases) {
    SCOPED_TRACE(test.second);
    const ByteString bytes = PDF_NameDecode(test.second);
    ASSERT_TRUE(
        OpenDocumentFromMemory(RadioGroupNamed(test.first, test.second)));
    const FPDF_BOOL second_on[] = {false, true};
    ASSERT_TRUE(EPDFForm_SetFieldWidgetsChecked(document(), 4u, second_on, 2,
                                                nullptr, 0, nullptr));

    EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
    ASSERT_TRUE(model);
    EXPECT_EQ(WideString(test.text).ToUTF8(),
              ByteString(GetWidgetOnState(model, 0, 1).c_str()));
    EXPECT_NE(GetWidgetOnState(model, 0, 0), GetWidgetOnState(model, 0, 1));
    EXPECT_EQ(test.text, GetDefaultFieldValue(model, 0));
    EPDFForm_CloseModel(model);

    ASSERT_TRUE(SetOneValue(document(), 4u, test.text));
    EXPECT_EQ(bytes, NameBytes(document(), 4u, "V"));
    EXPECT_EQ(bytes, NameBytes(document(), 6u, "AS"));
    model = EPDFForm_LoadModel(document());
    ASSERT_TRUE(model);
    EXPECT_EQ(test.text, GetCurrentFieldValue(model, 0));
    EPDFForm_CloseModel(model);

    ASSERT_TRUE(SetOneDefault(document(), 4u, L"Off"));
    ASSERT_TRUE(SetOneDefault(document(), 4u, test.text));
    EXPECT_EQ(bytes, NameBytes(document(), 4u, "DV"));
    CloseDocument();
  }
}

// Some files have a string for a toggle's value or default. Its text is the
// name of the state, whichever way the string is written, and it reads as the
// button it names does.
TEST_F(EPDFFormEmbedderTest, AStringNamesTheToggleWithItsText) {
  static constexpr struct {
    const char* first;  // the two names as a file writes them
    const char* second;
    const char* fallback;  // names the second button
  } kCases[] = {
      {"No", "Yes", "(Yes)"},
      {"No", "Yes", "<FEFF005900650073>"},
      {"No", "#E3#81#AF", "<FEFF306F>"},
      {"No", "#C3#A9", "(\\351)"},
      // A '#' of the text's own is no byte: the first button here is E9.
      {"#E9", "#23E9", "(#E9)"},
      {"No", "Item#20#2312", "(Item #12)"},
  };
  for (const auto& test : kCases) {
    SCOPED_TRACE(test.fallback);
    ASSERT_TRUE(OpenDocumentFromMemory(
        RadioGroupWithDefault(test.first, test.second, test.fallback)));
    EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
    ASSERT_TRUE(model);
    const std::wstring fallback = GetDefaultFieldValue(model, 0);
    EXPECT_EQ(ByteString(GetWidgetOnState(model, 0, 1).c_str()),
              WideString(fallback.c_str()).ToUTF8());
    EPDFForm_CloseModel(model);

    ASSERT_TRUE(SetOneValue(document(), 4u, fallback));
    EXPECT_EQ(PDF_NameDecode(test.second), NameBytes(document(), 4u, "V"));
    CloseDocument();
  }
}

// Writing the value a field's name already is writes nothing.
TEST_F(EPDFFormEmbedderTest, TheSameToggleNameIsNotWrittenAgain) {
  LayerDoc doc;
  ASSERT_TRUE(OpenLayerFromMemory(RadioGroupNamed("Ja", "#DCber"), &doc));
  ASSERT_TRUE(SetOneDefault(doc.layer, 4u, L"#DCber"));
  EXPECT_EQ(0ul, EPDFLayer_GetPromotedObjectCount(doc.layer));
}

// PDFDocEncoding has no character for the bytes 7F, 9F and AD. In a value they
// read as U+FFFD, as Acrobat reads them: a NUL would end the text there, and
// the two buttons would have one value.
TEST_F(EPDFFormEmbedderTest, AnExportValueIsReadPastAnUndefinedByte) {
  ASSERT_TRUE(
      OpenDocumentFromMemory(RadioGroupNamed("#82#AD#82#A2", "#82#AD#82#E9")));
  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  EXPECT_EQ(L"\x2021\xFFFD\x2021\xA2", GetWidgetExportValue(model, 0, 0));
  EXPECT_EQ(L"\x2021\xFFFD\x2021\xE9", GetWidgetExportValue(model, 0, 1));
  EPDFForm_CloseModel(model);
}

TEST_F(EPDFFormEmbedderTest, TextValueAndItsPicture) {
  ASSERT_TRUE(OpenDocument("text_form.pdf"));

  ASSERT_TRUE(SetOneValue(document(), 4u, L"Hello EmbedPDF"));
  uint32_t changed[2] = {};
  unsigned long changed_count = 0;
  ASSERT_TRUE(
      EPDFForm_RedrawFieldWidgets(document(), 4u, changed, 2, &changed_count));
  EXPECT_EQ(1ul, changed_count);
  EXPECT_EQ(4u, changed[0]);

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  EXPECT_EQ(L"Hello EmbedPDF", GetCurrentFieldValue(model, 0));
  EPDFForm_CloseModel(model);

  // The widget's normal appearance stream was drawn again.
  EXPECT_NE(std::wstring::npos,
            GetEffectiveWidgetAppearance(document(), 4u).find(L"Hello"));
}

// The fork cuts nothing: a value longer than /MaxLen is written whole (the
// engine cuts it first). Only the field and what its picture needs promote.
TEST_F(EPDFFormEmbedderTest, TextValueOnLayerIsWrittenWhole) {
  LayerDoc doc;
  ASSERT_TRUE(OpenLayer("toggle_fields.pdf", &doc));

  ASSERT_TRUE(embedpdf_test::FillTextField(doc.layer, 4u, L"abcdef"));
  EXPECT_TRUE(EPDFLayer_IsObjectPromoted(doc.layer, 4u));
  EXPECT_LE(EPDFLayer_GetPromotedObjectCount(doc.layer), 4ul);
  const unsigned long promoted = EPDFLayer_GetPromotedObjectCount(doc.layer);

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(doc.layer);
  ASSERT_TRUE(model);
  const int field = EPDFForm_GetFieldIndexByObjNum(model, 4u);
  ASSERT_GE(field, 0);
  EXPECT_EQ(L"abcdef", GetCurrentFieldValue(model, field));
  EPDFForm_CloseModel(model);

  // The same value again writes nothing.
  ASSERT_TRUE(SetOneValue(doc.layer, 4u, L"abcdef"));
  EXPECT_EQ(promoted, EPDFLayer_GetPromotedObjectCount(doc.layer));
}

namespace {

// A form of two text fields, objects 4 and 5, each its own widget, whose /DR
// font /Helv is written inline (a dictionary inside /DR), as hand-written
// forms often have it.
std::string FormWithInlineFont() {
  return MakePdf({
      "<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [4 0 R 5 0 R] "
      "/DA (/Helv 10 Tf 0 g) /DR << /Font << /Helv << /Type /Font "
      "/Subtype /Type1 /BaseFont /Helvetica >> >> >> >> >>",
      "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 400 300] "
      "/Annots [4 0 R 5 0 R] >>",
      "<< /Type /Annot /Subtype /Widget /FT /Tx /T (first) "
      "/Rect [20 240 380 260] /F 4 /P 3 0 R >>",
      "<< /Type /Annot /Subtype /Widget /FT /Tx /T (second) "
      "/Rect [20 180 380 200] /F 4 /P 3 0 R >>",
  });
}

// The object a font entry names: 0 when the font is written inline, or is
// not there.
uint32_t FontObjNum(const CPDF_Dictionary* fonts, const char* name) {
  RetainPtr<const CPDF_Object> font =
      fonts ? fonts->GetObjectFor(name) : nullptr;
  const CPDF_Reference* ref = font ? font->AsReference() : nullptr;
  return ref ? ref->GetRefObjNum() : 0;
}

// The object /AcroForm /DR /Font names as `name` (the catalog is object 1).
uint32_t FormFontObjNum(FPDF_DOCUMENT document, const char* name) {
  RetainPtr<const CPDF_Dictionary> catalog =
      GetEffectiveIndirectDictionary(document, 1u);
  RetainPtr<const CPDF_Dictionary> acroform =
      catalog ? catalog->GetDictFor("AcroForm") : nullptr;
  RetainPtr<const CPDF_Dictionary> dr =
      acroform ? acroform->GetDictFor("DR") : nullptr;
  return FontObjNum(dr ? dr->GetDictFor("Font").Get() : nullptr, name);
}

// The object the widget's normal appearance names as its font `name`.
uint32_t AppearanceFontObjNum(FPDF_DOCUMENT document,
                              uint32_t widget_object_number,
                              const char* name) {
  RetainPtr<const CPDF_Dictionary> widget =
      GetEffectiveIndirectDictionary(document, widget_object_number);
  RetainPtr<const CPDF_Dictionary> appearance =
      widget ? widget->GetDictFor("AP") : nullptr;
  RetainPtr<const CPDF_Stream> normal =
      appearance ? appearance->GetStreamFor("N") : nullptr;
  RetainPtr<const CPDF_Dictionary> resources =
      normal ? normal->GetDict()->GetDictFor("Resources") : nullptr;
  return FontObjNum(resources ? resources->GetDictFor("Font").Get() : nullptr,
                    name);
}

}  // namespace

// A form font written inline in /DR: the first fill makes it an object of its
// own, which /DR and the field's appearance both name, and the next fill names
// the same object. Acrobat shows no editable field whose appearance names a
// font that /DR holds inline.
TEST_F(EPDFFormEmbedderTest, AFillMakesAnInlineFormFontAnObject) {
  ASSERT_TRUE(OpenDocumentFromMemory(FormWithInlineFont()));
  ASSERT_EQ(0u, FormFontObjNum(document(), "Helv"));

  ASSERT_TRUE(embedpdf_test::FillTextField(document(), 4u, L"First"));
  const uint32_t font = FormFontObjNum(document(), "Helv");
  ASSERT_NE(0u, font);
  RetainPtr<const CPDF_Dictionary> font_dict =
      GetEffectiveIndirectDictionary(document(), font);
  ASSERT_TRUE(font_dict);
  EXPECT_EQ("Helvetica", font_dict->GetNameFor("BaseFont"));
  EXPECT_EQ(font, AppearanceFontObjNum(document(), 4u, "Helv"));
  EXPECT_NE(std::wstring::npos,
            GetEffectiveWidgetAppearance(document(), 4u).find(L"First"));

  ASSERT_TRUE(embedpdf_test::FillTextField(document(), 5u, L"Second"));
  EXPECT_EQ(font, FormFontObjNum(document(), "Helv"));
  EXPECT_EQ(font, AppearanceFontObjNum(document(), 5u, "Helv"));

  // The saved file holds them so.
  ASSERT_TRUE(FPDF_SaveAsCopy(document(), this, FPDF_NO_INCREMENTAL));
  const std::string bytes = GetString();
  ScopedFPDFDocument saved(FPDF_LoadMemDocument(
      bytes.data(), static_cast<int>(bytes.size()), nullptr));
  ASSERT_TRUE(saved);
  const uint32_t saved_font = FormFontObjNum(saved.get(), "Helv");
  EXPECT_NE(0u, saved_font);
  EXPECT_EQ(saved_font, AppearanceFontObjNum(saved.get(), 4u, "Helv"));
  EXPECT_EQ(saved_font, AppearanceFontObjNum(saved.get(), 5u, "Helv"));
}

// The same in a layer transaction, as the engine writes.
TEST_F(EPDFFormEmbedderTest, AnInlineFormFontBecomesAnObjectInATransaction) {
  LayerDoc doc;
  ASSERT_TRUE(OpenLayerFromMemory(FormWithInlineFont(), &doc));
  ASSERT_TRUE(EPDFLayer_BeginTransaction(doc.layer));
  ASSERT_TRUE(embedpdf_test::FillTextField(doc.layer, 4u, L"First"));
  ASSERT_TRUE(EPDFLayer_CommitTransaction(doc.layer));

  const uint32_t font = FormFontObjNum(doc.layer, "Helv");
  ASSERT_NE(0u, font);
  EXPECT_EQ(font, AppearanceFontObjNum(doc.layer, 4u, "Helv"));
  EXPECT_TRUE(EPDFLayer_IsObjectPromoted(doc.layer, 1u));  // /AcroForm /DR
}

// A form font that is an object of its own is named as it is, and /DR is not
// written.
TEST_F(EPDFFormEmbedderTest, AFormFontThatIsAnObjectIsNamedAsItIs) {
  LayerDoc doc;
  ASSERT_TRUE(OpenLayer("text_form.pdf", &doc));  // /DR 5, its /Font 6, /F1 7
  ASSERT_TRUE(embedpdf_test::FillTextField(doc.layer, 4u, L"Text"));
  EXPECT_EQ(7u, AppearanceFontObjNum(doc.layer, 4u, "F1"));
  EXPECT_FALSE(EPDFLayer_IsObjectPromoted(doc.layer, 5u));
  EXPECT_FALSE(EPDFLayer_IsObjectPromoted(doc.layer, 6u));
}

TEST_F(EPDFFormEmbedderTest, SetFieldDisplayOnLayerIsDurable) {
  LayerDoc doc;
  ASSERT_TRUE(OpenLayer("text_form.pdf", &doc));

  EXPECT_FALSE(
      EPDFForm_SetFieldDisplay(doc.layer, 4u, 99, nullptr, 0, nullptr));
  EXPECT_EQ(0ul, EPDFLayer_GetPromotedObjectCount(doc.layer));

  uint32_t changed[1] = {};
  unsigned long changed_count = 0;
  ASSERT_TRUE(EPDFForm_SetFieldDisplay(doc.layer, 4u, EPDF_FORM_DISPLAY_HIDDEN,
                                       changed, 1, &changed_count));
  ASSERT_EQ(1ul, changed_count);
  EXPECT_EQ(4u, changed[0]);
  EXPECT_EQ(1ul, EPDFLayer_GetPromotedObjectCount(doc.layer));
  EXPECT_TRUE(EPDFLayer_IsObjectPromoted(doc.layer, 4u));

  RetainPtr<const CPDF_Dictionary> widget =
      GetEffectiveIndirectDictionary(doc.layer, 4u);
  ASSERT_TRUE(widget);
  int flags = widget->GetIntegerFor("F");
  EXPECT_TRUE(flags & FPDF_ANNOT_FLAG_HIDDEN);
  EXPECT_TRUE(flags & FPDF_ANNOT_FLAG_PRINT);
  EXPECT_FALSE(flags & FPDF_ANNOT_FLAG_NOVIEW);

  ClearString();
  EPDFLayerSaveStatus save_status;
  ASSERT_TRUE(EPDFLayer_SaveDelta(doc.layer, this, &save_status));
  const std::string delta = GetString();
  ASSERT_FALSE(delta.empty());

  TestLoader loader(pdfium::as_bytes(pdfium::span(delta.data(), delta.size())));
  FPDF_FILEACCESS file_access = {};
  file_access.m_FileLen = static_cast<unsigned long>(delta.size());
  file_access.m_GetBlock = TestLoader::GetBlock;
  file_access.m_Param = &loader;
  EPDFLayerOpenStatus status;
  FPDF_DOCUMENT second =
      EPDFLayer_OpenLayer(doc.base, &file_access, nullptr, &status);
  ASSERT_TRUE(second);
  EXPECT_EQ(EPDFLayerOpenStatus_kSuccess, status);

  widget = GetEffectiveIndirectDictionary(second, 4u);
  ASSERT_TRUE(widget);
  flags = widget->GetIntegerFor("F");
  EXPECT_TRUE(flags & FPDF_ANNOT_FLAG_HIDDEN);
  EXPECT_TRUE(flags & FPDF_ANNOT_FLAG_PRINT);
  FPDF_CloseDocument(second);
}

TEST_F(EPDFFormEmbedderTest, SetFieldAppearanceTextOnLayerIsDurable) {
  LayerDoc doc;
  ASSERT_TRUE(OpenLayer("text_form.pdf", &doc));

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(doc.layer);
  ASSERT_TRUE(model);
  int field = EPDFForm_GetFieldIndexByObjNum(model, 4u);
  ASSERT_GE(field, 0);
  ASSERT_EQ(L"", GetCurrentFieldValue(model, field));
  EPDFForm_CloseModel(model);

  ScopedFPDFWideString formatted = GetFPDFWideString(L"FormattedValue");
  uint32_t changed[1] = {};
  unsigned long changed_count = 0;
  ASSERT_TRUE(EPDFForm_SetFieldAppearanceText(doc.layer, 4u, formatted.get(),
                                              changed, 1, &changed_count));
  ASSERT_EQ(1ul, changed_count);
  EXPECT_EQ(4u, changed[0]);
  EXPECT_TRUE(EPDFLayer_IsObjectPromoted(doc.layer, 4u));

  model = EPDFForm_LoadModel(doc.layer);
  ASSERT_TRUE(model);
  field = EPDFForm_GetFieldIndexByObjNum(model, 4u);
  ASSERT_GE(field, 0);
  EXPECT_EQ(L"", GetCurrentFieldValue(model, field));
  EPDFForm_CloseModel(model);

  const std::wstring first_appearance =
      GetEffectiveWidgetAppearance(doc.layer, 4u);
  EXPECT_NE(std::wstring::npos, first_appearance.find(L"FormattedValue"))
      << first_appearance;

  ClearString();
  EPDFLayerSaveStatus save_status;
  ASSERT_TRUE(EPDFLayer_SaveDelta(doc.layer, this, &save_status));
  const std::string delta = GetString();
  ASSERT_FALSE(delta.empty());

  TestLoader loader(pdfium::as_bytes(pdfium::span(delta.data(), delta.size())));
  FPDF_FILEACCESS file_access = {};
  file_access.m_FileLen = static_cast<unsigned long>(delta.size());
  file_access.m_GetBlock = TestLoader::GetBlock;
  file_access.m_Param = &loader;
  EPDFLayerOpenStatus status;
  FPDF_DOCUMENT second =
      EPDFLayer_OpenLayer(doc.base, &file_access, nullptr, &status);
  ASSERT_TRUE(second);
  EXPECT_EQ(EPDFLayerOpenStatus_kSuccess, status);

  model = EPDFForm_LoadModel(second);
  ASSERT_TRUE(model);
  field = EPDFForm_GetFieldIndexByObjNum(model, 4u);
  ASSERT_GE(field, 0);
  EXPECT_EQ(L"", GetCurrentFieldValue(model, field));
  EPDFForm_CloseModel(model);
  const std::wstring second_appearance =
      GetEffectiveWidgetAppearance(second, 4u);
  EXPECT_NE(std::wstring::npos, second_appearance.find(L"FormattedValue"))
      << second_appearance;
  FPDF_CloseDocument(second);
}

// A choice field's value and its /I are written as given: the fork checks
// no option and orders nothing.
TEST_F(EPDFFormEmbedderTest, ChoiceValueAndIndicesAreWrittenAsGiven) {
  ASSERT_TRUE(OpenDocument("combobox_form.pdf"));

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  const int combo1 = FieldIndexByName(model, L"Combo1");
  const int editable = FieldIndexByName(model, L"Combo_Editable");
  ASSERT_GE(combo1, 0);
  ASSERT_GE(editable, 0);
  const uint32_t combo1_objnum = EPDFForm_GetFieldObjNum(model, combo1);
  const uint32_t editable_objnum = EPDFForm_GetFieldObjNum(model, editable);
  EPDFForm_CloseModel(model);

  ASSERT_TRUE(
      embedpdf_test::ChooseOption(document(), combo1_objnum, L"Cherry", 2));
  // Free text: the value, and no /I.
  ASSERT_TRUE(SetOneValue(document(), editable_objnum, L"NotAnOption"));
  ASSERT_TRUE(EPDFForm_SetFieldSelectedIndices(document(), editable_objnum,
                                               nullptr, 0));

  model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  EXPECT_EQ(L"Cherry", GetCurrentFieldValue(model, combo1));
  EXPECT_TRUE(EPDFForm_IsFieldOptionSelected(model, combo1, 2));
  EXPECT_EQ(L"NotAnOption", GetCurrentFieldValue(model, editable));
  EPDFForm_CloseModel(model);
  RetainPtr<const CPDF_Dictionary> editable_dict =
      GetEffectiveIndirectDictionary(document(), editable_objnum);
  ASSERT_TRUE(editable_dict);
  EXPECT_FALSE(editable_dict->KeyExist("I"));
}

TEST_F(EPDFFormEmbedderTest, ListBoxValuesAreAnArray) {
  ASSERT_TRUE(OpenDocument("listbox_form.pdf"));

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  const int multi = FieldIndexByName(model, L"Listbox_MultiSelect");
  ASSERT_GE(multi, 0);
  const uint32_t multi_objnum = EPDFForm_GetFieldObjNum(model, multi);
  EPDFForm_CloseModel(model);

  ScopedFPDFWideString apple = GetFPDFWideString(L"Apple");
  ScopedFPDFWideString cherry = GetFPDFWideString(L"Cherry");
  FPDF_WIDESTRING two_values[] = {apple.get(), cherry.get()};
  ASSERT_TRUE(EPDFForm_SetFieldValue(document(), multi_objnum,
                                     EPDF_FORM_VALUE_ARRAY, two_values, 2));
  const int two_indices[] = {0, 2};
  ASSERT_TRUE(EPDFForm_SetFieldSelectedIndices(document(), multi_objnum,
                                               two_indices, 2));

  model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  EXPECT_EQ(EPDF_FORM_VALUE_ARRAY, EPDFForm_GetFieldValueKind(model, multi));
  EXPECT_TRUE(EPDFForm_IsFieldOptionSelected(model, multi, 0));   // Apple
  EXPECT_FALSE(EPDFForm_IsFieldOptionSelected(model, multi, 1));  // Banana
  EXPECT_TRUE(EPDFForm_IsFieldOptionSelected(model, multi, 2));   // Cherry
  EPDFForm_CloseModel(model);

  // None: no value, no /I.
  ASSERT_TRUE(EPDFForm_SetFieldValue(document(), multi_objnum,
                                     EPDF_FORM_VALUE_NONE, nullptr, 0));
  ASSERT_TRUE(
      EPDFForm_SetFieldSelectedIndices(document(), multi_objnum, nullptr, 0));
  model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  EXPECT_FALSE(EPDFForm_IsFieldOptionSelected(model, multi, 0));
  EXPECT_FALSE(EPDFForm_IsFieldOptionSelected(model, multi, 2));
  EPDFForm_CloseModel(model);
}

// None removes a field's own value, unless a parent field holds one: then
// an empty value of the field's own keeps the parent's from showing.
TEST_F(EPDFFormEmbedderTest, NoneShadowsAParentFieldsValue) {
  ASSERT_TRUE(OpenDocument("toggle_fields.pdf"));
  RetainPtr<CPDF_Dictionary> parent =
      GetMutableIndirectDictionary(document(), 16u);
  ASSERT_TRUE(parent);
  parent->SetNewFor<CPDF_String>(pdfium::form_fields::kV, L"Parent value");

  // Object 17 inherits /FT and /V from object 16.
  ASSERT_TRUE(EPDFForm_SetFieldValue(document(), 17u, EPDF_FORM_VALUE_NONE,
                                     nullptr, 0));
  RetainPtr<const CPDF_Dictionary> child =
      GetEffectiveIndirectDictionary(document(), 17u);
  ASSERT_TRUE(child);
  ASSERT_TRUE(child->KeyExist(pdfium::form_fields::kV));
  EXPECT_EQ(L"", child->GetUnicodeTextFor(pdfium::form_fields::kV));
  EXPECT_EQ(L"Parent value",
            parent->GetUnicodeTextFor(pdfium::form_fields::kV));

  // Without the parent's value, none is no key at all.
  parent->RemoveFor(pdfium::form_fields::kV);
  ASSERT_TRUE(EPDFForm_SetFieldValue(document(), 17u, EPDF_FORM_VALUE_NONE,
                                     nullptr, 0));
  child = GetEffectiveIndirectDictionary(document(), 17u);
  ASSERT_TRUE(child);
  EXPECT_FALSE(child->KeyExist(pdfium::form_fields::kV));
}

// A default is written as given, in the caller's order.
TEST_F(EPDFFormEmbedderTest, DefaultValueIsWrittenAsGiven) {
  ASSERT_TRUE(OpenDocument("listbox_form.pdf"));

  ScopedFPDFWideString epsilon = GetFPDFWideString(L"Epsilon");
  ScopedFPDFWideString gamma = GetFPDFWideString(L"Gamma");
  FPDF_WIDESTRING defaults[] = {epsilon.get(), gamma.get()};
  ASSERT_TRUE(EPDFForm_SetFieldDefaultValue(
      document(), 12u, EPDF_FORM_VALUE_ARRAY, defaults, 2));

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  const int field = EPDFForm_GetFieldIndexByObjNum(model, 12u);
  ASSERT_GE(field, 0);
  EXPECT_EQ(EPDF_FORM_VALUE_ARRAY,
            EPDFForm_GetFieldDefaultValueKind(model, field));
  ASSERT_EQ(2, EPDFForm_CountFieldDefaultValues(model, field));
  EXPECT_EQ(L"Epsilon", GetDefaultFieldValue(model, field, 0));
  EXPECT_EQ(L"Gamma", GetDefaultFieldValue(model, field, 1));
  EPDFForm_CloseModel(model);
}

TEST_F(EPDFFormEmbedderTest, MultiSelectValuesAreLayerDurable) {
  LayerDoc doc;
  ASSERT_TRUE(OpenLayer("listbox_form.pdf", &doc));

  ScopedFPDFWideString gamma = GetFPDFWideString(L"Gamma");
  ScopedFPDFWideString epsilon = GetFPDFWideString(L"Epsilon");
  FPDF_WIDESTRING values[] = {gamma.get(), epsilon.get()};
  ASSERT_TRUE(EPDFForm_SetFieldDefaultValue(doc.layer, 12u,
                                            EPDF_FORM_VALUE_ARRAY, values, 2));
  EXPECT_EQ(1ul, EPDFLayer_GetPromotedObjectCount(doc.layer));
  // The value, its indices and its picture, as a reset to that default
  // writes them.
  ASSERT_TRUE(
      EPDFForm_SetFieldValue(doc.layer, 12u, EPDF_FORM_VALUE_ARRAY, values, 2));
  const int indices[] = {2, 4};
  ASSERT_TRUE(EPDFForm_SetFieldSelectedIndices(doc.layer, 12u, indices, 2));
  ASSERT_TRUE(EPDFForm_RedrawFieldWidgets(doc.layer, 12u, nullptr, 0, nullptr));
  // The new picture also promotes its shared resource object.
  EXPECT_EQ(2ul, EPDFLayer_GetPromotedObjectCount(doc.layer));

  ClearString();
  EPDFLayerSaveStatus save_status;
  ASSERT_TRUE(EPDFLayer_SaveDelta(doc.layer, this, &save_status));
  const std::string delta = GetString();
  ASSERT_FALSE(delta.empty());

  TestLoader loader(pdfium::as_bytes(pdfium::span(delta.data(), delta.size())));
  FPDF_FILEACCESS file_access = {};
  file_access.m_FileLen = static_cast<unsigned long>(delta.size());
  file_access.m_GetBlock = TestLoader::GetBlock;
  file_access.m_Param = &loader;
  EPDFLayerOpenStatus status;
  FPDF_DOCUMENT reopened =
      EPDFLayer_OpenLayer(doc.base, &file_access, nullptr, &status);
  ASSERT_TRUE(reopened);
  EXPECT_EQ(EPDFLayerOpenStatus_kSuccess, status);

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(reopened);
  ASSERT_TRUE(model);
  const int field = EPDFForm_GetFieldIndexByObjNum(model, 12u);
  ASSERT_GE(field, 0);
  EXPECT_EQ(EPDF_FORM_VALUE_ARRAY,
            EPDFForm_GetFieldDefaultValueKind(model, field));
  EXPECT_EQ(EPDF_FORM_VALUE_ARRAY, EPDFForm_GetFieldValueKind(model, field));
  ASSERT_EQ(2, EPDFForm_CountFieldValues(model, field));
  EXPECT_EQ(L"Gamma", GetCurrentFieldValue(model, field, 0));
  EXPECT_EQ(L"Epsilon", GetCurrentFieldValue(model, field, 1));
  EXPECT_TRUE(EPDFForm_IsFieldOptionSelected(model, field, 2));
  EXPECT_TRUE(EPDFForm_IsFieldOptionSelected(model, field, 4));
  EPDFForm_CloseModel(model);
  FPDF_CloseDocument(reopened);
}

TEST_F(EPDFFormEmbedderTest, EmptyTextDefaultIsScalarAndCanBeRemoved) {
  ASSERT_TRUE(OpenDocument("text_form.pdf"));

  ASSERT_TRUE(SetOneDefault(document(), 4u, L""));
  EXPECT_FALSE(EPDFForm_SetFieldDefaultValue(
      document(), 4u, EPDF_FORM_VALUE_SCALAR, nullptr, 0));
  ScopedFPDFWideString empty = GetFPDFWideString(L"");
  FPDF_WIDESTRING too_many[] = {empty.get(), empty.get()};
  EXPECT_FALSE(EPDFForm_SetFieldDefaultValue(
      document(), 4u, EPDF_FORM_VALUE_ARRAY, too_many, 2));
  ASSERT_TRUE(SetOneValue(document(), 4u, L""));

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  int field = EPDFForm_GetFieldIndexByObjNum(model, 4u);
  ASSERT_GE(field, 0);
  EXPECT_EQ(EPDF_FORM_VALUE_SCALAR,
            EPDFForm_GetFieldDefaultValueKind(model, field));
  EXPECT_EQ(1, EPDFForm_CountFieldDefaultValues(model, field));
  EXPECT_EQ(L"", GetDefaultFieldValue(model, field));
  EXPECT_EQ(EPDF_FORM_VALUE_SCALAR, EPDFForm_GetFieldValueKind(model, field));
  EXPECT_EQ(1, EPDFForm_CountFieldValues(model, field));
  EXPECT_EQ(L"", GetCurrentFieldValue(model, field));
  EPDFForm_CloseModel(model);

  ASSERT_TRUE(EPDFForm_SetFieldDefaultValue(document(), 4u,
                                            EPDF_FORM_VALUE_NONE, nullptr, 0));
  model = EPDFForm_LoadModel(document());
  field = EPDFForm_GetFieldIndexByObjNum(model, 4u);
  EXPECT_EQ(EPDF_FORM_VALUE_NONE,
            EPDFForm_GetFieldDefaultValueKind(model, field));
  EPDFForm_CloseModel(model);
}

// A checkbox's default is a name too, written as given.
TEST_F(EPDFFormEmbedderTest, ToggleDefaultIsTheNameItIsGiven) {
  ASSERT_TRUE(OpenDocument("toggle_fields.pdf"));

  ASSERT_TRUE(SetOneDefault(document(), 12u, L"On"));
  RetainPtr<const CPDF_Dictionary> dict =
      GetEffectiveIndirectDictionary(document(), 12u);
  ASSERT_TRUE(dict);
  RetainPtr<const CPDF_Object> stored =
      dict->GetObjectFor(pdfium::form_fields::kDV);
  ASSERT_TRUE(stored);
  EXPECT_TRUE(stored->IsName());
  EXPECT_EQ("On", stored->GetString());

  ASSERT_TRUE(SetOneDefault(document(), 12u, L"Off"));
  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  const int field = EPDFForm_GetFieldIndexByObjNum(model, 12u);
  EXPECT_EQ(L"Off", GetDefaultFieldValue(model, field));
  EPDFForm_CloseModel(model);
}

TEST_F(EPDFFormEmbedderTest, MalformedDefaultReadsAsUnsupported) {
  ASSERT_TRUE(OpenDocument("toggle_fields.pdf"));
  RetainPtr<CPDF_Dictionary> field =
      GetMutableIndirectDictionary(document(), 4u);
  ASSERT_TRUE(field);
  field->SetNewFor<CPDF_Number>(pdfium::form_fields::kDV, 42);

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  const int index = EPDFForm_GetFieldIndexByObjNum(model, 4u);
  EXPECT_EQ(EPDF_FORM_VALUE_UNSUPPORTED,
            EPDFForm_GetFieldDefaultValueKind(model, index));
  EPDFForm_CloseModel(model);
}

TEST_F(EPDFFormEmbedderTest, ListBoxTopIndexIsRead) {
  ASSERT_TRUE(OpenDocument("listbox_form.pdf"));
  RetainPtr<CPDF_Dictionary> list =
      GetMutableIndirectDictionary(document(), 12u);
  ASSERT_TRUE(list);
  list->SetNewFor<CPDF_Number>("TI", 3);

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  const int field = EPDFForm_GetFieldIndexByObjNum(model, 12u);
  ASSERT_GE(field, 0);
  EXPECT_EQ(3, EPDFForm_GetFieldTopIndex(model, field));
  const int other = FieldIndexByName(model, L"Listbox_SingleSelect");
  ASSERT_GE(other, 0);
  EXPECT_EQ(0, EPDFForm_GetFieldTopIndex(model, other));
  EPDFForm_CloseModel(model);
}

namespace {

std::string ExportFdf(FPDF_DOCUMENT doc, uint32_t flags = 0) {
  unsigned long length = EPDFForm_ExportFDF(doc, nullptr, flags, nullptr, 0);
  if (length == 0) {
    return std::string();
  }
  std::vector<char> buffer(length);
  EXPECT_EQ(length,
            EPDFForm_ExportFDF(doc, nullptr, flags, buffer.data(), length));
  return std::string(buffer.data(), length);
}

std::string ExportXfdf(FPDF_DOCUMENT doc, uint32_t flags = 0) {
  unsigned long length = EPDFForm_ExportXFDF(doc, nullptr, flags, nullptr, 0);
  if (length == 0) {
    return std::string();
  }
  std::vector<char> buffer(length);
  EXPECT_EQ(length,
            EPDFForm_ExportXFDF(doc, nullptr, flags, buffer.data(), length));
  return std::string(buffer.data(), length);
}

}  // namespace

TEST_F(EPDFFormEmbedderTest, ExportFDF) {
  ASSERT_TRUE(OpenDocument("toggle_fields.pdf"));
  const std::string fdf = ExportFdf(document());
  ASSERT_FALSE(fdf.empty());
  EXPECT_NE(std::string::npos, fdf.find("%FDF-1.2"));
  EXPECT_NE(std::string::npos, fdf.find("(maxlen_text)"));
  EXPECT_NE(std::string::npos, fdf.find("(abc)"));
  EXPECT_NE(std::string::npos, fdf.find("(ntto_radio)"));
  // Hierarchical fields export with their fully qualified name.
  EXPECT_NE(std::string::npos, fdf.find("(billing.name)"));
}

TEST_F(EPDFFormEmbedderTest, ExportFDFIncludesRecoveredFields) {
  ASSERT_TRUE(OpenDocument("orphan_widgets.pdf"));
  const std::string fdf = ExportFdf(document());
  ASSERT_FALSE(fdf.empty());
  // Only linked_text is reachable through /AcroForm /Fields; the exporter
  // must see the reconciled view.
  EXPECT_NE(std::string::npos, fdf.find("(linked_text)"));
  EXPECT_NE(std::string::npos, fdf.find("(orphan_check)"));
  EXPECT_NE(std::string::npos, fdf.find("(orphan_radio)"));
}

TEST_F(EPDFFormEmbedderTest, RequiredMultiSelectArrayIsNotSkippedOnExport) {
  ASSERT_TRUE(OpenDocument("listbox_form.pdf"));
  ASSERT_TRUE(EPDFForm_SetFieldFlags(document(), 12u,
                                     pdfium::form_flags::kRequired, 0));

  const std::string fdf =
      ExportFdf(document(), EPDF_FORM_EXPORT_SKIP_EMPTY_REQUIRED);
  ASSERT_FALSE(fdf.empty());
  EXPECT_NE(std::string::npos, fdf.find("(Listbox_MultiSelectMultipleValues)"));
  EXPECT_NE(std::string::npos, fdf.find("(Epsilon)"));
  EXPECT_NE(std::string::npos, fdf.find("(Gamma)"));

  const std::string xfdf =
      ExportXfdf(document(), EPDF_FORM_EXPORT_SKIP_EMPTY_REQUIRED);
  ASSERT_FALSE(xfdf.empty());
  EXPECT_NE(std::string::npos,
            xfdf.find("<field name=\"Listbox_MultiSelectMultipleValues\">"));
  EXPECT_NE(std::string::npos, xfdf.find("<value>Epsilon</value>"));
  EXPECT_NE(std::string::npos, xfdf.find("<value>Gamma</value>"));
}

// FDF export reads a filled layer's values.
TEST_F(EPDFFormEmbedderTest, FdfExportReadsALayersValues) {
  LayerDoc doc;
  ASSERT_TRUE(OpenLayer("orphan_widgets.pdf", &doc));
  ASSERT_TRUE(embedpdf_test::FillTextField(doc.layer, 4u, L"Bob"));
  const std::string fdf = ExportFdf(doc.layer);
  ASSERT_FALSE(fdf.empty());
  EXPECT_NE(std::string::npos, fdf.find("Bob"));
}

TEST_F(EPDFFormEmbedderTest, ExportXFDF) {
  ASSERT_TRUE(OpenDocument("toggle_fields.pdf"));
  const std::string xfdf = ExportXfdf(document());
  ASSERT_FALSE(xfdf.empty());
  EXPECT_NE(std::string::npos, xfdf.find("<?xml version=\"1.0\""));
  // Attributes serialize in map order (xml:space before xmlns); assert them
  // individually rather than positionally.
  EXPECT_NE(std::string::npos, xfdf.find("<xfdf "));
  EXPECT_NE(std::string::npos,
            xfdf.find("xmlns=\"http://ns.adobe.com/xfdf/\""));
  EXPECT_NE(std::string::npos, xfdf.find("xml:space=\"preserve\""));
  // Values are whitespace-exact: no injected newlines inside <value>.
  EXPECT_NE(std::string::npos, xfdf.find("<value>abc</value>"));
  EXPECT_NE(std::string::npos, xfdf.find("<value>x</value>"));
  // Hierarchical names nest per component.
  EXPECT_NE(std::string::npos, xfdf.find("<field name=\"billing\">"));
  EXPECT_NE(std::string::npos, xfdf.find("<field name=\"name\""));
}

// XFDF export escapes what a value holds.
TEST_F(EPDFFormEmbedderTest, XfdfExportEscapesValues) {
  LayerDoc doc;
  ASSERT_TRUE(OpenLayer("toggle_fields.pdf", &doc));
  ASSERT_TRUE(SetOneValue(doc.layer, 17u, L"a<b>&\"c\" 'd'"));
  const std::string xfdf = ExportXfdf(doc.layer);
  EXPECT_NE(std::string::npos,
            xfdf.find("<value>a&lt;b&gt;&amp;&quot;c&quot; &apos;d&apos;"
                      "</value>"))
      << xfdf;
}

TEST_F(EPDFFormEmbedderTest, RepairLinksRecoveredFields) {
  ASSERT_TRUE(OpenDocument("orphan_widgets.pdf"));

  EPDF_FORM_REPAIR_REPORT report;
  ASSERT_TRUE(EPDFForm_Repair(document(), 0, &report));
  EXPECT_EQ(0u, report.acroform_created);
  EXPECT_EQ(2u, report.fields_linked);  // orphan_check + orphan_radio root
  EXPECT_EQ(0u, report.widgets_linked);
  EXPECT_EQ(0u, report.fields_unrepairable);

  // The reconciliation is now durable structure, not an in-memory patch.
  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  ASSERT_EQ(3, EPDFForm_CountFields(model));
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(EPDF_FORMFIELD_ORIGIN_ACROFORM,
              EPDFForm_GetFieldOrigin(model, i));
  }
  EPDFForm_CloseModel(model);

  // Idempotent: a second pass fixes nothing.
  ASSERT_TRUE(EPDFForm_Repair(document(), 0, &report));
  EXPECT_EQ(0u, report.fields_linked);
  EXPECT_EQ(0u, report.widgets_linked);
}

TEST_F(EPDFFormEmbedderTest, RepairCreatesAcroFormAndLinksKids) {
  ASSERT_TRUE(OpenDocument("widgets_no_acroform.pdf"));

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  EXPECT_EQ(EPDF_FORMKIND_NONE, EPDFForm_GetFormKind(model));
  ASSERT_EQ(2, EPDFForm_CountFields(model));
  EPDFForm_CloseModel(model);

  EPDF_FORM_REPAIR_REPORT report;
  ASSERT_TRUE(EPDFForm_Repair(document(), 0, &report));
  EXPECT_EQ(1u, report.acroform_created);
  EXPECT_EQ(2u, report.fields_linked);   // orphan_text + gap_radio
  EXPECT_EQ(1u, report.widgets_linked);  // widget 7 into gap_radio's /Kids
  EXPECT_EQ(0u, report.fields_unrepairable);

  model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  EXPECT_EQ(EPDF_FORMKIND_ACROFORM, EPDFForm_GetFormKind(model));
  ASSERT_EQ(2, EPDFForm_CountFields(model));
  const int radio = EPDFForm_GetFieldIndexByObjNum(model, 5u);
  ASSERT_GE(radio, 0);
  EXPECT_EQ(EPDF_FORMFIELD_ORIGIN_ACROFORM,
            EPDFForm_GetFieldOrigin(model, radio));
  EXPECT_EQ(2, EPDFForm_CountFieldWidgets(model, radio));
  EPDFForm_CloseModel(model);
}

// Repair on a layer is a tiny structural delta, and it survives a delta
// save/reload: the repaired document stays repaired.
TEST_F(EPDFFormEmbedderTest, RepairOnLayerIsDurable) {
  LayerDoc doc;
  ASSERT_TRUE(OpenLayer("orphan_widgets.pdf", &doc));

  EPDF_FORM_REPAIR_REPORT report;
  ASSERT_TRUE(EPDFForm_Repair(doc.layer, 0, &report));
  EXPECT_EQ(2u, report.fields_linked);
  // /AcroForm lives inline in the catalog, so linking promotes exactly the
  // root object and nothing else.
  EXPECT_EQ(1ul, EPDFLayer_GetPromotedObjectCount(doc.layer));
  EXPECT_TRUE(EPDFLayer_IsObjectPromoted(doc.layer, 1u));

  // Round-trip the delta into a second layer over the same base.
  ClearString();
  EPDFLayerSaveStatus save_status;
  ASSERT_TRUE(EPDFLayer_SaveDelta(doc.layer, this, &save_status));
  const std::string delta = GetString();
  ASSERT_FALSE(delta.empty());

  TestLoader loader(pdfium::as_bytes(pdfium::span(delta.data(), delta.size())));
  FPDF_FILEACCESS file_access = {};
  file_access.m_FileLen = static_cast<unsigned long>(delta.size());
  file_access.m_GetBlock = TestLoader::GetBlock;
  file_access.m_Param = &loader;

  EPDFLayerOpenStatus status;
  FPDF_DOCUMENT second =
      EPDFLayer_OpenLayer(doc.base, &file_access, nullptr, &status);
  ASSERT_TRUE(second);
  EXPECT_EQ(EPDFLayerOpenStatus_kSuccess, status);

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(second);
  ASSERT_TRUE(model);
  ASSERT_EQ(3, EPDFForm_CountFields(model));
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(EPDF_FORMFIELD_ORIGIN_ACROFORM,
              EPDFForm_GetFieldOrigin(model, i));
  }
  EPDFForm_CloseModel(model);
  FPDF_CloseDocument(second);
}

TEST_F(EPDFFormEmbedderTest, RepairBakesMissingAppearances) {
  ASSERT_TRUE(OpenDocument("toggle_fields.pdf"));

  EPDF_FORM_REPAIR_REPORT report;
  ASSERT_TRUE(
      EPDFForm_Repair(document(), EPDF_FORM_REPAIR_BAKE_APPEARANCES, &report));
  // maxlen_text (4) and billing.name (17) ship without /AP.
  EXPECT_GE(report.appearances_baked, 2u);
  EXPECT_EQ(0u, report.need_appearances_cleared);  // flag was never set

  // billing.name is /Annots index 7 on the page; it has an /AP now.
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);
  {
    ScopedFPDFAnnotation annot(FPDFPage_GetAnnot(page, 7));
    ASSERT_TRUE(annot);
    EXPECT_GT(FPDFAnnot_GetAP(annot.get(), FPDF_ANNOT_APPEARANCEMODE_NORMAL,
                              nullptr, 0),
              2u);
  }
  UnloadPage(page);

  // Idempotent: everything has an appearance now.
  ASSERT_TRUE(
      EPDFForm_Repair(document(), EPDF_FORM_REPAIR_BAKE_APPEARANCES, &report));
  EXPECT_EQ(0u, report.appearances_baked);
}

TEST_F(EPDFFormEmbedderTest, RepairBakeClearsNeedAppearances) {
  ASSERT_TRUE(OpenDocument("toggle_fields.pdf"));
  CPDF_Document* doc = CPDFDocumentFromFPDFDocument(document());
  ASSERT_TRUE(doc);
  RetainPtr<CPDF_Dictionary> acro_form =
      doc->GetMutableRoot()->GetMutableDictFor("AcroForm");
  ASSERT_TRUE(acro_form);
  acro_form->SetNewFor<CPDF_Boolean>("NeedAppearances", true);

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  EXPECT_TRUE(EPDFForm_GetNeedAppearances(model));
  EPDFForm_CloseModel(model);

  EPDF_FORM_REPAIR_REPORT report;
  ASSERT_TRUE(
      EPDFForm_Repair(document(), EPDF_FORM_REPAIR_BAKE_APPEARANCES, &report));
  EXPECT_GT(report.appearances_baked, 0u);
  EXPECT_EQ(1u, report.need_appearances_cleared);
  EXPECT_FALSE(acro_form->KeyExist("NeedAppearances"));

  model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  EXPECT_FALSE(EPDFForm_GetNeedAppearances(model));
  EPDFForm_CloseModel(model);
}

namespace {

// Create an unattached widget annotation through the ANNOTATION API - the
// authoring model's first step (widgets are born as annotations).
uint32_t CreateWidgetAnnot(FPDF_PAGE page,
                           float left,
                           float bottom,
                           float right,
                           float top) {
  // EPDFPage_CreateAnnot creates an INDIRECT annotation (durable object
  // number), unlike upstream FPDFPage_CreateAnnot.
  ScopedFPDFAnnotation annot(EPDFPage_CreateAnnot(page, FPDF_ANNOT_WIDGET));
  if (!annot) {
    return 0;
  }
  FS_RECTF rect{left, top, right, bottom};
  if (!FPDFAnnot_SetRect(annot.get(), &rect)) {
    return 0;
  }
  return EPDFAnnot_GetObjectNumber(annot.get());
}

// The entries of a toggle field's own values list (/Opt), as text.
std::vector<std::wstring> OwnValuesList(FPDF_DOCUMENT document,
                                        uint32_t field_objnum) {
  std::vector<std::wstring> entries;
  RetainPtr<const CPDF_Dictionary> field =
      GetEffectiveIndirectDictionary(document, field_objnum);
  RetainPtr<const CPDF_Array> list =
      field ? field->GetArrayFor("Opt") : nullptr;
  for (size_t i = 0; list && i < list->size(); ++i) {
    const WideString entry = list->GetUnicodeTextAt(i);
    entries.emplace_back(entry.c_str(), entry.GetLength());
  }
  return entries;
}

// Each widget's export value and on-state name of the field named |name|.
std::vector<std::pair<std::wstring, std::string>> ToggleWidgets(
    FPDF_DOCUMENT document,
    const wchar_t* name) {
  std::vector<std::pair<std::wstring, std::string>> widgets;
  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document);
  const int index = model ? FieldIndexByName(model, name) : -1;
  for (int i = 0; index >= 0 && i < EPDFForm_CountFieldWidgets(model, index);
       ++i) {
    widgets.emplace_back(GetWidgetExportValue(model, index, i),
                         GetWidgetOnState(model, index, i));
  }
  if (model) {
    EPDFForm_CloseModel(model);
  }
  return widgets;
}

}  // namespace

TEST_F(EPDFFormEmbedderTest, CreateUnplacedFieldBootstrapsAcroForm) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));

  const uint32_t field = EPDFForm_CreateField(
      document(), 4 /* text */, GetFPDFWideString(L"billing.name").get(), 0);
  ASSERT_GT(field, 0u);

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  EXPECT_EQ(EPDF_FORMKIND_ACROFORM, EPDFForm_GetFormKind(model));
  ASSERT_EQ(1, EPDFForm_CountFields(model));
  EXPECT_EQ(L"billing.name", GetWideString(EPDFForm_GetFieldName, model, 0));
  EXPECT_EQ(EPDF_FORMFIELD_FAMILY_TEXT, EPDFForm_GetFieldFamily(model, 0));
  EXPECT_EQ(EPDF_FORMFIELD_ORIGIN_ACROFORM, EPDFForm_GetFieldOrigin(model, 0));
  EXPECT_EQ(0, EPDFForm_CountFieldWidgets(model, 0));  // unplaced
  EPDFForm_CloseModel(model);

  // Sibling collisions fail without touching the tree.
  EXPECT_EQ(0u,
            EPDFForm_CreateField(document(), 4,
                                 GetFPDFWideString(L"billing.name").get(), 0));
  EXPECT_EQ(0u, EPDFForm_CreateField(document(), 4,
                                     GetFPDFWideString(L"billing").get(), 0));

  model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  EXPECT_EQ(1, EPDFForm_CountFields(model));
  EPDFForm_CloseModel(model);
}

// A field made before its widgets (the engine creates a field, sets its flags,
// then attaches its widgets) has nothing to draw on: a flag or a value drawn
// then puts no appearance on the field itself. Its widget, once attached, is
// drawn.
TEST_F(EPDFFormEmbedderTest, AFieldWithoutWidgetsGetsNoDrawing) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);

  const uint32_t field = EPDFForm_CreateField(
      document(), 4 /* text */, GetFPDFWideString(L"notes").get(), 0);
  ASSERT_GT(field, 0u);
  ASSERT_TRUE(EPDFForm_SetFieldFlags(document(), field,
                                     pdfium::form_flags::kReadOnly, 0));
  ASSERT_TRUE(embedpdf_test::FillTextField(document(), field, L"Unplaced"));
  RetainPtr<const CPDF_Dictionary> field_dict =
      GetEffectiveIndirectDictionary(document(), field);
  ASSERT_TRUE(field_dict);
  EXPECT_FALSE(field_dict->KeyExist("AP"));

  const uint32_t widget = CreateWidgetAnnot(page, 20, 200, 180, 240);
  ASSERT_GT(widget, 0u);
  ASSERT_TRUE(
      EPDFForm_AttachWidget(document(), field, widget, nullptr, nullptr, 0));
  ASSERT_TRUE(embedpdf_test::FillTextField(document(), field, L"Placed"));
  field_dict = GetEffectiveIndirectDictionary(document(), field);
  ASSERT_TRUE(field_dict);
  EXPECT_FALSE(field_dict->KeyExist("AP"));
  EXPECT_NE(std::wstring::npos,
            GetEffectiveWidgetAppearance(document(), widget).find(L"Placed"));
  UnloadPage(page);
}

// A field of any kind can be one object with its widget: the widget becomes the
// field, keeping its number and its place on the page, and gets what a widget
// that joins a field gets.
TEST_F(EPDFFormEmbedderTest, AMergedFieldIsItsWidget) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);

  struct Case {
    int family;
    const wchar_t* name;
    const char* on_state;
  };
  static constexpr Case kCases[] = {
      {EPDF_FORMFIELD_FAMILY_PUSHBUTTON, L"button", nullptr},
      {EPDF_FORMFIELD_FAMILY_CHECKBOX, L"checkbox", "agreed"},
      {EPDF_FORMFIELD_FAMILY_RADIO, L"radio", "male"},
      {EPDF_FORMFIELD_FAMILY_TEXT, L"text", nullptr},
      {EPDF_FORMFIELD_FAMILY_COMBOBOX, L"combo", nullptr},
      {EPDF_FORMFIELD_FAMILY_LISTBOX, L"list", nullptr},
      {EPDF_FORMFIELD_FAMILY_SIGNATURE, L"signature", nullptr},
  };
  float bottom = 20;
  for (const Case& c : kCases) {
    SCOPED_TRACE(testing::Message() << "family " << c.family);
    const uint32_t widget =
        CreateWidgetAnnot(page, 20, bottom, 120, bottom + 20);
    bottom += 24;
    ASSERT_GT(widget, 0u);
    ASSERT_TRUE(EPDFForm_CreateMergedField(document(), c.family,
                                           GetFPDFWideString(c.name).get(),
                                           widget, c.on_state));

    EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
    ASSERT_TRUE(model);
    const int index = EPDFForm_GetFieldIndexByObjNum(model, widget);
    ASSERT_GE(index, 0);
    EXPECT_EQ(c.name, GetWideString(EPDFForm_GetFieldName, model, index));
    EXPECT_EQ(c.family, EPDFForm_GetFieldFamily(model, index));
    EXPECT_EQ(EPDF_FORMFIELD_ORIGIN_ACROFORM,
              EPDFForm_GetFieldOrigin(model, index));
    ASSERT_EQ(1, EPDFForm_CountFieldWidgets(model, index));
    EXPECT_EQ(widget, EPDFForm_GetFieldWidgetObjNum(model, index, 0));
    EXPECT_EQ(c.on_state ? c.on_state : "", GetWidgetOnState(model, index, 0));
    EXPECT_FALSE(EPDFForm_IsFieldWidgetChecked(model, index, 0));
    EPDFForm_CloseModel(model);

    RetainPtr<const CPDF_Dictionary> dict =
        GetEffectiveIndirectDictionary(document(), widget);
    ASSERT_TRUE(dict);
    EXPECT_FALSE(dict->KeyExist(pdfium::form_fields::kKids));
    EXPECT_FALSE(dict->KeyExist(pdfium::form_fields::kParent));
    EXPECT_EQ(static_cast<int>(pdfium::annotation_flags::kPrint),
              dict->GetIntegerFor("F"));
    EXPECT_EQ(c.on_state ? "Off" : "", dict->GetNameFor("AS"));
    EXPECT_TRUE(dict->KeyExist("AP"));
  }
  EXPECT_EQ(static_cast<int>(std::size(kCases)), FPDFPage_GetAnnotCount(page));

  // A signature field among them: /SigFlags says so.
  RetainPtr<const CPDF_Dictionary> acro_form =
      CPDFDocumentFromFPDFDocument(document())
          ->GetRoot()
          ->GetDictFor("AcroForm");
  ASSERT_TRUE(acro_form);
  EXPECT_EQ(1, acro_form->GetIntegerFor("SigFlags"));
  UnloadPage(page);
}

// The drawing of a merged field is the one the same widget gets as a kid.
TEST_F(EPDFFormEmbedderTest, AMergedFieldIsDrawnAndFilledLikeAnyOther) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);
  const uint32_t merged = CreateWidgetAnnot(page, 20, 20, 180, 40);
  ASSERT_TRUE(EPDFForm_CreateMergedField(document(), EPDF_FORMFIELD_FAMILY_TEXT,
                                         GetFPDFWideString(L"merged").get(),
                                         merged, nullptr));
  const uint32_t field =
      EPDFForm_CreateField(document(), EPDF_FORMFIELD_FAMILY_TEXT,
                           GetFPDFWideString(L"apart").get(), 0);
  const uint32_t kid = CreateWidgetAnnot(page, 20, 60, 180, 80);
  ASSERT_TRUE(
      EPDFForm_AttachWidget(document(), field, kid, nullptr, nullptr, 0));

  ASSERT_TRUE(embedpdf_test::FillTextField(document(), merged, L"Ada"));
  ASSERT_TRUE(embedpdf_test::FillTextField(document(), field, L"Ada"));
  const std::wstring drawing = GetEffectiveWidgetAppearance(document(), merged);
  EXPECT_NE(std::wstring::npos, drawing.find(L"Ada"));
  EXPECT_EQ(GetEffectiveWidgetAppearance(document(), kid), drawing);
  UnloadPage(page);
}

// A dotted name puts a merged field under its parents, made on the way or
// shared with a field that is there.
TEST_F(EPDFFormEmbedderTest, AMergedFieldTakesItsPlaceInTheTree) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);
  const uint32_t name = CreateWidgetAnnot(page, 20, 20, 180, 40);
  const uint32_t city = CreateWidgetAnnot(page, 20, 60, 180, 80);
  ASSERT_TRUE(EPDFForm_CreateMergedField(
      document(), EPDF_FORMFIELD_FAMILY_TEXT,
      GetFPDFWideString(L"billing.name").get(), name, nullptr));
  ASSERT_TRUE(EPDFForm_CreateMergedField(
      document(), EPDF_FORMFIELD_FAMILY_TEXT,
      GetFPDFWideString(L"billing.city").get(), city, nullptr));

  RetainPtr<const CPDF_Dictionary> parent =
      GetEffectiveIndirectDictionary(document(), name)
          ->GetDictFor(pdfium::form_fields::kParent);
  ASSERT_TRUE(parent);
  EXPECT_EQ(parent, GetEffectiveIndirectDictionary(document(), city)
                        ->GetDictFor(pdfium::form_fields::kParent));
  EXPECT_EQ(2u, parent->GetArrayFor(pdfium::form_fields::kKids)->size());

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  EXPECT_EQ(2, EPDFForm_CountFields(model));
  EXPECT_EQ(EPDFForm_GetFieldIndexByObjNum(model, name),
            FieldIndexByName(model, L"billing.name"));
  EXPECT_EQ(EPDFForm_GetFieldIndexByObjNum(model, city),
            FieldIndexByName(model, L"billing.city"));
  EPDFForm_CloseModel(model);

  // Deleting them unlinks the fields and the parent they leave empty. No kid
  // is detached: the widgets are the fields, and stay on their page.
  for (uint32_t field : {name, city}) {
    unsigned long detached = 99;
    ASSERT_TRUE(EPDFForm_DeleteField(document(), field, nullptr, 0, &detached));
    EXPECT_EQ(0ul, detached);
  }
  EXPECT_EQ(0u, CPDFDocumentFromFPDFDocument(document())
                    ->GetRoot()
                    ->GetDictFor("AcroForm")
                    ->GetArrayFor("Fields")
                    ->size());
  EXPECT_EQ(2, FPDFPage_GetAnnotCount(page));
  UnloadPage(page);
}

// A second widget splits a field this API merged, as it splits one another
// program did: the field keeps its number, its widget moves to a new one.
TEST_F(EPDFFormEmbedderTest, ASecondWidgetSplitsAMergedField) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);
  const uint32_t field = CreateWidgetAnnot(page, 20, 20, 40, 40);
  ASSERT_TRUE(EPDFForm_CreateMergedField(
      document(), EPDF_FORMFIELD_FAMILY_RADIO,
      GetFPDFWideString(L"gender").get(), field, "male"));
  // Its own widget can't be detached or attached.
  EXPECT_FALSE(EPDFForm_DetachWidget(document(), field, field));
  EXPECT_FALSE(
      EPDFForm_AttachWidget(document(), field, field, "male", nullptr, 0));

  const uint32_t second = CreateWidgetAnnot(page, 60, 20, 80, 40);
  ASSERT_TRUE(
      EPDFForm_AttachWidget(document(), field, second, "female", nullptr, 0));
  EXPECT_EQ((std::vector<std::pair<std::wstring, std::string>>{
                {L"male", "male"}, {L"female", "female"}}),
            ToggleWidgets(document(), L"gender"));
  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  const int index = EPDFForm_GetFieldIndexByObjNum(model, field);
  ASSERT_GE(index, 0);
  EXPECT_NE(field, EPDFForm_GetFieldWidgetObjNum(model, index, 0));
  EXPECT_EQ(second, EPDFForm_GetFieldWidgetObjNum(model, index, 1));
  EPDFForm_CloseModel(model);
  EXPECT_EQ(2, FPDFPage_GetAnnotCount(page));
  UnloadPage(page);
}

// What can't become a merged field is refused before anything is written.
TEST_F(EPDFFormEmbedderTest, AMergedFieldRefusalWritesNothing) {
  LayerDoc doc;
  ASSERT_TRUE(OpenLayer("hello_world.pdf", &doc));
  FPDF_PAGE page = FPDF_LoadPage(doc.layer, 0);
  ASSERT_TRUE(page);
  const uint32_t taken = CreateWidgetAnnot(page, 20, 20, 180, 40);
  ASSERT_TRUE(EPDFForm_CreateMergedField(
      doc.layer, EPDF_FORMFIELD_FAMILY_TEXT,
      GetFPDFWideString(L"billing.name").get(), taken, nullptr));
  const uint32_t group =
      EPDFForm_CreateField(doc.layer, EPDF_FORMFIELD_FAMILY_TEXT,
                           GetFPDFWideString(L"note").get(), 0);
  const uint32_t kid = CreateWidgetAnnot(page, 20, 60, 180, 80);
  ASSERT_TRUE(
      EPDFForm_AttachWidget(doc.layer, group, kid, nullptr, nullptr, 0));
  const uint32_t widget = CreateWidgetAnnot(page, 20, 100, 180, 120);
  ScopedFPDFAnnotation square_annot(
      EPDFPage_CreateAnnot(page, FPDF_ANNOT_SQUARE));
  const uint32_t square = EPDFAnnot_GetObjectNumber(square_annot.get());
  square_annot.reset();
  FPDF_ClosePage(page);
  ASSERT_GT(widget, 0u);
  ASSERT_GT(square, 0u);

  struct Case {
    const char* what;
    int family;
    const wchar_t* name;
    uint32_t widget;
    const char* on_state;
  };
  const Case cases[] = {
      {"a taken name", 4, L"billing.name", widget, nullptr},
      {"the name of a group of fields", 4, L"billing", widget, nullptr},
      {"a name under a field", 4, L"note.more", widget, nullptr},
      {"an empty name", 4, L"", widget, nullptr},
      {"an empty segment", 4, L"billing..city", widget, nullptr},
      {"no name", 4, nullptr, widget, nullptr},
      {"an unknown family", 0, L"new", widget, nullptr},
      {"a checkbox without an on-state", 2, L"new", widget, nullptr},
      {"a radio button whose on-state is Off", 3, L"new", widget, "Off"},
      {"no widget", 4, L"new", 0, nullptr},
      {"an object that isn't there", 4, L"new", 999999, nullptr},
      {"an annotation of another kind", 4, L"new", square, nullptr},
      {"a field's kid", 4, L"new", kid, nullptr},
      {"a merged field", 4, L"new", taken, nullptr},
  };
  const unsigned long promoted = EPDFLayer_GetPromotedObjectCount(doc.layer);
  const unsigned long last = EPDFLayer_GetLastObjectNumber(doc.layer);
  for (const Case& c : cases) {
    SCOPED_TRACE(c.what);
    ScopedFPDFWideString name = c.name ? GetFPDFWideString(c.name) : nullptr;
    EXPECT_FALSE(EPDFForm_CreateMergedField(doc.layer, c.family, name.get(),
                                            c.widget, c.on_state));
    EXPECT_EQ(promoted, EPDFLayer_GetPromotedObjectCount(doc.layer));
    EXPECT_EQ(last, EPDFLayer_GetLastObjectNumber(doc.layer));
  }
  RetainPtr<const CPDF_Dictionary> untouched =
      GetEffectiveIndirectDictionary(doc.layer, widget);
  ASSERT_TRUE(untouched);
  EXPECT_FALSE(untouched->KeyExist(pdfium::form_fields::kFT));
  EXPECT_FALSE(untouched->KeyExist(pdfium::form_fields::kT));
  EXPECT_FALSE(untouched->KeyExist("AP"));

  // The same widget, asked for rightly.
  EXPECT_TRUE(EPDFForm_CreateMergedField(
      doc.layer, EPDF_FORMFIELD_FAMILY_TEXT,
      GetFPDFWideString(L"billing.city").get(), widget, nullptr));
}

// A parent hands its /Ff down to the fields under it. A new field has its
// family's flags and no others, or a parent's radio flag would turn a new check
// box into a radio button.
TEST_F(EPDFFormEmbedderTest, ANewFieldHasItsFamilysFlagsUnderAnyParent) {
  constexpr struct {
    int family;
    const char* on_state;
    uint32_t flags;
  } kFamilies[] = {
      {EPDF_FORMFIELD_FAMILY_PUSHBUTTON, nullptr, 1u << 16},
      {EPDF_FORMFIELD_FAMILY_CHECKBOX, "Yes", 0},
      {EPDF_FORMFIELD_FAMILY_RADIO, "Yes", 1u << 15},
      {EPDF_FORMFIELD_FAMILY_TEXT, nullptr, 0},
      {EPDF_FORMFIELD_FAMILY_COMBOBOX, nullptr, 1u << 17},
      {EPDF_FORMFIELD_FAMILY_LISTBOX, nullptr, 0},
      {EPDF_FORMFIELD_FAMILY_SIGNATURE, nullptr, 0},
  };
  auto check = [&](const std::string& pdf, const wchar_t* name, bool merged) {
    for (const auto& family : kFamilies) {
      SCOPED_TRACE(family.family);
      LayerDoc doc;
      ASSERT_TRUE(OpenLayerFromMemory(pdf, &doc));
      ScopedFPDFWideString full_name = GetFPDFWideString(name);
      uint32_t field = 4;
      if (merged) {
        ASSERT_TRUE(EPDFForm_CreateMergedField(
            doc.layer, family.family, full_name.get(), field, family.on_state));
      } else {
        field =
            EPDFForm_CreateField(doc.layer, family.family, full_name.get(), 0);
        ASSERT_GT(field, 0u);
      }
      EPDF_FORM_MODEL model = EPDFForm_LoadModel(doc.layer);
      ASSERT_TRUE(model);
      const int index = EPDFForm_GetFieldIndexByObjNum(model, field);
      EXPECT_GE(index, 0);
      EXPECT_EQ(family.family, EPDFForm_GetFieldFamily(model, index));
      EXPECT_EQ(family.flags, EPDFForm_GetFieldFlags(model, index));
      EPDFForm_CloseModel(model);
    }
  };
  // Radio button, push button, combo box, read-only.
  for (const char* flags : {"32768", "65536", "131072", "1"}) {
    SCOPED_TRACE(flags);
    const std::string group =
        "<< /T (group) /Kids [6 0 R] /Ff " + std::string(flags) + " >>";
    const std::string pdf = MakePdf({
        "<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [5 0 R] >> >>",
        "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Annots [4 0 R] "
        ">>",
        "<< /Type /Annot /Subtype /Widget /Rect [10 10 90 40] /P 3 0 R >>",
        group,
        "<< /T (choice) /Parent 5 0 R /FT /Btn >>",
    });
    // The field right under that parent, and under a new node between the two.
    for (const wchar_t* name : {L"group.new", L"group.sub.new"}) {
      check(pdf, name, /*merged=*/false);
      check(pdf, name, /*merged=*/true);
    }
  }
}

// An annotation that is in no field can still carry a /Ff.
TEST_F(EPDFFormEmbedderTest, AMergedFieldDropsTheFlagsItsWidgetCarried) {
  LayerDoc doc;
  ASSERT_TRUE(OpenLayerFromMemory(
      MakePdf({
          "<< /Type /Catalog /Pages 2 0 R >>",
          "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
          "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Annots [4 0 "
          "R] >>",
          "<< /Type /Annot /Subtype /Widget /Rect [10 10 30 30] /P 3 0 R "
          "/Ff 32769 >>",
      }),
      &doc));
  ASSERT_TRUE(
      EPDFForm_CreateMergedField(doc.layer, EPDF_FORMFIELD_FAMILY_CHECKBOX,
                                 GetFPDFWideString(L"agreed").get(), 4, "Yes"));
  EPDF_FORM_MODEL model = EPDFForm_LoadModel(doc.layer);
  ASSERT_TRUE(model);
  const int index = EPDFForm_GetFieldIndexByObjNum(model, 4);
  EXPECT_GE(index, 0);
  EXPECT_EQ(EPDF_FORMFIELD_FAMILY_CHECKBOX,
            EPDFForm_GetFieldFamily(model, index));
  EXPECT_EQ(0u, EPDFForm_GetFieldFlags(model, index));
  EPDFForm_CloseModel(model);
}

// Where a form holds something else than the dictionary or array a new field
// goes in, the call fails, and it finds that out before it writes.
TEST_F(EPDFFormEmbedderTest, ABrokenFormRefusesANewFieldWithoutAWrite) {
  constexpr struct {
    const char* what;
    const char* form;    // the catalog's /AcroForm
    const char* object;  // object 5
  } kCases[] = {
      {"/AcroForm is a number", "42", "<< >>"},
      {"/AcroForm refers to an array", "5 0 R", "[]"},
      {"/AcroForm refers to a stream", "5 0 R",
       "<< /Length 3 >>\nstream\nabc\nendstream"},
      {"/AcroForm refers to nothing", "99 0 R", "<< >>"},
      {"/Fields is a dictionary", "<< /Fields << >> >>", "<< >>"},
      {"/Fields refers to a dictionary", "<< /Fields 5 0 R >>", "<< >>"},
      {"/Fields refers to nothing", "<< /Fields 99 0 R >>", "<< >>"},
      {"a parent's /Kids is a number", "<< /Fields [5 0 R] >>",
       "<< /T (group) /Kids 7 >>"},
      {"a parent's /Kids refers to a dictionary", "<< /Fields [5 0 R] >>",
       "<< /T (group) /Kids 4 0 R >>"},
  };
  for (const auto& c : kCases) {
    SCOPED_TRACE(c.what);
    LayerDoc doc;
    ASSERT_TRUE(OpenLayerFromMemory(
        MakePdf({
            "<< /Type /Catalog /Pages 2 0 R /AcroForm " + std::string(c.form) +
                " >>",
            "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
            "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] "
            "/Annots [4 0 R] >>",
            "<< /Type /Annot /Subtype /Widget /Rect [10 10 90 40] /P 3 0 R >>",
            c.object,
            "<< /T (field) /FT /Tx >>",
        }),
        &doc));
    const unsigned long last = EPDFLayer_GetLastObjectNumber(doc.layer);
    ScopedFPDFWideString name = GetFPDFWideString(L"group.new");
    EXPECT_EQ(0u, EPDFForm_CreateField(doc.layer, EPDF_FORMFIELD_FAMILY_TEXT,
                                       name.get(), 0));
    EXPECT_EQ(0u, EPDFLayer_GetPromotedObjectCount(doc.layer));
    EXPECT_FALSE(EPDFForm_CreateMergedField(
        doc.layer, EPDF_FORMFIELD_FAMILY_TEXT, name.get(), 4, nullptr));
    EXPECT_EQ(0u, EPDFLayer_GetPromotedObjectCount(doc.layer));
    EXPECT_EQ(last, EPDFLayer_GetLastObjectNumber(doc.layer));
  }
}

// The same of the other calls that write in the form's dictionary or a field's
// /Kids.
TEST_F(EPDFFormEmbedderTest, ABrokenFormRefusesAWidgetAndAnOrderWithoutAWrite) {
  // A field on its own, and one that is its widget.
  for (const char* field :
       {"<< /T (field) /FT /Tx /Kids 7 >>",
        "<< /T (field) /FT /Tx /Kids 7 /Type /Annot /Subtype /Widget "
        "/Rect [10 60 90 90] /P 3 0 R >>"}) {
    SCOPED_TRACE(field);
    LayerDoc doc;
    ASSERT_TRUE(OpenLayerFromMemory(
        MakePdf({
            "<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [5 0 R] >> >>",
            "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
            "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] "
            "/Annots [4 0 R 5 0 R] >>",
            "<< /Type /Annot /Subtype /Widget /Rect [10 10 90 40] /P 3 0 R >>",
            field,
        }),
        &doc));
    const unsigned long last = EPDFLayer_GetLastObjectNumber(doc.layer);
    EXPECT_FALSE(EPDFForm_AttachWidget(doc.layer, 5, 4, nullptr, nullptr, 0));
    EXPECT_EQ(0u, EPDFLayer_GetPromotedObjectCount(doc.layer));
    EXPECT_EQ(last, EPDFLayer_GetLastObjectNumber(doc.layer));
  }

  LayerDoc doc;
  ASSERT_TRUE(OpenLayerFromMemory(
      MakePdf({
          "<< /Type /Catalog /Pages 2 0 R /AcroForm 42 >>",
          "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
          "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] >>",
          "<< /T (field) /FT /Tx >>",
      }),
      &doc));
  const uint32_t order[] = {4};
  EXPECT_FALSE(EPDFForm_SetCalculationOrder(doc.layer, order, 1));
  EXPECT_EQ(0u, EPDFLayer_GetPromotedObjectCount(doc.layer));
}

// A field that lacks its /FT and is its widget: /Fields lists it, so it is no
// unattached widget. Made a field again it would be listed twice, or be its own
// parent; as another field's widget it would be in both.
TEST_F(EPDFFormEmbedderTest, AWidgetTheFormListsIsAField) {
  LayerDoc doc;
  ASSERT_TRUE(OpenLayerFromMemory(
      MakePdf({
          "<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [4 0 R 5 0 R] "
          ">> "
          ">>",
          "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
          "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Annots [4 0 "
          "R] >>",
          "<< /Type /Annot /Subtype /Widget /Rect [10 10 90 40] /P 3 0 R "
          "/T (group) >>",
          "<< /T (field) /FT /Tx >>",
      }),
      &doc));
  for (const wchar_t* name : {L"new", L"group.new"}) {
    EXPECT_FALSE(
        EPDFForm_CreateMergedField(doc.layer, EPDF_FORMFIELD_FAMILY_TEXT,
                                   GetFPDFWideString(name).get(), 4, nullptr));
    EXPECT_EQ(0u, EPDFLayer_GetPromotedObjectCount(doc.layer));
  }
  EXPECT_FALSE(EPDFForm_AttachWidget(doc.layer, 5, 4, nullptr, nullptr, 0));
  EXPECT_EQ(0u, EPDFLayer_GetPromotedObjectCount(doc.layer));
}

TEST_F(EPDFFormEmbedderTest, AttachWidgetsFormsARadioGroup) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);

  const uint32_t field = EPDFForm_CreateField(
      document(), 3 /* radio */, GetFPDFWideString(L"gender").get(), 0);
  ASSERT_GT(field, 0u);
  const uint32_t w1 = CreateWidgetAnnot(page, 20, 200, 40, 220);
  const uint32_t w2 = CreateWidgetAnnot(page, 60, 200, 80, 220);
  ASSERT_GT(w1, 0u);
  ASSERT_GT(w2, 0u);

  ASSERT_TRUE(EPDFForm_AttachWidget(document(), field, w1, "male", nullptr, 0));
  ASSERT_TRUE(
      EPDFForm_AttachWidget(document(), field, w2, "female", nullptr, 0));
  // Re-attaching an already attached widget fails.
  EXPECT_FALSE(
      EPDFForm_AttachWidget(document(), field, w1, "male", nullptr, 0));
  // Toggles demand a usable on-state name.
  EXPECT_FALSE(
      EPDFForm_AttachWidget(document(), field, w1, nullptr, nullptr, 0));

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  const int index = EPDFForm_GetFieldIndexByObjNum(model, field);
  ASSERT_GE(index, 0);
  ASSERT_EQ(2, EPDFForm_CountFieldWidgets(model, index));
  EXPECT_EQ("male", GetWidgetOnState(model, index, 0));
  EXPECT_EQ("female", GetWidgetOnState(model, index, 1));
  EPDFForm_CloseModel(model);

  // The newborn group is fillable at once.
  unsigned long changed = 0;
  const FPDF_BOOL first_on[] = {true, false};
  ASSERT_TRUE(EPDFForm_SetFieldWidgetsChecked(document(), field, first_on, 2,
                                              nullptr, 0, &changed));
  EXPECT_EQ(1ul, changed);
  ASSERT_TRUE(SetOneValue(document(), field, L"male"));
  model = EPDFForm_LoadModel(document());
  EXPECT_EQ(L"male", GetCurrentFieldValue(
                         model, EPDFForm_GetFieldIndexByObjNum(model, field)));
  EPDFForm_CloseModel(model);
  UnloadPage(page);
}

// A new widget takes the name the form model gives for its neighbour, so the
// two go on together, whatever the name's encoding.
TEST_F(EPDFFormEmbedderTest, AWidgetJoinsUnderANameInAnyEncoding) {
  ASSERT_TRUE(OpenDocumentFromMemory(RadioGroupNamed("Ja", "#82#AD#82#E9")));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);
  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  const std::string state = GetWidgetOnState(model, 0, 1);
  const std::wstring value = GetWidgetExportValue(model, 0, 1);
  EPDFForm_CloseModel(model);

  const uint32_t widget = CreateWidgetAnnot(page, 100, 20, 120, 40);
  ASSERT_GT(widget, 0u);
  ASSERT_TRUE(EPDFForm_AttachWidget(document(), 4u, widget, state.c_str(),
                                    GetFPDFWideString(value).get(), 0));
  const FPDF_BOOL both_on[] = {false, true, true};
  ASSERT_TRUE(EPDFForm_SetFieldWidgetsChecked(document(), 4u, both_on, 3,
                                              nullptr, 0, nullptr));
  EXPECT_EQ("\x82\xAD\x82\xE9", NameBytes(document(), 6u, "AS"));
  EXPECT_EQ("\x82\xAD\x82\xE9", NameBytes(document(), widget, "AS"));
  model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  EXPECT_EQ(state, GetWidgetOnState(model, 0, 2));
  EXPECT_EQ(value, GetWidgetExportValue(model, 0, 2));
  EPDFForm_CloseModel(model);
  UnloadPage(page);

  // A widget that is a field of its own takes one too.
  page = LoadPage(0);
  ASSERT_TRUE(page);
  const uint32_t box = CreateWidgetAnnot(page, 140, 20, 160, 40);
  ASSERT_TRUE(EPDFForm_CreateMergedField(document(), 2 /* checkbox */,
                                         GetFPDFWideString(L"box").get(), box,
                                         "ausgew#E4hlt"));
  const FPDF_BOOL on[] = {true};
  ASSERT_TRUE(EPDFForm_SetFieldWidgetsChecked(document(), box, on, 1, nullptr,
                                              0, nullptr));
  EXPECT_EQ("ausgew\xE4hlt", NameBytes(document(), box, "AS"));
  UnloadPage(page);
}

using ToggleWidgetList = std::vector<std::pair<std::wstring, std::string>>;

// The model says which checkbox or radio group names its values in a list
// (/Opt), also when the list repeats the on-state names, so its values read
// the same either way; a choice field's options are no such list.
TEST_F(EPDFFormEmbedderTest, ModelTellsAGroupWhoseValuesAListNames) {
  ASSERT_TRUE(OpenDocument("toggle_values_list.pdf"));
  {
    RetainPtr<CPDF_Dictionary> field =
        GetMutableIndirectDictionary(document(), 4u);
    ASSERT_TRUE(field);
    auto list = field->SetNewFor<CPDF_Array>("Opt");
    list->AppendNew<CPDF_String>("0");
    list->AppendNew<CPDF_String>("1");
  }
  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  for (const wchar_t* name : {L"choice", L"unison", L"agree"}) {
    SCOPED_TRACE(testing::Message() << name);
    const int index = FieldIndexByName(model, name);
    ASSERT_GE(index, 0);
    EXPECT_TRUE(EPDFForm_HasFieldValuesList(model, index));
  }
  const int choice = FieldIndexByName(model, L"choice");
  EXPECT_EQ(L"0", GetWidgetExportValue(model, choice, 0));
  EXPECT_EQ("0", GetWidgetOnState(model, choice, 0));
  EXPECT_FALSE(EPDFForm_HasFieldValuesList(model, -1));
  EPDFForm_CloseModel(model);
  CloseDocument();

  ASSERT_TRUE(OpenDocument("toggle_fields.pdf"));
  model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  EXPECT_FALSE(EPDFForm_HasFieldValuesList(
      model, FieldIndexByName(model, L"ntto_radio")));
  EXPECT_TRUE(EPDFForm_HasFieldValuesList(
      model, FieldIndexByName(model, L"opt_check")));
  EPDFForm_CloseModel(model);
  CloseDocument();

  ASSERT_TRUE(OpenDocument("combobox_form.pdf"));
  model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  ASSERT_GT(EPDFForm_CountFields(model), 0);
  for (int i = 0; i < EPDFForm_CountFields(model); ++i) {
    EXPECT_FALSE(EPDFForm_HasFieldValuesList(model, i));
  }
  EPDFForm_CloseModel(model);
}

// A radio group whose values a list in the field names (/Opt, as Acrobat
// writes repeated or non-Latin values): a new button's value is the list's
// entry at its place, so attaching writes it there. The on-state name is the
// caller's key: a button that repeats one shares its name.
TEST_F(EPDFFormEmbedderTest, AWidgetJoiningAListedGroupGetsItsValue) {
  ASSERT_TRUE(OpenDocument("toggle_values_list.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);
  ASSERT_EQ((ToggleWidgetList{{L"pick-a", "0"}, {L"pick-b", "1"}}),
            ToggleWidgets(document(), L"choice"));

  const uint32_t repeat = CreateWidgetAnnot(page, 20, 100, 40, 120);
  ASSERT_TRUE(EPDFForm_AttachWidget(document(), 4u, repeat, "0",
                                    GetFPDFWideString(L"pick-a").get(), 0));
  const uint32_t added = CreateWidgetAnnot(page, 60, 100, 80, 120);
  ASSERT_TRUE(EPDFForm_AttachWidget(document(), 4u, added, "2",
                                    GetFPDFWideString(L"pick-c").get(), 0));
  // No value: the on-state name is the value, as without a list.
  const uint32_t named = CreateWidgetAnnot(page, 100, 100, 120, 120);
  ASSERT_TRUE(EPDFForm_AttachWidget(document(), 4u, named, "3", nullptr, 0));
  // An empty value reads back as another one: refused, nothing written.
  const uint32_t empty = CreateWidgetAnnot(page, 140, 100, 160, 120);
  EXPECT_FALSE(EPDFForm_AttachWidget(document(), 4u, empty, "4",
                                     GetFPDFWideString(L"").get(), 0));
  EXPECT_FALSE(GetEffectiveIndirectDictionary(document(), empty)
                   ->KeyExist(pdfium::form_fields::kParent));

  EXPECT_EQ((ToggleWidgetList{{L"pick-a", "0"},
                              {L"pick-b", "1"},
                              {L"pick-a", "0"},
                              {L"pick-c", "2"},
                              {L"3", "3"}}),
            ToggleWidgets(document(), L"choice"));
  EXPECT_EQ((std::vector<std::wstring>{L"pick-a", L"pick-b", L"pick-a",
                                       L"pick-c", L"3"}),
            OwnValuesList(document(), 4u));
  UnloadPage(page);
}

// A list that is an object of its own may be named by more than the field:
// it stays as it is, and the field gets a list of its own.
TEST_F(EPDFFormEmbedderTest, AListThatIsAnObjectStaysAsItIs) {
  ASSERT_TRUE(OpenDocument("toggle_values_list.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);

  const uint32_t widget = CreateWidgetAnnot(page, 100, 200, 120, 220);
  ASSERT_TRUE(EPDFForm_AttachWidget(document(), 8u, widget, "0",
                                    GetFPDFWideString(L"same").get(), 0));

  EXPECT_EQ((ToggleWidgetList{{L"same", "0"}, {L"same", "0"}, {L"same", "0"}}),
            ToggleWidgets(document(), L"unison"));
  RetainPtr<const CPDF_Dictionary> field =
      GetEffectiveIndirectDictionary(document(), 8u);
  ASSERT_TRUE(field);
  RetainPtr<const CPDF_Object> list = field->GetObjectFor("Opt");
  ASSERT_TRUE(list);
  ASSERT_TRUE(list->IsArray());  // direct, the field's own
  EXPECT_EQ(3u, list->AsArray()->size());
  RetainPtr<const CPDF_Array> shared = ToArray(
      CPDFDocumentFromFPDFDocument(document())->GetOrParseIndirectObject(7u));
  ASSERT_TRUE(shared);
  EXPECT_EQ(2u, shared->size());
  UnloadPage(page);
}

// A list with fewer entries than the field has widgets. Acrobat reads a
// widget the list has no entry for by its on-state name, where
// CPDF_FormControl::GetExportValue() reads "Yes": each place the list lacks
// before the new widget's gets that widget's on-state name, so the value
// Acrobat shows stays the same, for the button that is on too, and after the
// new widget leaves again.
TEST_F(EPDFFormEmbedderTest, AShortListIsFilledBeforeTheNewPlace) {
  ASSERT_TRUE(OpenDocument("toggle_values_list.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);
  {
    RetainPtr<CPDF_Dictionary> field =
        GetMutableIndirectDictionary(document(), 4u);
    ASSERT_TRUE(field);
    auto list = field->SetNewFor<CPDF_Array>("Opt");
    list->AppendNew<CPDF_String>("pick-a");
  }
  ASSERT_EQ(L"Yes", ToggleWidgets(document(), L"choice")[1].first);
  const auto expect_second_on = [this] {
    EXPECT_EQ("1",
              GetEffectiveIndirectDictionary(document(), 4u)->GetNameFor("V"));
    EXPECT_EQ("1",
              GetEffectiveIndirectDictionary(document(), 6u)->GetNameFor("AS"));
  };
  expect_second_on();

  const uint32_t widget = CreateWidgetAnnot(page, 20, 100, 40, 120);
  ASSERT_TRUE(EPDFForm_AttachWidget(document(), 4u, widget, "2",
                                    GetFPDFWideString(L"pick-c").get(), 0));
  EXPECT_EQ((std::vector<std::wstring>{L"pick-a", L"1", L"pick-c"}),
            OwnValuesList(document(), 4u));
  EXPECT_EQ((ToggleWidgetList{{L"pick-a", "0"}, {L"1", "1"}, {L"pick-c", "2"}}),
            ToggleWidgets(document(), L"choice"));
  expect_second_on();

  ASSERT_TRUE(EPDFForm_DetachWidget(document(), 4u, widget));
  EXPECT_EQ((std::vector<std::wstring>{L"pick-a", L"1"}),
            OwnValuesList(document(), 4u));
  EXPECT_EQ((ToggleWidgetList{{L"pick-a", "0"}, {L"1", "1"}}),
            ToggleWidgets(document(), L"choice"));
  expect_second_on();
  UnloadPage(page);
}

// Without a list a widget's value is its on-state name: a value that differs
// can't be kept, and the call writes nothing. Only a toggle takes a value.
TEST_F(EPDFFormEmbedderTest, AFieldWithoutAListTakesNoOtherValue) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);
  const uint32_t radio = EPDFForm_CreateField(
      document(), 3 /* radio */, GetFPDFWideString(L"gender").get(), 0);
  ASSERT_GT(radio, 0u);
  const uint32_t widget = CreateWidgetAnnot(page, 20, 200, 40, 220);
  ASSERT_GT(widget, 0u);

  EXPECT_FALSE(EPDFForm_AttachWidget(document(), radio, widget, "male",
                                     GetFPDFWideString(L"female").get(), 0));
  RetainPtr<const CPDF_Dictionary> field_dict =
      GetEffectiveIndirectDictionary(document(), radio);
  ASSERT_TRUE(field_dict);
  EXPECT_FALSE(field_dict->KeyExist("Kids"));
  EXPECT_FALSE(GetEffectiveIndirectDictionary(document(), widget)
                   ->KeyExist(pdfium::form_fields::kParent));

  ASSERT_TRUE(EPDFForm_AttachWidget(document(), radio, widget, "male",
                                    GetFPDFWideString(L"male").get(), 0));
  field_dict = GetEffectiveIndirectDictionary(document(), radio);
  EXPECT_FALSE(field_dict->KeyExist("Opt"));
  EXPECT_EQ((ToggleWidgetList{{L"male", "male"}}),
            ToggleWidgets(document(), L"gender"));

  const uint32_t text = EPDFForm_CreateField(
      document(), 4 /* text */, GetFPDFWideString(L"name").get(), 0);
  const uint32_t box = CreateWidgetAnnot(page, 20, 100, 180, 140);
  EXPECT_FALSE(EPDFForm_AttachWidget(document(), text, box, nullptr,
                                     GetFPDFWideString(L"x").get(), 0));
  UnloadPage(page);
}

// A checkbox merged with its widget splits when a second widget joins it;
// the widget it was keeps the first entry of the list, and the new one
// shares its on-state name and its value.
TEST_F(EPDFFormEmbedderTest, AListedMergedCheckboxSplitsAndKeepsItsValue) {
  ASSERT_TRUE(OpenDocument("toggle_values_list.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);
  const std::wstring agree = L"Ja \x2713";
  ASSERT_EQ((ToggleWidgetList{{agree, "0"}}),
            ToggleWidgets(document(), L"agree"));

  const uint32_t widget = CreateWidgetAnnot(page, 60, 150, 80, 170);
  ASSERT_TRUE(EPDFForm_AttachWidget(document(), 11u, widget, "0",
                                    GetFPDFWideString(agree).get(), 0));
  RetainPtr<const CPDF_Dictionary> field =
      GetEffectiveIndirectDictionary(document(), 11u);
  ASSERT_TRUE(field);
  RetainPtr<const CPDF_Array> kids = field->GetArrayFor("Kids");
  ASSERT_TRUE(kids);
  EXPECT_EQ(2u, kids->size());
  EXPECT_EQ(widget, kids->GetObjectAt(1)->AsReference()->GetRefObjNum());
  EXPECT_EQ((ToggleWidgetList{{agree, "0"}, {agree, "0"}}),
            ToggleWidgets(document(), L"agree"));
  EXPECT_EQ((std::vector<std::wstring>{agree, agree}),
            OwnValuesList(document(), 11u));
  UnloadPage(page);
}

// A widget leaving a listed field takes its entry with it: the widgets after
// it keep their values.
TEST_F(EPDFFormEmbedderTest, ADetachedWidgetTakesItsListEntry) {
  ASSERT_TRUE(OpenDocument("toggle_values_list.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);
  const uint32_t widget = CreateWidgetAnnot(page, 20, 100, 40, 120);
  ASSERT_TRUE(EPDFForm_AttachWidget(document(), 4u, widget, "2",
                                    GetFPDFWideString(L"pick-c").get(), 0));

  ASSERT_TRUE(EPDFForm_DetachWidget(document(), 4u, 5u));
  EXPECT_EQ((std::vector<std::wstring>{L"pick-b", L"pick-c"}),
            OwnValuesList(document(), 4u));
  EXPECT_EQ((ToggleWidgetList{{L"pick-b", "1"}, {L"pick-c", "2"}}),
            ToggleWidgets(document(), L"choice"));

  // A list that is an object of its own stays as it is.
  ASSERT_TRUE(EPDFForm_DetachWidget(document(), 8u, 9u));
  EXPECT_EQ((std::vector<std::wstring>{L"same"}),
            OwnValuesList(document(), 8u));
  RetainPtr<const CPDF_Array> shared = ToArray(
      CPDFDocumentFromFPDFDocument(document())->GetOrParseIndirectObject(7u));
  ASSERT_TRUE(shared);
  EXPECT_EQ(2u, shared->size());
  UnloadPage(page);
}

// In the saved file, PDFium's own form filler switches a new button of a
// radio group in unison with the buttons of its value, as it reads the value
// from the list: a press on the new one turns all three on.
TEST_F(EPDFFormEmbedderTest, AFormFillerSwitchesANewListedButtonInUnison) {
  ASSERT_TRUE(OpenDocument("toggle_values_list.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);
  const uint32_t widget = CreateWidgetAnnot(page, 100, 200, 120, 220);
  ASSERT_TRUE(EPDFForm_AttachWidget(document(), 8u, widget, "0",
                                    GetFPDFWideString(L"same").get(), 0));
  UnloadPage(page);
  ASSERT_TRUE(FPDF_SaveAsCopy(document(), this, FPDF_NO_INCREMENTAL));
  const std::string bytes = GetString();

  ScopedFPDFDocument saved(
      FPDF_LoadMemDocument(bytes.data(), bytes.size(), nullptr));
  ASSERT_TRUE(saved);
  FPDF_FORMHANDLE form = SetupFormFillEnvironment(
      saved.get(), JavaScriptOption::kDisableJavaScript);
  ASSERT_TRUE(form);
  {
    ScopedFPDFPage saved_page(FPDF_LoadPage(saved.get(), 0));
    ASSERT_TRUE(saved_page);
    FORM_OnAfterLoadPage(saved_page.get(), form);
    FORM_OnMouseMove(form, saved_page.get(), 0, 110, 210);
    FORM_OnLButtonDown(form, saved_page.get(), 0, 110, 210);
    FORM_OnLButtonUp(form, saved_page.get(), 0, 110, 210);
    FORM_OnBeforeClosePage(saved_page.get(), form);
  }
  CPDF_Document* saved_doc = CPDFDocumentFromFPDFDocument(saved.get());
  for (uint32_t button : {9u, 10u, widget}) {
    SCOPED_TRACE(button);
    RetainPtr<const CPDF_Dictionary> dict =
        ToDictionary(saved_doc->GetOrParseIndirectObject(button));
    ASSERT_TRUE(dict);
    EXPECT_EQ("0", dict->GetNameFor("AS"));
  }
  FPDFDOC_ExitFormFillEnvironment(form);
}

TEST_F(EPDFFormEmbedderTest, AttachToSignatureFieldDrawsItsBox) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);

  const uint32_t field = EPDFForm_CreateField(
      document(), EPDF_FORMFIELD_FAMILY_SIGNATURE,
      GetFPDFWideString(L"approval").get(), 0);
  ASSERT_GT(field, 0u);
  const uint32_t widget = CreateWidgetAnnot(page, 20, 200, 180, 240);
  ASSERT_GT(widget, 0u);
  {
    ScopedFPDFAnnotation annot(EPDFPage_GetAnnotByObjectNumber(page, widget));
    ASSERT_TRUE(annot);
    ASSERT_TRUE(EPDFAnnot_SetMKColor(annot.get(), EPDF_MK_COLOR_BG, 255, 0, 0));
    ASSERT_TRUE(EPDFAnnot_SetMKColor(annot.get(), EPDF_MK_COLOR_BC, 0, 0, 255));
  }
  ASSERT_TRUE(
      EPDFForm_AttachWidget(document(), field, widget, nullptr, nullptr, 0));

  // The box: the background filled, the border stroked inside it.
  const std::wstring box = GetEffectiveWidgetAppearance(document(), widget);
  EXPECT_NE(std::wstring::npos, box.find(L"1 0 0 rg"));
  EXPECT_NE(std::wstring::npos, box.find(L"re f*"));
  EXPECT_NE(std::wstring::npos, box.find(L"0 0 1 RG"));
  EXPECT_NE(std::wstring::npos, box.find(L"re s"));
  UnloadPage(page);
}

TEST_F(EPDFFormEmbedderTest, SignatureFieldBoxRedrawsInItsNewStyle) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);

  const uint32_t field = EPDFForm_CreateField(
      document(), EPDF_FORMFIELD_FAMILY_SIGNATURE,
      GetFPDFWideString(L"approval").get(), 0);
  ASSERT_GT(field, 0u);
  const uint32_t widget = CreateWidgetAnnot(page, 20, 200, 180, 240);
  ASSERT_GT(widget, 0u);
  ASSERT_TRUE(
      EPDFForm_AttachWidget(document(), field, widget, nullptr, nullptr, 0));
  // No colours: an empty box.
  EXPECT_EQ(std::wstring::npos,
            GetEffectiveWidgetAppearance(document(), widget).find(L"rg"));

  ScopedFPDFAnnotation annot(EPDFPage_GetAnnotByObjectNumber(page, widget));
  ASSERT_TRUE(annot);
  ASSERT_TRUE(EPDFAnnot_SetMKColor(annot.get(), EPDF_MK_COLOR_BG, 0, 255, 0));
  ASSERT_TRUE(EPDFAnnot_GenerateFormFieldAP(annot.get()));
  EXPECT_NE(std::wstring::npos,
            GetEffectiveWidgetAppearance(document(), widget).find(L"0 1 0 rg"));
  UnloadPage(page);
}

TEST_F(EPDFFormEmbedderTest, WidgetInNoFieldDrawsItsBox) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);

  const uint32_t widget = CreateWidgetAnnot(page, 20, 200, 180, 240);
  ASSERT_GT(widget, 0u);
  ScopedFPDFAnnotation annot(EPDFPage_GetAnnotByObjectNumber(page, widget));
  ASSERT_TRUE(annot);
  ASSERT_TRUE(EPDFAnnot_SetMKColor(annot.get(), EPDF_MK_COLOR_BG, 0, 0, 255));
  ASSERT_TRUE(EPDFAnnot_GenerateFormFieldAP(annot.get()));
  EXPECT_NE(std::wstring::npos,
            GetEffectiveWidgetAppearance(document(), widget).find(L"0 0 1 rg"));
  UnloadPage(page);
}

// Every appearance a form drawer writes holds /Resources, an empty one when
// the drawing names nothing: Acrobat fails to check a signature whose field
// shows a box without it ("Expected a dict object"). The box-like kinds draw
// no text, so nothing else gives them a /Resources.
TEST_F(EPDFFormEmbedderTest, EveryDrawnFieldAppearanceHoldsResources) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);

  struct Case {
    const wchar_t* name;
    int family;
    const char* on_state;
  };
  const Case cases[] = {
      {L"signature", EPDF_FORMFIELD_FAMILY_SIGNATURE, nullptr},
      {L"checkbox", EPDF_FORMFIELD_FAMILY_CHECKBOX, "Yes"},
      {L"radio", EPDF_FORMFIELD_FAMILY_RADIO, "one"},
      {L"button", EPDF_FORMFIELD_FAMILY_PUSHBUTTON, nullptr},
  };
  std::vector<uint32_t> widgets;
  float bottom = 20;
  for (const Case& c : cases) {
    SCOPED_TRACE(testing::Message() << c.name);
    const uint32_t field = EPDFForm_CreateField(
        document(), c.family, GetFPDFWideString(c.name).get(), 0);
    ASSERT_GT(field, 0u);
    const uint32_t widget =
        CreateWidgetAnnot(page, 20, bottom, 180, bottom + 40);
    ASSERT_GT(widget, 0u);
    ASSERT_TRUE(EPDFForm_AttachWidget(document(), field, widget, c.on_state,
                                      nullptr, 0));
    widgets.push_back(widget);
    bottom += 50;
  }
  // A signature field's box drawn again (a placed mark cleared), and a widget
  // in no field, which shows the same box.
  const uint32_t loose = CreateWidgetAnnot(page, 200, 20, 360, 60);
  ASSERT_GT(loose, 0u);
  for (uint32_t widget : {widgets[0], loose}) {
    ScopedFPDFAnnotation annot(EPDFPage_GetAnnotByObjectNumber(page, widget));
    ASSERT_TRUE(annot);
    ASSERT_TRUE(EPDFAnnot_GenerateFormFieldAP(annot.get()));
  }
  widgets.push_back(loose);
  UnloadPage(page);

  CPDF_Document* doc = CPDFDocumentFromFPDFDocument(document());
  for (uint32_t widget : widgets) {
    SCOPED_TRACE(widget);
    RetainPtr<const CPDF_Dictionary> dict =
        ToDictionary(doc->GetOrParseIndirectObject(widget));
    ASSERT_TRUE(dict);
    RetainPtr<const CPDF_Dictionary> ap = dict->GetDictFor("AP");
    ASSERT_TRUE(ap);
    // /N is one stream, or a dictionary of states.
    std::vector<RetainPtr<const CPDF_Stream>> streams;
    if (RetainPtr<const CPDF_Stream> normal = ap->GetStreamFor("N")) {
      streams.push_back(std::move(normal));
    } else if (RetainPtr<const CPDF_Dictionary> states = ap->GetDictFor("N")) {
      CPDF_DictionaryLocker locker(states);
      for (const auto& it : locker) {
        RetainPtr<const CPDF_Stream> state = ToStream(it.second->GetDirect());
        ASSERT_TRUE(state) << it.first;
        streams.push_back(std::move(state));
      }
    }
    ASSERT_FALSE(streams.empty());
    for (const auto& stream : streams) {
      EXPECT_TRUE(stream->GetDict()->GetDictFor("Resources"));
    }
  }
}

TEST_F(EPDFFormEmbedderTest, GenerateFormFieldAPRefusesAnotherSubtype) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);

  ScopedFPDFAnnotation square(EPDFPage_CreateAnnot(page, FPDF_ANNOT_SQUARE));
  ASSERT_TRUE(square);
  EXPECT_FALSE(EPDFAnnot_GenerateFormFieldAP(square.get()));
  EXPECT_FALSE(EPDFAnnot_HasAppearanceStream(square.get(),
                                             FPDF_ANNOT_APPEARANCEMODE_NORMAL));
  UnloadPage(page);
}

TEST_F(EPDFFormEmbedderTest, AttachToLegacyMergedFieldKeepsFieldId) {
  ASSERT_TRUE(OpenDocument("toggle_fields.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);
  const int annots_before = FPDFPage_GetAnnotCount(page);

  // maxlen_text (object 4) is a merged field/widget.
  const uint32_t widget = CreateWidgetAnnot(page, 20, 20, 280, 36);
  ASSERT_GT(widget, 0u);
  ASSERT_TRUE(
      EPDFForm_AttachWidget(document(), 4u, widget, nullptr, nullptr, 0));

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  const int index = EPDFForm_GetFieldIndexByObjNum(model, 4u);
  ASSERT_GE(index, 0);  // the FIELD object number never changes
  ASSERT_EQ(2, EPDFForm_CountFieldWidgets(model, index));
  // The split widget is a NEW object; neither widget is the field dict.
  EXPECT_NE(4u, EPDFForm_GetFieldWidgetObjNum(model, index, 0));
  EXPECT_EQ(widget, EPDFForm_GetFieldWidgetObjNum(model, index, 1));
  EPDFForm_CloseModel(model);

  // /Annots: merged entry swapped for the split widget, new widget appended.
  EXPECT_EQ(annots_before + 1, FPDFPage_GetAnnotCount(page));

  // Both widgets still fill together.
  ASSERT_TRUE(SetOneValue(document(), 4u, L"ab"));
  unsigned long changed = 0;
  ASSERT_TRUE(
      EPDFForm_RedrawFieldWidgets(document(), 4u, nullptr, 0, &changed));
  EXPECT_EQ(2ul, changed);
  UnloadPage(page);
}

TEST_F(EPDFFormEmbedderTest, DetachWidgetKeepsFieldVisible) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);

  const uint32_t field =
      EPDFForm_CreateField(document(), 4, GetFPDFWideString(L"note").get(), 0);
  const uint32_t widget = CreateWidgetAnnot(page, 20, 200, 200, 220);
  ASSERT_TRUE(
      EPDFForm_AttachWidget(document(), field, widget, nullptr, nullptr, 0));
  ASSERT_TRUE(EPDFForm_DetachWidget(document(), field, widget));
  // Detaching twice fails (no longer attached).
  EXPECT_FALSE(EPDFForm_DetachWidget(document(), field, widget));

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  const int index = EPDFForm_GetFieldIndexByObjNum(model, field);
  ASSERT_GE(index, 0);  // the field survives, unplaced
  EXPECT_EQ(0, EPDFForm_CountFieldWidgets(model, index));
  // The widget is inert again: no field claims it.
  EXPECT_EQ(-1, EPDFForm_GetFieldIndexForWidget(model, widget));
  EPDFForm_CloseModel(model);
  UnloadPage(page);
}

TEST_F(EPDFFormEmbedderTest, DeleteFieldDetachesAndPrunesAncestors) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);

  const uint32_t field = EPDFForm_CreateField(
      document(), 4, GetFPDFWideString(L"billing.name").get(), 0);
  const uint32_t widget = CreateWidgetAnnot(page, 20, 200, 200, 220);
  ASSERT_TRUE(
      EPDFForm_AttachWidget(document(), field, widget, nullptr, nullptr, 0));

  uint32_t detached[4] = {};
  unsigned long detached_count = 0;
  ASSERT_TRUE(
      EPDFForm_DeleteField(document(), field, detached, 4, &detached_count));
  EXPECT_EQ(1ul, detached_count);
  EXPECT_EQ(widget, detached[0]);

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  // The empty "billing" ancestor was pruned along with the field.
  EXPECT_EQ(0, EPDFForm_CountFields(model));
  EPDFForm_CloseModel(model);
  UnloadPage(page);
}

TEST_F(EPDFFormEmbedderTest, FieldSettersValidateAndApply) {
  ASSERT_TRUE(OpenDocument("toggle_fields.pdf"));

  // Rename: the /T segment only; sibling collisions fail.
  ASSERT_TRUE(EPDFForm_SetFieldName(document(), 17u,
                                    GetFPDFWideString(L"fullName").get()));
  EXPECT_FALSE(EPDFForm_SetFieldName(document(), 4u,
                                     GetFPDFWideString(L"unison_radio").get()));
  EXPECT_FALSE(
      EPDFForm_SetFieldName(document(), 4u, GetFPDFWideString(L"a.b").get()));

  // Flags: masked update works; family-defining bits are immutable.
  ASSERT_TRUE(EPDFForm_SetFieldFlags(document(), 4u, 1u << 1, 0));  // +Required
  EXPECT_FALSE(EPDFForm_SetFieldFlags(document(), 4u, 1u << 15, 0));

  // MaxLen: cannot cut below the current value ("abc").
  EXPECT_FALSE(EPDFForm_SetFieldMaxLen(document(), 4u, 2));
  ASSERT_TRUE(EPDFForm_SetFieldMaxLen(document(), 4u, 10));

  ASSERT_TRUE(SetOneDefault(document(), 4u, L"dflt"));
  ASSERT_TRUE(EPDFForm_SetFieldAlternateName(
      document(), 4u, GetFPDFWideString(L"Your name").get()));
  ASSERT_TRUE(EPDFForm_SetFieldMappingName(document(), 4u,
                                           GetFPDFWideString(L"name_x").get()));

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  int index = EPDFForm_GetFieldIndexByObjNum(model, 17u);
  EXPECT_EQ(L"billing.fullName",
            GetWideString(EPDFForm_GetFieldName, model, index));
  index = EPDFForm_GetFieldIndexByObjNum(model, 4u);
  EXPECT_TRUE(EPDFForm_GetFieldFlags(model, index) & (1u << 1));
  EXPECT_EQ(10, EPDFForm_GetFieldMaxLen(model, index));
  EXPECT_EQ(L"dflt", GetDefaultFieldValue(model, index));
  EXPECT_EQ(L"Your name",
            GetWideString(EPDFForm_GetFieldAlternateName, model, index));
  EXPECT_EQ(L"name_x",
            GetWideString(EPDFForm_GetFieldMappingName, model, index));
  EPDFForm_CloseModel(model);
}

TEST_F(EPDFFormEmbedderTest, EmptySettersShadowInheritedProperties) {
  ASSERT_TRUE(OpenDocument("toggle_fields.pdf"));
  RetainPtr<CPDF_Dictionary> parent =
      GetMutableIndirectDictionary(document(), 16u);
  ASSERT_TRUE(parent);
  parent->SetNewFor<CPDF_Number>("MaxLen", 8);
  parent->SetNewFor<CPDF_String>(pdfium::form_fields::kTU, L"Parent tooltip");
  parent->SetNewFor<CPDF_String>(pdfium::form_fields::kTM, L"parent_mapping");
  parent->SetNewFor<CPDF_String>(pdfium::form_fields::kV, L"Parent value");

  // Object 17 inherits /FT and these properties from object 16. Clearing the
  // effective child properties must not mutate the shared parent.
  ASSERT_TRUE(EPDFForm_SetFieldMaxLen(document(), 17u, 0));
  ASSERT_TRUE(EPDFForm_SetFieldAlternateName(document(), 17u,
                                             GetFPDFWideString(L"").get()));
  ASSERT_TRUE(EPDFForm_SetFieldMappingName(document(), 17u,
                                           GetFPDFWideString(L"").get()));
  ASSERT_TRUE(EPDFForm_SetFieldValue(document(), 17u, EPDF_FORM_VALUE_NONE,
                                     nullptr, 0));

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  const int field = EPDFForm_GetFieldIndexByObjNum(model, 17u);
  ASSERT_GE(field, 0);
  EXPECT_EQ(0, EPDFForm_GetFieldMaxLen(model, field));
  EXPECT_EQ(L"", GetWideString(EPDFForm_GetFieldAlternateName, model, field));
  EXPECT_EQ(L"", GetWideString(EPDFForm_GetFieldMappingName, model, field));
  EXPECT_EQ(EPDF_FORM_VALUE_SCALAR, EPDFForm_GetFieldValueKind(model, field));
  EXPECT_EQ(L"", GetCurrentFieldValue(model, field));
  EPDFForm_CloseModel(model);

  EXPECT_EQ(8, parent->GetIntegerFor("MaxLen"));
  EXPECT_EQ(L"Parent tooltip",
            parent->GetUnicodeTextFor(pdfium::form_fields::kTU));
  EXPECT_EQ(L"parent_mapping",
            parent->GetUnicodeTextFor(pdfium::form_fields::kTM));
  EXPECT_EQ(L"Parent value",
            parent->GetUnicodeTextFor(pdfium::form_fields::kV));
  RetainPtr<const CPDF_Dictionary> child =
      GetEffectiveIndirectDictionary(document(), 17u);
  ASSERT_TRUE(child);
  EXPECT_EQ(0, child->GetIntegerFor("MaxLen"));
  EXPECT_TRUE(child->KeyExist(pdfium::form_fields::kTU));
  EXPECT_TRUE(child->KeyExist(pdfium::form_fields::kTM));
  EXPECT_TRUE(child->KeyExist(pdfium::form_fields::kV));
}

// New options leave the selection and the default as they were: the caller
// writes what goes with them.
TEST_F(EPDFFormEmbedderTest, SetFieldOptionsWritesOnlyTheOptions) {
  ASSERT_TRUE(OpenDocument("listbox_form.pdf"));

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  int index = FieldIndexByName(model, L"Listbox_MultiSelectMultipleValues");
  ASSERT_GE(index, 0);
  const uint32_t field = EPDFForm_GetFieldObjNum(model, index);
  ASSERT_EQ(2, EPDFForm_CountFieldValues(model, index));
  EPDFForm_CloseModel(model);

  ScopedFPDFWideString alpha = GetFPDFWideString(L"Alpha");
  ScopedFPDFWideString gamma = GetFPDFWideString(L"Gamma");
  ScopedFPDFWideString zeta = GetFPDFWideString(L"Zeta");
  FPDF_WIDESTRING labels[] = {alpha.get(), gamma.get(), zeta.get()};
  ASSERT_TRUE(EPDFForm_SetFieldOptions(document(), field, labels, labels, 3));

  model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  index = EPDFForm_GetFieldIndexByObjNum(model, field);
  ASSERT_EQ(3, EPDFForm_CountFieldOptions(model, index));
  EXPECT_EQ(L"Zeta",
            GetFieldValue(EPDFForm_GetFieldOptionValue, model, index, 2));
  // /V still holds [Epsilon, Gamma].
  EXPECT_EQ(EPDF_FORM_VALUE_ARRAY, EPDFForm_GetFieldValueKind(model, index));
  ASSERT_EQ(2, EPDFForm_CountFieldValues(model, index));
  EPDFForm_CloseModel(model);
}

TEST_F(EPDFFormEmbedderTest, FieldFlagsRejectInvalidChoiceShapeTransitions) {
  ASSERT_TRUE(OpenDocument("listbox_form.pdf"));

  // Object 12 has array /V and MultiSelect. Clearing MultiSelect would make
  // the existing /V invalid, so the transaction is rejected unchanged.
  EXPECT_FALSE(EPDFForm_SetFieldFlags(document(), 12u, 0,
                                      pdfium::form_flags::kChoiceMultiSelect));
  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  int field = EPDFForm_GetFieldIndexByObjNum(model, 12u);
  ASSERT_GE(field, 0);
  EXPECT_TRUE(EPDFForm_GetFieldFlags(model, field) &
              pdfium::form_flags::kChoiceMultiSelect);
  EXPECT_EQ(EPDF_FORM_VALUE_ARRAY, EPDFForm_GetFieldValueKind(model, field));
  EPDFForm_CloseModel(model);

  // Edit is a combo-only flag; setting it on a list box is invalid.
  EXPECT_FALSE(EPDFForm_SetFieldFlags(document(), 8u,
                                      pdfium::form_flags::kChoiceEdit, 0));
}

// Authoring on a layer produces a minimal, durable delta.
TEST_F(EPDFFormEmbedderTest, AuthoringOnLayerIsDurable) {
  LayerDoc doc;
  ASSERT_TRUE(OpenLayer("hello_world.pdf", &doc));

  const uint32_t field = EPDFForm_CreateField(
      doc.layer, 4, GetFPDFWideString(L"layer_field").get(), 0);
  ASSERT_GT(field, 0u);
  FPDF_PAGE page = FPDF_LoadPage(doc.layer, 0);
  ASSERT_TRUE(page);
  const uint32_t widget = CreateWidgetAnnot(page, 20, 200, 200, 220);
  ASSERT_GT(widget, 0u);
  ASSERT_TRUE(
      EPDFForm_AttachWidget(doc.layer, field, widget, nullptr, nullptr, 0));
  FPDF_ClosePage(page);

  // Duplicate create fails without growing the delta.
  const unsigned long promoted = EPDFLayer_GetPromotedObjectCount(doc.layer);
  EXPECT_EQ(0u, EPDFForm_CreateField(
                    doc.layer, 4, GetFPDFWideString(L"layer_field").get(), 0));
  EXPECT_EQ(promoted, EPDFLayer_GetPromotedObjectCount(doc.layer));

  ClearString();
  EPDFLayerSaveStatus save_status;
  ASSERT_TRUE(EPDFLayer_SaveDelta(doc.layer, this, &save_status));
  const std::string delta = GetString();
  ASSERT_FALSE(delta.empty());

  TestLoader loader(pdfium::as_bytes(pdfium::span(delta.data(), delta.size())));
  FPDF_FILEACCESS file_access = {};
  file_access.m_FileLen = static_cast<unsigned long>(delta.size());
  file_access.m_GetBlock = TestLoader::GetBlock;
  file_access.m_Param = &loader;
  EPDFLayerOpenStatus status;
  FPDF_DOCUMENT second =
      EPDFLayer_OpenLayer(doc.base, &file_access, nullptr, &status);
  ASSERT_TRUE(second);

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(second);
  ASSERT_TRUE(model);
  const int index = EPDFForm_GetFieldIndexByObjNum(model, field);
  ASSERT_GE(index, 0);
  EXPECT_EQ(L"layer_field", GetWideString(EPDFForm_GetFieldName, model, index));
  EXPECT_EQ(1, EPDFForm_CountFieldWidgets(model, index));
  EPDFForm_CloseModel(model);
  FPDF_CloseDocument(second);
}

// A field's own /EMBD_Metadata, read and written the way an annotation's is.
// In toggle_fields.pdf, object 4 is a text field merged with its widget, and
// object 5 is a radio group whose field dictionary sits above its widgets
// (objects 6 and 7), so no annotation handle reaches it.
TEST_F(EPDFFormEmbedderTest, FieldEmbedMetadataReadsAndWrites) {
  ASSERT_TRUE(OpenDocument("toggle_fields.pdf"));

  auto read_string = [](EPDF_FORM_MODEL model, int index, const char* key) {
    unsigned long length_bytes =
        EPDFForm_GetFieldEmbedMetadataString(model, index, key, nullptr, 0);
    std::vector<FPDF_WCHAR> buffer = GetFPDFWideStringBuffer(length_bytes);
    EXPECT_EQ(length_bytes,
              EPDFForm_GetFieldEmbedMetadataString(
                  model, index, key, buffer.data(), length_bytes));
    return GetPlatformWString(buffer.data());
  };

  for (uint32_t field : {4u, 5u}) {
    SCOPED_TRACE(field);
    EXPECT_TRUE(EPDFForm_SetFieldEmbedMetadataString(
        document(), field, "GroupID", GetFPDFWideString(L"buyer").get()));
    EXPECT_TRUE(EPDFForm_SetFieldEmbedMetadataNumber(document(), field,
                                                     "Weight", 2.5f));
    EXPECT_TRUE(EPDFForm_SetFieldEmbedMetadataBoolean(document(), field,
                                                      "Locked", true));
    EXPECT_TRUE(EPDFForm_SetFieldEmbedMetadataJSON(
        document(), field, GetFPDFWideString(L"{\"a\":1}").get()));

    EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
    ASSERT_TRUE(model);
    const int index = EPDFForm_GetFieldIndexByObjNum(model, field);
    ASSERT_GE(index, 0);
    EXPECT_TRUE(EPDFForm_HasFieldEmbedMetadata(model, index));
    EXPECT_EQ(L"buyer", read_string(model, index, "GroupID"));
    float number = 0;
    EXPECT_TRUE(
        EPDFForm_GetFieldEmbedMetadataNumber(model, index, "Weight", &number));
    EXPECT_FLOAT_EQ(2.5f, number);
    FPDF_BOOL boolean = false;
    EXPECT_TRUE(EPDFForm_GetFieldEmbedMetadataBoolean(model, index, "Locked",
                                                      &boolean));
    EXPECT_TRUE(boolean);
    EXPECT_EQ(L"{\"a\":1}",
              GetWideString(EPDFForm_GetFieldEmbedMetadataJSON, model, index));

    // A typed read succeeds only for its type, and a missing key reads as
    // nothing.
    EXPECT_FALSE(
        EPDFForm_GetFieldEmbedMetadataNumber(model, index, "GroupID", &number));
    EXPECT_FALSE(EPDFForm_GetFieldEmbedMetadataBoolean(model, index, "Weight",
                                                       &boolean));
    EXPECT_FALSE(
        EPDFForm_GetFieldEmbedMetadataNumber(model, index, "Missing", &number));
    EXPECT_EQ(L"", read_string(model, index, "Missing"));
    EPDFForm_CloseModel(model);
  }

  // The radio group's widgets carry nothing: the metadata is the field's.
  for (uint32_t widget : {6u, 7u}) {
    EXPECT_FALSE(GetEffectiveIndirectDictionary(document(), widget)
                     ->KeyExist("EMBD_Metadata"));
  }

  // The merged field shares its dictionary with its widget, so the
  // annotation API reads the same metadata.
  ScopedPage page = LoadScopedPage(0);
  ASSERT_TRUE(page);
  ScopedFPDFAnnotation widget(FPDFPage_GetAnnot(page.get(), 0));
  ASSERT_TRUE(widget);
  unsigned long length_bytes =
      EPDFAnnot_GetEmbedMetadataString(widget.get(), "GroupID", nullptr, 0);
  std::vector<FPDF_WCHAR> buffer = GetFPDFWideStringBuffer(length_bytes);
  EPDFAnnot_GetEmbedMetadataString(widget.get(), "GroupID", buffer.data(),
                                   length_bytes);
  EXPECT_EQ(L"buyer", GetPlatformWString(buffer.data()));
}

// The model is a snapshot, like every other field fact it reports.
TEST_F(EPDFFormEmbedderTest, FieldEmbedMetadataIsSnapshotted) {
  ASSERT_TRUE(OpenDocument("toggle_fields.pdf"));
  ASSERT_TRUE(EPDFForm_SetFieldEmbedMetadataString(
      document(), 4u, "GroupID", GetFPDFWideString(L"buyer").get()));
  EPDF_FORM_MODEL before = EPDFForm_LoadModel(document());
  ASSERT_TRUE(before);
  ASSERT_TRUE(EPDFForm_SetFieldEmbedMetadataString(
      document(), 4u, "GroupID", GetFPDFWideString(L"seller").get()));

  const int index = EPDFForm_GetFieldIndexByObjNum(before, 4u);
  std::vector<FPDF_WCHAR> buffer = GetFPDFWideStringBuffer(64);
  EPDFForm_GetFieldEmbedMetadataString(before, index, "GroupID", buffer.data(),
                                       64);
  EXPECT_EQ(L"buyer", GetPlatformWString(buffer.data()));
  EPDFForm_CloseModel(before);
}

// A write goes on the field dictionary it names, never on a parent field the
// field inherits from (object 17 inherits /FT from object 16).
TEST_F(EPDFFormEmbedderTest, FieldEmbedMetadataWritesTheFieldNotItsParent) {
  ASSERT_TRUE(OpenDocument("toggle_fields.pdf"));
  ASSERT_TRUE(EPDFForm_SetFieldEmbedMetadataString(
      document(), 17u, "GroupID", GetFPDFWideString(L"buyer").get()));
  EXPECT_TRUE(GetEffectiveIndirectDictionary(document(), 17u)
                  ->KeyExist("EMBD_Metadata"));
  EXPECT_FALSE(GetEffectiveIndirectDictionary(document(), 16u)
                   ->KeyExist("EMBD_Metadata"));

  // Something that isn't a field, a missing object, or no key: refused.
  const ScopedFPDFWideString value = GetFPDFWideString(L"buyer");
  EXPECT_FALSE(EPDFForm_SetFieldEmbedMetadataString(document(), 3u, "GroupID",
                                                    value.get()));
  EXPECT_FALSE(EPDFForm_SetFieldEmbedMetadataString(document(), 0u, "GroupID",
                                                    value.get()));
  EXPECT_FALSE(EPDFForm_SetFieldEmbedMetadataString(document(), 4000u,
                                                    "GroupID", value.get()));
  EXPECT_FALSE(EPDFForm_SetFieldEmbedMetadataString(document(), 4u, nullptr,
                                                    value.get()));
  EXPECT_FALSE(EPDFForm_ClearFieldEmbedMetadata(document(), 3u));
}

// Removing the last key removes /EMBD_Metadata, and clearing what isn't there
// creates nothing.
TEST_F(EPDFFormEmbedderTest, ClearingFieldEmbedMetadata) {
  ASSERT_TRUE(OpenDocument("toggle_fields.pdf"));
  auto has_metadata = [&](uint32_t field) {
    return GetEffectiveIndirectDictionary(document(), field)
        ->KeyExist("EMBD_Metadata");
  };

  EXPECT_TRUE(EPDFForm_ClearFieldEmbedMetadataKey(document(), 5u, "GroupID"));
  EXPECT_TRUE(EPDFForm_ClearFieldEmbedMetadata(document(), 5u));
  EXPECT_FALSE(has_metadata(5u));

  ASSERT_TRUE(EPDFForm_SetFieldEmbedMetadataString(
      document(), 5u, "GroupID", GetFPDFWideString(L"buyer").get()));
  ASSERT_TRUE(
      EPDFForm_SetFieldEmbedMetadataBoolean(document(), 5u, "Locked", false));
  EXPECT_TRUE(EPDFForm_ClearFieldEmbedMetadataKey(document(), 5u, "GroupID"));
  EXPECT_TRUE(has_metadata(5u));
  EXPECT_TRUE(EPDFForm_ClearFieldEmbedMetadataKey(document(), 5u, "Locked"));
  EXPECT_FALSE(has_metadata(5u));

  ASSERT_TRUE(EPDFForm_SetFieldEmbedMetadataString(
      document(), 5u, "GroupID", GetFPDFWideString(L"buyer").get()));
  EXPECT_TRUE(EPDFForm_ClearFieldEmbedMetadata(document(), 5u));
  EXPECT_FALSE(has_metadata(5u));
}

// Clearing a document's metadata reaches its fields too, including one no
// annotation handle reaches (the radio group's field) and a parent field.
TEST_F(EPDFFormEmbedderTest, DocumentClearReachesFields) {
  ASSERT_TRUE(OpenDocument("toggle_fields.pdf"));
  for (uint32_t field : {4u, 5u, 16u, 17u}) {
    ASSERT_TRUE(EPDFForm_SetFieldEmbedMetadataString(
        document(), field, "GroupID", GetFPDFWideString(L"buyer").get()));
  }

  ASSERT_TRUE(EPDFDocument_ClearEmbedMetadata(document()));
  for (uint32_t field : {4u, 5u, 16u, 17u}) {
    SCOPED_TRACE(field);
    EXPECT_FALSE(GetEffectiveIndirectDictionary(document(), field)
                     ->KeyExist("EMBD_Metadata"));
  }
}

namespace {

// The script of |model|'s first action, or "-" for no model (no action for
// that event). Closes |model|.
std::wstring TakeScript(EPDF_ACTION_MODEL model) {
  if (!model) {
    return L"-";
  }
  const EPDF_ACTION_NODE_ID root = EPDFAction_GetRootNode(model);
  const unsigned long length =
      EPDFAction_GetNodeJavaScript(model, root, nullptr, 0);
  std::wstring script;
  if (length > 0) {
    std::vector<FPDF_WCHAR> buffer = GetFPDFWideStringBuffer(length);
    EPDFAction_GetNodeJavaScript(model, root, buffer.data(), length);
    script = GetPlatformWString(buffer.data());
  }
  EPDFAction_CloseModel(model);
  return script;
}

// The script of field |field_objnum|'s |event| (EPDF_FORM_ACTION_*), as the
// form model reads it.
std::wstring FieldScript(FPDF_DOCUMENT document,
                         uint32_t field_objnum,
                         int event) {
  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document);
  const int index = EPDFForm_GetFieldIndexByObjNum(model, field_objnum);
  std::wstring script =
      index >= 0 ? TakeScript(EPDFForm_GetFieldActionModel(model, index, event))
                 : L"no field";
  EPDFForm_CloseModel(model);
  return script;
}

// The script of annotation |index| on |page| for |event| (EPDF_ANNOT_ACTION_*).
std::wstring WidgetScript(FPDF_PAGE page, int index, int event) {
  ScopedFPDFAnnotation annot(FPDFPage_GetAnnot(page, index));
  return TakeScript(EPDFAnnot_GetActionModel(annot.get(), event));
}

FPDF_ACTION Script(FPDF_DOCUMENT document, const wchar_t* source) {
  return EPDFAction_CreateJavaScript(document, GetFPDFWideString(source).get());
}

// The fields of /AcroForm /CO, by object number, as the form model reads it.
std::vector<uint32_t> CalculationOrder(FPDF_DOCUMENT document) {
  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document);
  std::vector<uint32_t> order;
  for (int i = 0; i < EPDFForm_CountCalculationOrder(model); ++i) {
    order.push_back(EPDFForm_GetFieldObjNum(
        model, EPDFForm_GetCalculationOrderFieldIndex(model, i)));
  }
  EPDFForm_CloseModel(model);
  return order;
}

}  // namespace

// In merged_field_actions.pdf, "amount" (4) is a text field merged with its
// widget, with a format script (the field's), a focus script and a click
// action (the widget's). "group.child" (6) is merged too, with no /AA of its
// own: it inherits a keystroke and a calculate script from "group" (5).

TEST_F(EPDFFormEmbedderTest, EventActionsSetReplaceAndRemove) {
  ASSERT_TRUE(OpenDocument("merged_field_actions.pdf"));
  FPDF_DOCUMENT doc = document();
  FPDF_ACTION blurred = Script(doc, L"blurred = 1;");
  FPDF_ACTION typed = Script(doc, L"typed = 1;");
  ASSERT_TRUE(blurred && typed);
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);

  // A widget event and a field event on the one merged dictionary: each
  // leaves the other plane's entries alone.
  {
    ScopedFPDFAnnotation amount(FPDFPage_GetAnnot(page, 0));
    ASSERT_TRUE(EPDFAnnot_SetEventAction(amount.get(), EPDF_ANNOT_ACTION_BLUR,
                                         blurred));
  }
  ASSERT_TRUE(
      EPDFForm_SetFieldEventAction(doc, 4u, EPDF_FORM_ACTION_KEYSTROKE, typed));
  EXPECT_EQ(L"blurred = 1;", WidgetScript(page, 0, EPDF_ANNOT_ACTION_BLUR));
  EXPECT_EQ(L"focused = 1;", WidgetScript(page, 0, EPDF_ANNOT_ACTION_FOCUS));
  EXPECT_EQ(L"clicked = 1;", WidgetScript(page, 0, EPDF_ANNOT_ACTION_ACTIVATE));
  EXPECT_EQ(L"typed = 1;", FieldScript(doc, 4u, EPDF_FORM_ACTION_KEYSTROKE));
  EXPECT_EQ(L"formatted = 1;", FieldScript(doc, 4u, EPDF_FORM_ACTION_FORMAT));

  // Replaced, then removed; removing what isn't there changes nothing.
  ASSERT_TRUE(
      EPDFForm_SetFieldEventAction(doc, 4u, EPDF_FORM_ACTION_FORMAT, typed));
  EXPECT_EQ(L"typed = 1;", FieldScript(doc, 4u, EPDF_FORM_ACTION_FORMAT));
  ASSERT_TRUE(
      EPDFForm_SetFieldEventAction(doc, 4u, EPDF_FORM_ACTION_FORMAT, nullptr));
  EXPECT_EQ(L"-", FieldScript(doc, 4u, EPDF_FORM_ACTION_FORMAT));
  {
    ScopedFPDFAnnotation amount(FPDFPage_GetAnnot(page, 0));
    ASSERT_TRUE(EPDFAnnot_SetEventAction(amount.get(),
                                         EPDF_ANNOT_ACTION_ACTIVATE, nullptr));
    ASSERT_TRUE(EPDFAnnot_SetEventAction(amount.get(),
                                         EPDF_ANNOT_ACTION_ACTIVATE, nullptr));
  }
  EXPECT_EQ(L"-", WidgetScript(page, 0, EPDF_ANNOT_ACTION_ACTIVATE));
  EXPECT_FALSE(GetEffectiveIndirectDictionary(doc, 4u)->KeyExist("A"));

  // The inherited events keep applying through the field's first entries
  // of its own, and an /AA left empty keeps hiding the parent's.
  {
    ScopedFPDFAnnotation child(FPDFPage_GetAnnot(page, 1));
    ASSERT_TRUE(EPDFAnnot_SetEventAction(child.get(), EPDF_ANNOT_ACTION_FOCUS,
                                         blurred));
  }
  EXPECT_EQ(L"keyed = 1;", FieldScript(doc, 6u, EPDF_FORM_ACTION_KEYSTROKE));
  EXPECT_EQ(L"calculated = 1;",
            FieldScript(doc, 6u, EPDF_FORM_ACTION_CALCULATE));
  ASSERT_TRUE(EPDFForm_SetFieldEventAction(doc, 6u, EPDF_FORM_ACTION_CALCULATE,
                                           nullptr));
  EXPECT_EQ(L"keyed = 1;", FieldScript(doc, 6u, EPDF_FORM_ACTION_KEYSTROKE));
  EXPECT_EQ(L"-", FieldScript(doc, 6u, EPDF_FORM_ACTION_CALCULATE));
  ASSERT_TRUE(EPDFForm_SetFieldEventAction(doc, 6u, EPDF_FORM_ACTION_KEYSTROKE,
                                           nullptr));
  {
    ScopedFPDFAnnotation child(FPDFPage_GetAnnot(page, 1));
    ASSERT_TRUE(EPDFAnnot_SetEventAction(child.get(), EPDF_ANNOT_ACTION_FOCUS,
                                         nullptr));
  }
  EXPECT_EQ(L"-", FieldScript(doc, 6u, EPDF_FORM_ACTION_KEYSTROKE));
  EXPECT_EQ(0u,
            GetEffectiveIndirectDictionary(doc, 6u)->GetDictFor("AA")->size());
  // The parent's own are untouched.
  EXPECT_TRUE(
      GetEffectiveIndirectDictionary(doc, 5u)->GetDictFor("AA")->KeyExist("C"));

  // Refused: an event out of range, a direct action, a number that is no
  // field, another annotation subtype.
  {
    ScopedFPDFAnnotation amount(FPDFPage_GetAnnot(page, 0));
    EXPECT_FALSE(EPDFAnnot_SetEventAction(amount.get(), 11, typed));
    auto direct = pdfium::MakeRetain<CPDF_Dictionary>();
    direct->SetNewFor<CPDF_Name>("S", "JavaScript");
    EXPECT_FALSE(
        EPDFAnnot_SetEventAction(amount.get(), EPDF_ANNOT_ACTION_FOCUS,
                                 FPDFActionFromCPDFDictionary(direct.Get())));
  }
  EXPECT_FALSE(
      EPDFForm_SetFieldEventAction(doc, 3u, EPDF_FORM_ACTION_FORMAT, typed));
  EXPECT_FALSE(EPDFForm_SetFieldEventAction(doc, 4u, 4, typed));
  {
    ScopedFPDFAnnotation square(EPDFPage_CreateAnnot(page, FPDF_ANNOT_SQUARE));
    ASSERT_TRUE(square);
    EXPECT_FALSE(EPDFAnnot_SetEventAction(square.get(),
                                          EPDF_ANNOT_ACTION_ACTIVATE, typed));
  }
  UnloadPage(page);
}

// Inside a layer transaction: the writes read back through the snapshot,
// and setting what is already there copies nothing up for writing.
TEST_F(EPDFFormEmbedderTest, EventActionsOnALayer) {
  LayerDoc doc;
  ASSERT_TRUE(OpenLayer("merged_field_actions.pdf", &doc));
  ASSERT_TRUE(EPDFLayer_BeginTransaction(doc.layer));
  FPDF_ACTION typed = Script(doc.layer, L"typed = 1;");
  ASSERT_TRUE(typed);
  ASSERT_TRUE(EPDFForm_SetFieldEventAction(doc.layer, 4u,
                                           EPDF_FORM_ACTION_KEYSTROKE, typed));
  FPDF_PAGE page = FPDF_LoadPage(doc.layer, 0);
  ASSERT_TRUE(page);
  {
    ScopedFPDFAnnotation amount(FPDFPage_GetAnnot(page, 0));
    ASSERT_TRUE(
        EPDFAnnot_SetEventAction(amount.get(), EPDF_ANNOT_ACTION_BLUR, typed));
  }
  ASSERT_TRUE(EPDFLayer_CommitTransaction(doc.layer));
  EXPECT_EQ(L"typed = 1;",
            FieldScript(doc.layer, 4u, EPDF_FORM_ACTION_KEYSTROKE));
  EXPECT_EQ(L"typed = 1;", WidgetScript(page, 0, EPDF_ANNOT_ACTION_BLUR));
  EXPECT_EQ(L"formatted = 1;",
            FieldScript(doc.layer, 4u, EPDF_FORM_ACTION_FORMAT));

  // Removing what isn't there copies nothing up for writing.
  const unsigned long promoted = EPDFLayer_GetPromotedObjectCount(doc.layer);
  ASSERT_TRUE(EPDFLayer_BeginTransaction(doc.layer));
  ASSERT_TRUE(EPDFForm_SetFieldEventAction(doc.layer, 6u,
                                           EPDF_FORM_ACTION_FORMAT, nullptr));
  {
    ScopedFPDFAnnotation child(FPDFPage_GetAnnot(page, 1));
    ASSERT_TRUE(
        EPDFAnnot_SetEventAction(child.get(), EPDF_ANNOT_ACTION_BLUR, nullptr));
  }
  ASSERT_TRUE(EPDFLayer_CommitTransaction(doc.layer));
  EXPECT_EQ(promoted, EPDFLayer_GetPromotedObjectCount(doc.layer));
  FPDF_ClosePage(page);
}

// Splitting a merged field moves the widget's actions (/A, and its /AA
// events) to the new widget; the field keeps its own.
TEST_F(EPDFFormEmbedderTest, SplitKeepsEachPlanesActions) {
  ASSERT_TRUE(OpenDocument("merged_field_actions.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);
  const uint32_t widget = CreateWidgetAnnot(page, 20, 100, 280, 130);
  ASSERT_GT(widget, 0u);
  ASSERT_TRUE(
      EPDFForm_AttachWidget(document(), 4u, widget, nullptr, nullptr, 0));
  UnloadPage(page);

  EXPECT_EQ(L"formatted = 1;",
            FieldScript(document(), 4u, EPDF_FORM_ACTION_FORMAT));
  RetainPtr<const CPDF_Dictionary> field =
      GetEffectiveIndirectDictionary(document(), 4u);
  EXPECT_FALSE(field->KeyExist("A"));
  EXPECT_FALSE(field->GetDictFor("AA")->KeyExist("Fo"));

  // The split widget took the merged dictionary's place in /Annots, so it
  // keeps its place in the stacking order.
  page = LoadPage(0);
  ASSERT_TRUE(page);
  {
    ScopedFPDFAnnotation split(FPDFPage_GetAnnot(page, 0));
    EXPECT_NE(4u, EPDFAnnot_GetObjectNumber(split.get()));
  }
  EXPECT_EQ(L"focused = 1;", WidgetScript(page, 0, EPDF_ANNOT_ACTION_FOCUS));
  EXPECT_EQ(L"clicked = 1;", WidgetScript(page, 0, EPDF_ANNOT_ACTION_ACTIVATE));
  // The new widget has none.
  EXPECT_EQ(L"-", WidgetScript(page, 2, EPDF_ANNOT_ACTION_FOCUS));
  UnloadPage(page);
}

TEST_F(EPDFFormEmbedderTest, CalculationOrderSetReplaceAndRemove) {
  ASSERT_TRUE(OpenDocument("merged_field_actions.pdf"));
  EXPECT_TRUE(CalculationOrder(document()).empty());

  const uint32_t order[] = {6u, 4u};
  ASSERT_TRUE(EPDFForm_SetCalculationOrder(document(), order, 2));
  EXPECT_EQ(std::vector<uint32_t>({6u, 4u}), CalculationOrder(document()));
  const uint32_t replaced[] = {4u};
  ASSERT_TRUE(EPDFForm_SetCalculationOrder(document(), replaced, 1));
  EXPECT_EQ(std::vector<uint32_t>({4u}), CalculationOrder(document()));

  // Refused, writing nothing: a number twice, a number that is no field.
  const uint32_t twice[] = {6u, 6u};
  EXPECT_FALSE(EPDFForm_SetCalculationOrder(document(), twice, 2));
  const uint32_t page[] = {3u};
  EXPECT_FALSE(EPDFForm_SetCalculationOrder(document(), page, 1));
  EXPECT_EQ(std::vector<uint32_t>({4u}), CalculationOrder(document()));

  ASSERT_TRUE(EPDFForm_SetCalculationOrder(document(), nullptr, 0));
  EXPECT_TRUE(CalculationOrder(document()).empty());
  EXPECT_FALSE(CPDFDocumentFromFPDFDocument(document())
                   ->GetRoot()
                   ->GetDictFor("AcroForm")
                   ->KeyExist("CO"));
}

// A push button: created, given a widget and a caption, and drawn with it.
// Its value can't be written.
// A field's appearance written where there was none is a form XObject that
// says so: readers look for /Subtype /Form.
TEST_F(EPDFFormEmbedderTest, NewFieldAppearanceIsAFormXObject) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);
  const uint32_t field =
      EPDFForm_CreateField(document(), EPDF_FORMFIELD_FAMILY_TEXT,
                           GetFPDFWideString(L"name").get(), 0);
  ASSERT_GT(field, 0u);
  const uint32_t widget = CreateWidgetAnnot(page, 20, 200, 180, 230);
  ASSERT_GT(widget, 0u);
  ASSERT_TRUE(
      EPDFForm_AttachWidget(document(), field, widget, nullptr, nullptr, 0));
  ASSERT_TRUE(SetOneValue(document(), field, L"Hello"));
  unsigned long changed_count = 0;
  ASSERT_TRUE(EPDFForm_RedrawFieldWidgets(document(), field, nullptr, 0,
                                          &changed_count));

  CPDF_Document* doc = CPDFDocumentFromFPDFDocument(document());
  RetainPtr<const CPDF_Dictionary> annot =
      ToDictionary(doc->GetIndirectObject(widget));
  ASSERT_TRUE(annot);
  RetainPtr<const CPDF_Dictionary> ap = annot->GetDictFor("AP");
  ASSERT_TRUE(ap);
  RetainPtr<const CPDF_Stream> normal = ap->GetStreamFor("N");
  ASSERT_TRUE(normal);
  EXPECT_EQ("XObject", normal->GetDict()->GetNameFor("Type"));
  EXPECT_EQ("Form", normal->GetDict()->GetNameFor("Subtype"));
  UnloadPage(page);
}

namespace {

// The number of the stream the widget |widget| names as its normal
// appearance, or 0.
uint32_t NormalStreamOf(CPDF_Document* doc, uint32_t widget) {
  RetainPtr<const CPDF_Dictionary> dict =
      ToDictionary(doc->GetIndirectObject(widget));
  RetainPtr<const CPDF_Dictionary> ap = dict ? dict->GetDictFor("AP") : nullptr;
  RetainPtr<const CPDF_Stream> normal = ap ? ap->GetStreamFor("N") : nullptr;
  return normal ? normal->GetObjNum() : 0;
}

// What the stream |objnum| draws.
std::string ContentOf(CPDF_Document* doc, uint32_t objnum) {
  RetainPtr<const CPDF_Stream> stream =
      ToStream(doc->GetIndirectObject(objnum));
  if (!stream) {
    return std::string();
  }
  auto acc = pdfium::MakeRetain<CPDF_StreamAcc>(std::move(stream));
  acc->LoadAllDataFiltered();
  const ByteStringView bytes(acc->GetSpan());
  return std::string(bytes.unterminated_c_str(), bytes.GetLength());
}

}  // namespace

// A field's redraw is a new stream every time, for a text field, a combo box
// and a list box as for the other kinds: the stream its widget named is not
// written into, so it still draws what it drew.
TEST_F(EPDFFormEmbedderTest, RedrawIsANewStreamEveryTime) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);
  CPDF_Document* doc = CPDFDocumentFromFPDFDocument(document());
  ScopedFPDFWideString one = GetFPDFWideString(L"One");
  ScopedFPDFWideString two = GetFPDFWideString(L"Two");
  FPDF_WIDESTRING options[] = {one.get(), two.get()};
  float bottom = 200;
  for (int family : {EPDF_FORMFIELD_FAMILY_TEXT, EPDF_FORMFIELD_FAMILY_COMBOBOX,
                     EPDF_FORMFIELD_FAMILY_LISTBOX}) {
    SCOPED_TRACE(testing::Message() << "field family " << family);
    const std::wstring name = L"field" + std::to_wstring(family);
    const uint32_t field = EPDFForm_CreateField(
        document(), family, GetFPDFWideString(name).get(), 0);
    ASSERT_GT(field, 0u);
    const uint32_t widget =
        CreateWidgetAnnot(page, 20, bottom, 180, bottom + 30);
    ASSERT_GT(widget, 0u);
    bottom += 40;
    ASSERT_TRUE(
        EPDFForm_AttachWidget(document(), field, widget, nullptr, nullptr, 0));
    if (family != EPDF_FORMFIELD_FAMILY_TEXT) {
      ASSERT_TRUE(
          EPDFForm_SetFieldOptions(document(), field, options, options, 2));
    }
    ASSERT_TRUE(
        EPDFForm_RedrawFieldWidgets(document(), field, nullptr, 0, nullptr));
    const uint32_t first = NormalStreamOf(doc, widget);
    ASSERT_GT(first, 0u);
    const std::string first_content = ContentOf(doc, first);
    ASSERT_FALSE(first_content.empty());

    // A text field and a combo box draw their value, a list box its options.
    if (family == EPDF_FORMFIELD_FAMILY_LISTBOX) {
      ASSERT_TRUE(EPDFForm_SetFieldOptions(document(), field, options + 1,
                                           options + 1, 1));
    } else {
      ASSERT_TRUE(SetOneValue(document(), field, L"Two"));
    }
    ASSERT_TRUE(
        EPDFForm_RedrawFieldWidgets(document(), field, nullptr, 0, nullptr));
    const uint32_t second = NormalStreamOf(doc, widget);
    ASSERT_GT(second, 0u);
    EXPECT_NE(first, second);
    EXPECT_NE(first_content, ContentOf(doc, second));
    EXPECT_EQ(first_content, ContentOf(doc, first));
  }
  UnloadPage(page);
}

// Two widgets may name one /AP dictionary and one stream, as a file may hold
// them. A redraw gives each an /AP and a stream of its own, and writes into
// neither of the two they shared.
TEST_F(EPDFFormEmbedderTest, RedrawLeavesASharedAppearanceAlone) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);
  const uint32_t field =
      EPDFForm_CreateField(document(), EPDF_FORMFIELD_FAMILY_TEXT,
                           GetFPDFWideString(L"name").get(), 0);
  ASSERT_GT(field, 0u);
  const uint32_t widgets[] = {CreateWidgetAnnot(page, 20, 200, 180, 230),
                              CreateWidgetAnnot(page, 20, 240, 180, 270)};
  for (uint32_t widget : widgets) {
    ASSERT_GT(widget, 0u);
    ASSERT_TRUE(
        EPDFForm_AttachWidget(document(), field, widget, nullptr, nullptr, 0));
  }

  // One stream, and one /AP naming it that both widgets name.
  static constexpr char kShared[] = "0 0 1 rg 0 0 9 9 re f";
  CPDF_Document* doc = CPDFDocumentFromFPDFDocument(document());
  auto stream_dict = pdfium::MakeRetain<CPDF_Dictionary>();
  stream_dict->SetNewFor<CPDF_Name>("Type", "XObject");
  stream_dict->SetNewFor<CPDF_Name>("Subtype", "Form");
  RetainPtr<CPDF_Stream> stream = doc->NewIndirect<CPDF_Stream>(stream_dict);
  stream->SetData(ByteStringView(kShared).unsigned_span());
  const uint32_t shared_stream = stream->GetObjNum();
  RetainPtr<CPDF_Dictionary> ap = doc->NewIndirect<CPDF_Dictionary>();
  ap->SetNewFor<CPDF_Reference>("N", doc, shared_stream);
  const uint32_t shared_ap = ap->GetObjNum();
  for (uint32_t widget : widgets) {
    ToDictionary(doc->GetMutableIndirectObject(widget))
        ->SetNewFor<CPDF_Reference>("AP", doc, shared_ap);
    ASSERT_EQ(shared_stream, NormalStreamOf(doc, widget));
  }

  ASSERT_TRUE(SetOneValue(document(), field, L"Bea"));
  ASSERT_TRUE(
      EPDFForm_RedrawFieldWidgets(document(), field, nullptr, 0, nullptr));

  std::set<uint32_t> drawn;
  for (uint32_t widget : widgets) {
    RetainPtr<const CPDF_Dictionary> dict =
        ToDictionary(doc->GetIndirectObject(widget));
    ASSERT_TRUE(dict);
    RetainPtr<const CPDF_Object> own_ap = dict->GetObjectFor("AP");
    ASSERT_TRUE(own_ap);
    EXPECT_TRUE(own_ap->IsDictionary());
    const uint32_t normal = NormalStreamOf(doc, widget);
    EXPECT_NE(0u, normal);
    EXPECT_NE(shared_stream, normal);
    drawn.insert(normal);
  }
  EXPECT_EQ(2u, drawn.size());
  EXPECT_EQ(kShared, ContentOf(doc, shared_stream));
  RetainPtr<const CPDF_Dictionary> kept_ap =
      ToDictionary(doc->GetIndirectObject(shared_ap));
  ASSERT_TRUE(kept_ap);
  RetainPtr<const CPDF_Stream> kept_normal = kept_ap->GetStreamFor("N");
  ASSERT_TRUE(kept_normal);
  EXPECT_EQ(shared_stream, kept_normal->GetObjNum());
  UnloadPage(page);
}

TEST_F(EPDFFormEmbedderTest, PushButtonIsAuthorableAndShowsItsCaption) {
  ASSERT_TRUE(OpenDocument("hello_world.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);
  const uint32_t field =
      EPDFForm_CreateField(document(), EPDF_FORMFIELD_FAMILY_PUSHBUTTON,
                           GetFPDFWideString(L"clear").get(), 0);
  ASSERT_GT(field, 0u);
  const uint32_t widget = CreateWidgetAnnot(page, 20, 200, 120, 230);
  ASSERT_GT(widget, 0u);
  {
    ScopedFPDFAnnotation annot(
        FPDFPage_GetAnnot(page, FPDFPage_GetAnnotCount(page) - 1));
    ASSERT_TRUE(EPDFAnnot_SetMKText(annot.get(), EPDF_MK_TEXT_CA,
                                    GetFPDFWideString(L"Clear").get()));
    const unsigned long length =
        EPDFAnnot_GetMKText(annot.get(), EPDF_MK_TEXT_CA, nullptr, 0);
    ASSERT_GT(length, 0u);
    std::vector<FPDF_WCHAR> buffer = GetFPDFWideStringBuffer(length);
    EPDFAnnot_GetMKText(annot.get(), EPDF_MK_TEXT_CA, buffer.data(), length);
    EXPECT_EQ(L"Clear", GetPlatformWString(buffer.data()));
    EXPECT_EQ(0u,
              EPDFAnnot_GetMKText(annot.get(), EPDF_MK_TEXT_RC, nullptr, 0));
    EXPECT_FALSE(EPDFAnnot_SetMKText(annot.get(), 3, nullptr));

    EXPECT_EQ(0, EPDFAnnot_GetMKTextPosition(annot.get()));
    ASSERT_TRUE(EPDFAnnot_SetMKTextPosition(annot.get(), 2));
    EXPECT_EQ(2, EPDFAnnot_GetMKTextPosition(annot.get()));
    EXPECT_FALSE(EPDFAnnot_SetMKTextPosition(annot.get(), 7));
    ASSERT_TRUE(EPDFAnnot_SetMKTextPosition(annot.get(), 0));
  }
  ASSERT_TRUE(
      EPDFForm_AttachWidget(document(), field, widget, nullptr, nullptr, 0));

  EPDF_FORM_MODEL model = EPDFForm_LoadModel(document());
  ASSERT_TRUE(model);
  const int index = EPDFForm_GetFieldIndexByObjNum(model, field);
  ASSERT_GE(index, 0);
  EXPECT_EQ(EPDF_FORMFIELD_FAMILY_PUSHBUTTON,
            EPDFForm_GetFieldFamily(model, index));
  EXPECT_EQ(1, EPDFForm_CountFieldWidgets(model, index));
  EPDFForm_CloseModel(model);

  // Attaching drew the button with its caption: text, in the /DA font.
  const std::wstring look = GetEffectiveWidgetAppearance(document(), widget);
  EXPECT_NE(std::wstring::npos, look.find(L"BT"));
  EXPECT_NE(std::wstring::npos, look.find(L"Tf"));

  // Without a caption it is drawn as the box alone.
  {
    ScopedFPDFAnnotation annot(
        FPDFPage_GetAnnot(page, FPDFPage_GetAnnotCount(page) - 1));
    ASSERT_TRUE(EPDFAnnot_SetMKText(annot.get(), EPDF_MK_TEXT_CA, nullptr));
    ASSERT_TRUE(EPDFAnnot_GenerateFormFieldAP(annot.get()));
  }
  EXPECT_EQ(std::wstring::npos,
            GetEffectiveWidgetAppearance(document(), widget).find(L"BT"));

  // A push button has no value to write and no value to draw.
  EXPECT_FALSE(SetOneValue(document(), field, L"x"));
  const FPDF_BOOL on[] = {true};
  EXPECT_FALSE(EPDFForm_SetFieldWidgetsChecked(document(), field, on, 1,
                                               nullptr, 0, nullptr));
  EXPECT_FALSE(
      EPDFForm_RedrawFieldWidgets(document(), field, nullptr, 0, nullptr));
  UnloadPage(page);
}

TEST_F(EPDFFormEmbedderTest, WidgetRotationTurnsItsAppearance) {
  ASSERT_TRUE(OpenDocument("merged_field_actions.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);
  ScopedFPDFAnnotation amount(FPDFPage_GetAnnot(page, 0));
  EXPECT_EQ(0, EPDFAnnot_GetMKRotation(amount.get()));
  EXPECT_FALSE(EPDFAnnot_SetMKRotation(amount.get(), 45));
  EXPECT_FALSE(EPDFAnnot_SetMKRotation(amount.get(), 360));
  ASSERT_TRUE(EPDFAnnot_SetMKRotation(amount.get(), 90));
  EXPECT_EQ(90, EPDFAnnot_GetMKRotation(amount.get()));
  ASSERT_TRUE(EPDFAnnot_GenerateFormFieldAP(amount.get()));

  // The normal appearance turns a quarter, counterclockwise.
  RetainPtr<const CPDF_Stream> normal =
      GetEffectiveIndirectDictionary(document(), 4u)
          ->GetDictFor("AP")
          ->GetStreamFor("N");
  ASSERT_TRUE(normal);
  const CFX_Matrix matrix = normal->GetDict()->GetMatrixFor("Matrix");
  EXPECT_FLOAT_EQ(0.0f, matrix.a);
  EXPECT_FLOAT_EQ(1.0f, matrix.b);
  EXPECT_FLOAT_EQ(-1.0f, matrix.c);
  EXPECT_FLOAT_EQ(0.0f, matrix.d);

  // 0 removes /R.
  ASSERT_TRUE(EPDFAnnot_SetMKRotation(amount.get(), 0));
  EXPECT_EQ(0, EPDFAnnot_GetMKRotation(amount.get()));
  EXPECT_FALSE(GetEffectiveIndirectDictionary(document(), 4u)
                   ->GetDictFor("MK")
                   ->KeyExist("R"));
  amount.reset();
  UnloadPage(page);
}

// /MK /R counts as a turn: a file's -90 is 270, as Acrobat reads it. The
// setter takes 0 to 270, so the number is written as a file would hold it.
TEST_F(EPDFFormEmbedderTest, ANegativeWidgetRotationIsDrawnAsItsTurn) {
  ASSERT_TRUE(OpenDocument("merged_field_actions.pdf"));
  FPDF_PAGE page = LoadPage(0);
  ASSERT_TRUE(page);
  ScopedFPDFAnnotation amount(FPDFPage_GetAnnot(page, 0));
  auto normal = [&] {
    return GetEffectiveIndirectDictionary(document(), 4u)
        ->GetDictFor("AP")
        ->GetStreamFor("N");
  };

  ASSERT_TRUE(EPDFAnnot_SetMKRotation(amount.get(), 270));
  ASSERT_TRUE(EPDFAnnot_GenerateFormFieldAP(amount.get()));
  ASSERT_TRUE(normal());
  const CFX_FloatRect box = normal()->GetDict()->GetRectFor("BBox");
  const CFX_Matrix matrix = normal()->GetDict()->GetMatrixFor("Matrix");
  const std::wstring drawn = GetEffectiveWidgetAppearance(document(), 4u);
  EXPECT_FALSE(box.IsEmpty());
  EXPECT_FLOAT_EQ(0.0f, matrix.a);
  EXPECT_FLOAT_EQ(-1.0f, matrix.b);
  EXPECT_FLOAT_EQ(1.0f, matrix.c);
  EXPECT_FLOAT_EQ(0.0f, matrix.d);

  ToDictionary(
      CPDFDocumentFromFPDFDocument(document())->GetMutableIndirectObject(4u))
      ->GetOrCreateDictFor("MK")
      ->SetNewFor<CPDF_Number>("R", -90);
  EXPECT_EQ(-90, EPDFAnnot_GetMKRotation(amount.get()));
  ASSERT_TRUE(EPDFAnnot_GenerateFormFieldAP(amount.get()));
  ASSERT_TRUE(normal());
  EXPECT_EQ(box, normal()->GetDict()->GetRectFor("BBox"));
  EXPECT_EQ(matrix, normal()->GetDict()->GetMatrixFor("Matrix"));
  EXPECT_EQ(drawn, GetEffectiveWidgetAppearance(document(), 4u));
  amount.reset();
  UnloadPage(page);
}
