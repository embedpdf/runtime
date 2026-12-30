// Copyright 2026 CloudPDF LTD
// SPDX-License-Identifier: Apache-2.0

#include "fpdfsdk/epdf_object_helpers.h"

#include "core/fpdfapi/page/cpdf_annotcontext.h"
#include "core/fpdfapi/page/cpdf_page.h"
#include "core/fpdfapi/parser/cpdf_array.h"
#include "core/fpdfapi/parser/cpdf_dictionary.h"
#include "core/fpdfapi/parser/cpdf_document.h"
#include "core/fpdfapi/parser/cpdf_layer_document.h"
#include "core/fpdfapi/parser/cpdf_reference.h"
#include "core/fxcrt/fx_extension.h"
#include "core/fxcrt/span.h"

namespace epdf {

namespace {

// Whether |bytes| are well-formed UTF-8 (RFC 3629, 4).
bool IsUtf8(pdfium::span<const uint8_t> bytes) {
  size_t i = 0;
  while (i < bytes.size()) {
    const uint8_t lead = bytes[i++];
    if (lead < 0x80) {
      continue;
    }
    // The range of the second byte leaves out overlong forms, surrogates and
    // code points past U+10FFFF.
    uint8_t low = 0x80;
    uint8_t high = 0xBF;
    int left;
    if (lead >= 0xC2 && lead <= 0xDF) {
      left = 1;
    } else if (lead >= 0xE0 && lead <= 0xEF) {
      left = 2;
      low = lead == 0xE0 ? 0xA0 : low;
      high = lead == 0xED ? 0x9F : high;
    } else if (lead >= 0xF0 && lead <= 0xF4) {
      left = 3;
      low = lead == 0xF0 ? 0x90 : low;
      high = lead == 0xF4 ? 0x8F : high;
    } else {
      return false;
    }
    for (; left > 0; --left) {
      if (i == bytes.size() || bytes[i] < low || bytes[i] > high) {
        return false;
      }
      ++i;
      low = 0x80;
      high = 0xBF;
    }
  }
  return true;
}

// Whether two hex digits follow the byte at |index|.
bool HexDigitsFollow(ByteStringView bytes, size_t index) {
  return index + 2 < bytes.GetLength() &&
         FXSYS_IsHexDigit(bytes.CharAt(index + 1)) &&
         FXSYS_IsHexDigit(bytes.CharAt(index + 2));
}

}  // namespace

bool CanWriteArrayMember(CPDF_Document* doc,
                         const CPDF_Dictionary* dict,
                         ByteStringView key) {
  if (!doc || !dict) {
    return false;
  }
  RetainPtr<const CPDF_Object> entry = dict->GetObjectFor(key);
  if (!entry) {
    return true;
  }
  if (const CPDF_Reference* ref = entry->AsReference()) {
    entry = doc->GetOrParseIndirectObject(ref->GetRefObjNum());
  }
  return entry && entry->IsArray();
}

RetainPtr<CPDF_Array> GetMutableArrayMember(CPDF_Document* doc,
                                            CPDF_Dictionary* dict,
                                            ByteStringView key,
                                            bool create_if_missing) {
  if (!CanWriteArrayMember(doc, dict, key)) {
    return nullptr;
  }
  RetainPtr<const CPDF_Object> entry = dict->GetObjectFor(key);
  if (!entry) {
    return create_if_missing ? dict->SetNewFor<CPDF_Array>(ByteString(key))
                             : nullptr;
  }
  if (const CPDF_Reference* ref = entry->AsReference()) {
    return ToArray(doc->GetMutableIndirectObject(ref->GetRefObjNum()));
  }
  return dict->GetMutableArrayFor(key);
}

bool IsAnnotationOfPage(CPDF_Page* page, CPDF_AnnotContext* annotation) {
  CPDF_Page* annotation_page = annotation && annotation->GetPage()
                                   ? annotation->GetPage()->AsPDFPage()
                                   : nullptr;
  if (!page || !annotation_page ||
      page->GetDocument() != annotation_page->GetDocument()) {
    return false;
  }

  RetainPtr<const CPDF_Dictionary> page_dictionary = page->GetDict();
  RetainPtr<const CPDF_Dictionary> annotation_page_dictionary =
      annotation_page->GetDict();
  if (!page_dictionary || !annotation_page_dictionary) {
    return false;
  }

  const uint32_t page_object_number = page_dictionary->GetObjNum();
  const uint32_t annotation_page_object_number =
      annotation_page_dictionary->GetObjNum();
  return page_object_number != 0 && annotation_page_object_number != 0
             ? page_object_number == annotation_page_object_number
             : page_dictionary.Get() == annotation_page_dictionary.Get();
}

bool IsIndirectObjectOf(const CPDF_Document* doc, const CPDF_Object* object) {
  if (!doc || !object) {
    return false;
  }
  const uint32_t objnum = object->GetObjNum();
  if (objnum == 0) {
    return false;
  }
  if (const CPDF_LayerDocument* layer = CPDF_LayerDocument::FromDocument(doc)) {
    return layer->IsVersionOf(objnum, object);
  }
  return doc->GetIndirectObject(objnum) == object;
}

ByteString TextFromStateName(ByteStringView name) {
  const bool is_utf8 = IsUtf8(name.unsigned_span());
  ByteString text;
  for (size_t i = 0; i < name.GetLength(); ++i) {
    const uint8_t byte = name[i];
    if (byte == 0 || (byte >= 0x80 && !is_utf8) ||
        (byte == '#' && HexDigitsFollow(name, i))) {
      text += ByteString::Format("#%02X", byte);
    } else {
      text += static_cast<char>(byte);
    }
  }
  return text;
}

ByteString StateNameFromText(ByteStringView text) {
  ByteString name;
  for (size_t i = 0; i < text.GetLength(); ++i) {
    if (text[i] == '#' && HexDigitsFollow(text, i)) {
      name += static_cast<char>(FXSYS_HexCharToInt(text.CharAt(i + 1)) * 16 +
                                FXSYS_HexCharToInt(text.CharAt(i + 2)));
      i += 2;
    } else {
      name += text.CharAt(i);
    }
  }
  return name;
}

}  // namespace epdf
