// Copyright 2016 The PDFium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Original code copyright 2014 Foxit Software Inc. http://www.foxitsoftware.com

// EmbedPDF: our appearance generator, moved out of upstream's
// core/fpdfdoc/cpdf_generateap.{h,cpp}, which stay exactly as upstream
// wrote them and unused (docs/embedpdf/fork-ledger.md, rule
// own-appearance-generator). EmbedPDF's changes are Copyright 2026
// CloudPDF LTD.

#ifndef CORE_FPDFDOC_CPDF_APPEARANCEGENERATOR_H_
#define CORE_FPDFDOC_CPDF_APPEARANCEGENERATOR_H_

#include <memory>
#include <optional>

#include "core/fpdfdoc/cpdf_annot.h"
#include "core/fpdfdoc/cpdf_annotfontmap.h"
#include "core/fxcrt/bytestring.h"
#include "core/fxcrt/fx_coordinates.h"
#include "core/fxcrt/widestring.h"
#include "core/fxge/cfx_color.h"
#include "core/fxge/cfx_fontregistry.h"

class CPDF_Dictionary;
class CPDF_Document;
class CPDF_Stream;
struct CPDF_RichTextDocument;

namespace fxge {
enum class BlendMode;
}  // namespace fxge
using fxge::BlendMode;

class CPDF_AppearanceGenerator {
 public:
  // kPushButton: the button's background and border, and its caption (/MK
  // /CA) centred in the /DA font and colour. One that shows its icon alone
  // (/MK /TP 1) draws the normal icon (/MK /I) inside the border, fitted as
  // /MK /IF says, and no caption. One that shows both (/MK /TP 2 to 6)
  // draws both, each in its part of the button.
  enum FormType { kTextField, kComboBox, kListBox, kPushButton };

  static void GenerateFormAP(CPDF_Document* doc,
                             CPDF_Dictionary* pAnnotDict,
                             FormType type);

  // EmbedPDF: regenerate a text/combo widget appearance from display text
  // without changing the field's semantic /V value.
  static bool GenerateFormAPWithValueOverride(CPDF_Document* doc,
                                              CPDF_Dictionary* annot_dict,
                                              FormType type,
                                              const WideString& value_override);

  // A widget that shows only its box, a signature field's or one in no
  // field: its background (/MK /BG) and border (/MK /BC, /BS) as a text
  // field draws them, as a new normal appearance.
  static void GenerateBoxFormAP(CPDF_Document* doc,
                                CPDF_Dictionary* annot_dict);

  // A widget's normal appearance when it is one stream (no states) without a
  // /Resources dictionary, as a box an older runtime drew is; else null.
  static RetainPtr<const CPDF_Stream> NormalAppearanceWithoutResources(
      const CPDF_Dictionary* annot_dict);

  // Gives a widget whose normal appearance is such a stream a new one with
  // the same drawing that holds /Resources: an empty dictionary when the
  // drawing names nothing, else a copy of `page_resources`, the resources it
  // was read with until now (its page's). The old stream is left as it is:
  // another widget may show it. Returns whether the widget has a new stream.
  static bool GiveNormalAppearanceResources(
      CPDF_Document* doc,
      CPDF_Dictionary* annot_dict,
      const CPDF_Dictionary* page_resources);

  // A check box's Off and on appearances: the box, and when on, the symbol
  // its /MK /CA names (a check by default) in its /DA colour (black by
  // default).
  static void GenerateCheckboxFormAP(CPDF_Document* doc,
                                     CPDF_Dictionary* annot_dict);

  // A radio button's Off and on appearances: a circle with a dot by default;
  // any other symbol /MK /CA names sits in a box, as PDFium's form filler
  // draws it. The symbol takes the /DA colour (black by default).
  static void GenerateRadioButtonFormAP(CPDF_Document* doc,
                                        CPDF_Dictionary* annot_dict);

  static void GenerateEmptyAP(CPDF_Document* doc, CPDF_Dictionary* pAnnotDict);

  static bool GenerateAnnotAP(CPDF_Document* doc,
                              CPDF_Dictionary* pAnnotDict,
                              CPDF_Annot::Subtype subtype);

  static bool GenerateAnnotAP(CPDF_Document* doc,
                              CPDF_Dictionary* annot_dict,
                              CPDF_Annot::Subtype subtype,
                              BlendMode blend_mode);

  struct GeneratedAP {
    // Declared first so scratch font holders outlive the stream that names
    // them. Consumers must retain this alongside normal_stream.
    std::unique_ptr<CPDF_AnnotFontMap> font_lifetime;
    RetainPtr<CPDF_Stream> normal_stream;
  };

  static std::optional<GeneratedAP> GenerateEphemeralAnnotAP(
      CPDF_Document* doc,
      const CPDF_Dictionary* annot_dict,
      CPDF_Annot::Subtype subtype);

