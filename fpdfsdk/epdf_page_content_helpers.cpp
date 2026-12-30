// Copyright 2026 CloudPDF LTD
// SPDX-License-Identifier: Apache-2.0

#include "fpdfsdk/epdf_page_content_helpers.h"

#include <memory>

#include "core/fpdfapi/page/cpdf_form.h"
#include "core/fpdfapi/page/cpdf_formobject.h"
#include "core/fpdfapi/page/cpdf_page.h"
#include "core/fpdfapi/page/cpdf_pageobject.h"
#include "core/fpdfapi/parser/cpdf_dictionary.h"
#include "core/fpdfapi/parser/cpdf_document.h"
#include "core/fpdfapi/parser/cpdf_name.h"
#include "core/fpdfapi/parser/cpdf_stream.h"

// EmbedPDF(redaction): ensures valid Form XObject headers, respects /Matrix
// when mapping /BBox into target_rect, and returns the appended FormObject.
CPDF_FormObject* EpdfAppendFormXObjectToPage(
    CPDF_Page* page,
    RetainPtr<const CPDF_Stream> form_stream,
    const CFX_FloatRect& target_rect) {
  if (!page || !form_stream) {
    return nullptr;
  }

  CPDF_Document* doc = page->GetDocument();
  if (!doc) {
    return nullptr;
  }

  RetainPtr<const CPDF_Dictionary> form_dict = form_stream->GetDict();
  if (!form_dict) {
    return nullptr;
  }

  // EmbedPDF(redaction): ensure the stream is a valid Form XObject (annotation
  // /AP/N streams may omit /Subtype /Form, which page content parsing requires).
  RetainPtr<CPDF_Stream> resolved_stream;
  if (form_dict->GetNameFor("Subtype") != "Form" ||
      form_dict->GetNameFor("Type") != "XObject") {
    resolved_stream = ToStream(form_stream->Clone());
    if (!resolved_stream) {
      return nullptr;
    }
    RetainPtr<CPDF_Dictionary> mutable_dict = resolved_stream->GetMutableDict();
    mutable_dict->SetNewFor<CPDF_Name>("Type", "XObject");
    mutable_dict->SetNewFor<CPDF_Name>("Subtype", "Form");
    doc->AddIndirectObject(resolved_stream);
    form_dict = resolved_stream->GetDict();
  } else {
    resolved_stream =
        pdfium::WrapRetain(const_cast<CPDF_Stream*>(form_stream.Get()));
  }

  CFX_FloatRect form_bbox = form_dict->GetRectFor("BBox");
  form_bbox.Normalize();
  if (form_bbox.IsEmpty()) {
    form_bbox = target_rect;
  }

  // EmbedPDF(redaction): apply /Matrix before fitting /BBox into target_rect.
  const CFX_Matrix appearance_matrix = form_dict->GetMatrixFor("Matrix");
  CFX_FloatRect transformed_bbox = appearance_matrix.TransformRect(form_bbox);
  transformed_bbox.Normalize();
  if (transformed_bbox.IsEmpty()) {
    transformed_bbox = form_bbox;
  }

  float scale_x = 1.0f;
  float scale_y = 1.0f;
  if (transformed_bbox.Width() > 0) {
    scale_x = target_rect.Width() / transformed_bbox.Width();
  }
  if (transformed_bbox.Height() > 0) {
    scale_y = target_rect.Height() / transformed_bbox.Height();
  }

  CFX_Matrix form_matrix;
  form_matrix.a = scale_x;
  form_matrix.d = scale_y;
  form_matrix.e = target_rect.left - transformed_bbox.left * scale_x;
  form_matrix.f = target_rect.bottom - transformed_bbox.bottom * scale_y;

  // EmbedPDF(redaction): return appended FormObject for alpha/rollback control.
  auto form = std::make_unique<CPDF_Form>(
      doc, page->GetMutableResources(), std::move(resolved_stream));
  form->ParseContent();

  auto form_obj = std::make_unique<CPDF_FormObject>(
      CPDF_PageObject::kNoContentStream, std::move(form), form_matrix);

  form_obj->CalcBoundingBox();
  form_obj->SetDirty(true);
  CPDF_FormObject* raw_form_obj = form_obj.get();
  page->AppendPageObject(std::move(form_obj));
  return raw_form_obj;
}
