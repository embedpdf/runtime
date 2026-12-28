// Copyright 2026 CloudPDF LTD
// SPDX-License-Identifier: Apache-2.0

#ifndef FPDFSDK_EPDF_PAGE_CONTENT_HELPERS_H_
#define FPDFSDK_EPDF_PAGE_CONTENT_HELPERS_H_

#include "core/fxcrt/fx_coordinates.h"
#include "core/fxcrt/retain_ptr.h"

class CPDF_FormObject;
class CPDF_Page;
class CPDF_Stream;

// EmbedPDF(redaction): returns the appended FormObject (or null on failure).
CPDF_FormObject* EpdfAppendFormXObjectToPage(
    CPDF_Page* page,
    RetainPtr<const CPDF_Stream> form_stream,
    const CFX_FloatRect& target_rect);

#endif  // FPDFSDK_EPDF_PAGE_CONTENT_HELPERS_H_
