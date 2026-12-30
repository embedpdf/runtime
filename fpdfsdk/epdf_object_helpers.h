// Copyright 2026 CloudPDF LTD
// SPDX-License-Identifier: Apache-2.0

#ifndef FPDFSDK_EPDF_OBJECT_HELPERS_H_
#define FPDFSDK_EPDF_OBJECT_HELPERS_H_

#include "core/fxcrt/bytestring.h"
#include "core/fxcrt/retain_ptr.h"

class CPDF_AnnotContext;
class CPDF_Array;
class CPDF_Dictionary;
class CPDF_Document;
class CPDF_Object;
class CPDF_Page;

namespace epdf {

// Whether |dict| has an array under |key|, or nothing there: what
// GetMutableArrayMember() can write in. Reads only, for a caller that must
// know before its first write.
bool CanWriteArrayMember(CPDF_Document* doc,
                         const CPDF_Dictionary* dict,
                         ByteStringView key);

// The array |dict| holds under |key|, ready to write: an indirect one is
// copied up for writing (on a layer, into the open transaction), a direct one
// is written in place. When |dict| has none, a new direct array when
// |create_if_missing|, else null. Null too, and nothing copied, when it holds
// something else there. |dict| must already be writable.
RetainPtr<CPDF_Array> GetMutableArrayMember(CPDF_Document* doc,
                                            CPDF_Dictionary* dict,
                                            ByteStringView key,
                                            bool create_if_missing);

// Whether |annotation| is a handle of an annotation of |page|: one opened in
// the same document, on the same page (the same page object, or the same
// dictionary when either has no object number). Object numbers alone don't
// say it: another document numbers its own objects.
bool IsAnnotationOfPage(CPDF_Page* page, CPDF_AnnotContext* annotation);

// Whether |object| is an indirect object of |doc|: the one |doc| holds under
// its number, or on a layer any version of it. A handle read before a layer
// transaction holds the committed (or base) version, which a write in the
// transaction copies: still this document's. Another document's object, or a
// direct one, never is.
bool IsIndirectObjectOf(const CPDF_Document* doc, const CPDF_Object* object);

// An appearance state's name as UTF-8 text, for a caller that names the state
// back, and the name such a text stands for. A name is bytes in any encoding,
// so the text must tell every two names apart, and give back the same bytes:
//
// - a name in UTF-8 reads as itself; in any other, each byte past ASCII reads
//   as the file writes it, '#' and two hex digits ("#E9");
// - a NUL reads as "#00";
// - a '#' of the name's own that two hex digits follow reads as "#23".
//
// StateNameFromText() takes '#' and two hex digits as that byte, and all else
// as it is.
ByteString TextFromStateName(ByteStringView name);
ByteString StateNameFromText(ByteStringView text);

}  // namespace epdf

#endif  // FPDFSDK_EPDF_OBJECT_HELPERS_H_