  static std::optional<GeneratedAP> GenerateEphemeralAnnotAP(
      CPDF_Document* doc,
      const CPDF_Dictionary* annot_dict,
      CPDF_Annot::Subtype subtype,
      BlendMode blend_mode);

  static std::optional<GeneratedAP> GenerateEphemeralFormAP(
      CPDF_Document* doc,
      const CPDF_Dictionary* annot_dict,
      FormType type);

  static bool CanGenerateEphemeralAnnotAP(CPDF_Annot::Subtype subtype);

  // EmbedPDF: build the final redaction overlay for a /Redact annotation as
  // an indirect Form XObject: opaque /IC fill plus the /OverlayText label per
  // /DA, /Q and /Repeat. The single source of truth for what an applied
  // redaction looks like — marking-stage AP generation bakes it as the R/D
  // and /RO streams, and the apply path synthesizes it when a file carries no
  // pre-baked /RO. Returns null when the annotation defines neither fill nor
  // label.
  static RetainPtr<CPDF_Stream> BuildRedactOverlayForm(
      CPDF_Document* doc,
      const CPDF_Dictionary* annot_dict);

  static bool GenerateDefaultAppearanceWithColor(CPDF_Document* doc,
                                                 CPDF_Dictionary* annot_dict,
                                                 const CFX_Color& color);

  static bool UpdateDefaultAppearance(CPDF_Document* doc,
                                      CPDF_Dictionary* annot_dict,
                                      CPDF_Annot::StandardFont font,
                                      float font_size,
                                      const CFX_Color& color);

  // EmbedPDF: Set FreeText DA to a registered runtime font. The actual AP path
  // later embeds a subset for only the characters used by the annotation/layer.
  static bool UpdateDefaultAppearanceRegisteredFont(
      CPDF_Document* doc,
      CPDF_Dictionary* annot_dict,
      CFX_FontRegistry::FontId font_id,
      float font_size,
      const CFX_Color& color);

  // EmbedPDF: set /DA to a program already in the document, by its stream's
  // object number (CPDF_DocumentFonts). Like a registered font, /DA names a
  // session alias; the appearance installs the /DR entry. False for a
  // program the layout can't write new text with: not an sfnt, no Unicode
  // cmap, or a licence that doesn't allow editing.
  static bool UpdateDefaultAppearanceDocumentFont(CPDF_Document* doc,
                                                  CPDF_Dictionary* annot_dict,
                                                  uint32_t program_objnum,
                                                  float font_size,
                                                  const CFX_Color& color);

  // EmbedPDF (Phase D): a FreeText appearance laid out from a rich text
  // document, in the two halves of the Phase C note §6. Prepare lays out
  // and builds the stream and its font resources off to the side: no
  // object number, no /DR change, no alias reserved. Publish adds them and
  // sets /AP /N. Dropping a prepared appearance costs the document nothing.
  struct PreparedRichFreeTextAP {
    PreparedRichFreeTextAP();
    PreparedRichFreeTextAP(PreparedRichFreeTextAP&& that) noexcept;
    PreparedRichFreeTextAP& operator=(PreparedRichFreeTextAP&& that) noexcept;
    ~PreparedRichFreeTextAP();

    std::unique_ptr<CPDF_AnnotFontMap> fonts;
    std::optional<CPDF_AnnotFontMap::PreparedFontResources> resources;
    ByteString content;                         // the whole stream
    RetainPtr<CPDF_Dictionary> graphics_state;  // direct
    CFX_Matrix matrix;       // puts the form on the page; identity upright
    CFX_FloatRect footprint;  // what it's drawn about, in the form's space
    ByteString da_alias;  // the /DR key the DA string should name
    float body_size = 0;  // the size laid out with (auto size resolved)
    bool degraded = false;
    bool auto_size_fell_back = false;
  };
  struct RichFreeTextRequest {
    const CPDF_RichTextDocument* document = nullptr;
    CFX_Color da_color;  // border stroke and DA colour
  };
  // The body face becomes the /DA font: its alias is chosen (not reserved)
  // and returned in |da_alias|. nullptr when the rect is empty, no face
  // resolves at all, or a font resource cannot be staged.
  static std::unique_ptr<PreparedRichFreeTextAP> PrepareRichFreeTextAP(
      CPDF_Document* doc,
      const CPDF_Dictionary* annot_dict,
      const RichFreeTextRequest& request);
  static bool PublishRichFreeTextAP(
      CPDF_Document* doc,
      CPDF_Dictionary* annot_dict,
      std::unique_ptr<PreparedRichFreeTextAP> prepared);

  CPDF_AppearanceGenerator() = delete;
  CPDF_AppearanceGenerator(const CPDF_AppearanceGenerator&) = delete;
  CPDF_AppearanceGenerator& operator=(const CPDF_AppearanceGenerator&) = delete;
};

#endif  // CORE_FPDFDOC_CPDF_APPEARANCEGENERATOR_H_
