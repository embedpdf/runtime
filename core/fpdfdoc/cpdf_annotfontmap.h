// Copyright 2026 CloudPDF LTD
// SPDX-License-Identifier: Apache-2.0
//
// EmbedPDF: annotation font map for registered runtime fonts. This file is
// fork-owned and supports FreeText fallback font routing/subsetting.

#ifndef CORE_FPDFDOC_CPDF_ANNOTFONTMAP_H_
#define CORE_FPDFDOC_CPDF_ANNOTFONTMAP_H_

#include <stdint.h>

#include <map>
#include <memory>
#include <optional>
#include <vector>

#include "core/fxcrt/widestring.h"

#include "core/fpdfdoc/cpdf_annotfontsubset.h"
#include "core/fxcrt/bytestring.h"
#include "core/fxcrt/retain_ptr.h"
#include "core/fxcrt/unowned_ptr.h"
#include "core/fxge/cfx_fontregistry.h"

class CFX_Font;
class CPDF_Dictionary;
class CPDF_Document;
class CPDF_Font;
class CPDF_IndirectObjectHolder;
class CPDF_Stream;
class CPDF_StreamAcc;

class CPDF_AnnotFontMap final {
 public:
  // Whose text the appearance is, for the document's embedding policy (§2 of
  // the Phase C note): under the DEFAULT policy annotation text (FreeText,
  // redaction labels) is subset and form field text is embedded whole.
  enum class Owner : uint8_t { kAnnotation, kWidget };

  // |default_font| is the /DA font as found in /DR (may be null when only a
  // registered id is known); |registered_font_id| overrides resolution when
  // the caller already knows the DA alias names a registered font that has
  // no /DR entry yet. With |install_dr_entry| the subset built for the DA
  // font is also installed as the /DR entry under |default_font_alias|, so
  // /DR always names the real embedded font the appearance uses (A1).
  CPDF_AnnotFontMap(CPDF_Document* doc,
                    RetainPtr<CPDF_Font> default_font,
                    const ByteString& default_font_alias,
                    bool allow_registered_fallbacks,
                    CFX_FontRegistry::FontId registered_font_id =
                        CFX_FontRegistry::kInvalidFontId,
                    bool install_dr_entry = false,
                    Owner owner = Owner::kAnnotation);
  ~CPDF_AnnotFontMap();

  // Pick the /DR resource name a DA string uses for |font_id|: "ERegF<id>",
  // suffixed "_N" when a foreign entry already owns that key. Choose reads
  // the document and writes nothing (a Prepare step may call it); Reserve
  // also records the choice on this document instance and makes sure
  // /AcroForm /DR /Font exists, so the alias resolves until the real font
  // dictionary is installed by the appearance that first uses it.
  static bool ChooseRegisteredFontAlias(const CPDF_Document* doc,
                                        CFX_FontRegistry::FontId font_id,
                                        ByteString* resource_key);
  static bool ReserveRegisteredFontAlias(CPDF_Document* doc,
                                         CFX_FontRegistry::FontId font_id,
                                         ByteString* resource_key);

  // The registered font an alias reserved above (in THIS document instance)
  // stands for, if the id is still valid. An alias is a resource name, not
  // proof of registration: one that merely looks reserved resolves to nothing.
  static std::optional<CFX_FontRegistry::FontId> RegisteredFontIdFromAlias(
      const CPDF_Document* doc,
      const ByteString& alias);

  bool HasDefaultFont() const;
  // The /DA font is one of the standard 14 (a non-embedded base-14 Type1):
  // its metrics are PDFium's, not Acrobat's, so the rich layout resolves a
  // standard family through its own parity face instead of this entry.
  bool DefaultFontIsStandard() const;

  // The appearance's /Resources/Font, in the two steps of §6 of the Phase C
  // note. Prepare builds every registered font's resource off to the side:
  // no object number is allocated, no alias reserved and no dictionary of
  // the document touched, so a failure part-way leaves the document exactly
  // as it was. It fails (nullopt) when the /DA font, or any font whose
  // glyphs the appearance uses, has no resource: an appearance must never
  // name a font that is not there. Publish adds the staged objects, installs
  // the /DR entry for the /DA font and returns the /Font dictionary.
  struct PreparedFontResources {
    PreparedFontResources();
    PreparedFontResources(PreparedFontResources&& that) noexcept;
    PreparedFontResources& operator=(PreparedFontResources&& that) noexcept;
    ~PreparedFontResources();

    struct StagedEntry {
      ByteString alias;
      bool install_in_dr = false;
      CPDF_AnnotFontSubset::StagedFontResource resource;
    };
    // Direct. Foreign (document) fonts are already in it; registered fonts
    // are added at Publish.
    RetainPtr<CPDF_Dictionary> font_resources;
    // A copy of the inline /DR font lives at this key until Publish gives it
    // an object number and installs the reference in both dictionaries.
    ByteString inline_dr_alias;
    std::vector<StagedEntry> registered;
  };
  std::optional<PreparedFontResources> PrepareFontResources();
  RetainPtr<CPDF_Dictionary> PublishFontResources(
      PreparedFontResources prepared);

  // Prepare and Publish in one call, for callers with nothing else to stage.
  // Returns nullptr when Prepare fails; nothing was written then.
  RetainPtr<CPDF_Dictionary> CreateFontResourceDict();

  // Render-only resources, including registered fonts. No document object
  // numbers or catalog/DR edits. This font map must outlive the returned AP.
  RetainPtr<CPDF_Dictionary> CreateEphemeralFontResourceDict();

  // Test-only. Makes PrepareFontResources() fail while staging the
  // registered font after the first |staged_count| were staged, the way an
  // unsupported program would. 0 disables.
  static void FailAfterStagedFontsForTesting(int staged_count);

  // ---- Rich text (Phase D) ------------------------------------------------
  // The layout addresses fonts by entry index and adds entries as it
  // resolves faces and falls back. Entries are one of:
  enum class Source : uint8_t {
    kDocumentFontDict,  // the /DA font as found in /DR, used as it is (CPVT)
    kRegistered,        // a registered font: subset staged per appearance
    kDocumentProgram,   // a program already in the document: new Type0
                        // dictionary referencing the existing stream
    kStandard14,  // Helvetica/Times/Courier/Symbol/ZapfDingbats, unembedded
  };

  struct RichFace {
    int entry = -1;
    Source source = Source::kStandard14;
    const CFX_Font* program = nullptr;  // kRegistered, kDocumentProgram
    CPDF_Font* pdf_font = nullptr;      // kStandard14: charcodes and widths
    float ascent = 0.83f;               // em, what the line model uses
    float descent = 0.17f;              // em, positive
    bool degraded = false;              // substitutes what was asked for
  };

  // Resolve a face for |text| through the precedence list of plan §3.3: a
  // registered font by family, weight and italic (authoring-authorised); a
  // program already embedded in the document under that family; a
  // standard-14 face when the family is one; else Helvetica, marked
  // degraded. Never fails.
  //
  // One request (family, weight, italic) resolves ONCE per map, the first
  // time, over |text|: the layout primes every request with all the
  // characters styled with it (C note §1.3), so every later call for the
  // same request — per grapheme, at a break, for the /DA font — answers the
  // same entry. A face the document supplies (the pinned /DA font of a
  // plain box, or a program embedded under that family) is the request's
  // face only when it maps every base character of |text|; otherwise the
  // next rung takes over for the whole request, so a subset never draws
  // glyph 0 for the characters it lacks. Registered and standard faces keep
  // the layout's per-glyph fallback (rung 4) for their own gaps.
  //
  // A |program| (a document program's object number) is the face exactly,
  // before every rung: the writer chose it by the name the font list gives
  // it, which the family can't tell from another program that describes
  // itself alike. Like a registered face it keeps the per-glyph fallback for
  // its gaps. A program that can't author text leaves the family to decide.
  int ResolveRichFace(const WideString& family,
                      int weight,
                      bool italic,
                      WideStringView text = WideStringView(),
                      uint32_t program = 0);
  // The key ResolveRichFace caches by: what the layout groups text with.
  static ByteString FaceRequestKey(const WideString& family,
                                   int weight,
                                   bool italic,
                                   uint32_t program = 0);
  // Does |entry| map every base character of |text|? Joiners and variation
  // selectors are exempt, as in the layout. Empty text is covered.
  bool CoversText(int entry, WideStringView text);
  // Regenerating a box whose /DA already names its body font: that entry IS
  // the body face. Resolution must not re-derive it from the family (a
  // registered font's family round-trips through /DR as a PostScript or
  // subset name), so the rich layout keeps naming the /DA alias, exactly as
  // CPVT always did. A pinned face wins over every resolution step.
  void PinRichFace(const WideString& family, int weight, bool italic, int entry);
  // The first registered fallback font, in the order for the style
  // (CFX_FontRegistry::GetFallbackOrder()), that has every character of
  // |grapheme|; -1 when none does or fallbacks are not allowed.
  int FindRichFallback(WideStringView grapheme, int weight, bool italic);
  // The standard face that stands in for the face |face_entry| draws (its
  // own standard family, Arial being Helvetica, else Helvetica, in its weight
  // and italic), when it has every character of |grapheme|: so Latin always
  // has a font, whatever the face lacks. -1 when it doesn't have them, or is
  // the face itself. Added as an entry only when it has them.
  int FindStandardFallback(int face_entry, WideStringView grapheme);
  // The registered last-resort font (CFX_FontRegistry::GetLastResortFont()),
  // which draws a grapheme no font has as its box; -1 when there is none or
  // fallbacks are not allowed.
  int FindLastResort();
  RichFace GetRichFace(int entry) const;
  // The glyph of |entry| for a scalar; 0 when the face lacks it. For a
  // standard-14 face this is the charcode (one glyph per character).
  uint32_t RichGlyphFor(int entry, uint32_t unicode);
  // Records that the appearance draws |gid| of |entry| for |unicode| (the
  // first mapping per code wins, C note §1.4) and returns the charcode the
  // appearance writes: the CID under Identity-H, the code for standard 14.
  // |*shared| is set when the code already stood for a different scalar.
  uint16_t EncodeRichGlyph(int entry,
                           uint32_t gid,
                           uint32_t unicode,
                           bool* shared);

  // The /DA font of an appearance the rich writer authors. Choose reads the
  // document and picks the /DR key the DA string should name for |entry|
  // (an existing key for the same face when there is one); Set makes the
  // entry the /DA font under that key, so Publish installs its /DR entry
  // (a registered alias is reserved then, C note §6).
  ByteString ChooseDefaultAppearanceAlias(int entry) const;
  void SetDefaultAppearanceEntry(int entry, const ByteString& alias);
  int GetDefaultAppearanceEntry() const { return da_entry_; }

  // Makes the /DA entry a program already in the document, under the alias
  // the /DA string names: what a /DA font a session reserved for a document
  // program draws with before its /DR entry exists. False, and the entry
  // stays as it was, when the program can't author text (see
  // FindDocumentProgram()).
  bool UseDocumentProgramForDefault(
      RetainPtr<CPDF_Stream> program,
      const ByteString& base_font_name,
      const CPDF_AnnotFontSubset::FaceIdentity& identity);

  // What an entry is, for a resolver read: where its program comes from and
  // which one it is.
  struct EntryFacts {
    Source source = Source::kStandard14;
    CFX_FontRegistry::FontId registered_font_id =
        CFX_FontRegistry::kInvalidFontId;
    // kDocumentProgram's stream, and kDocumentFontDict's when it embeds one.
    uint32_t program_objnum = 0;
    // kDocumentFontDict's dictionary, which says how its program is read.
    RetainPtr<const CPDF_Dictionary> font_dict;
    // kStandard14: the standard name; else the font's /BaseFont.
    ByteString base_font_name;
    // The face it draws: its family, weight and italic.
    WideString family;
    int weight = 400;
    bool italic = false;
    bool degraded = false;
  };
  EntryFacts DescribeEntry(int entry) const;

  // A grapheme drawn with no font that has it, for the write's report
  // (CPDF_DocumentFonts::NoteMissingCharacter()).
  void NoteMissingCharacter(const WideString& grapheme);

  // The font |font_index| lays out with (for a registered font or a
  // document program, a composite font over its program); null out of
  // range.
  RetainPtr<CPDF_Font> GetPDFFont(int32_t font_index);
  // The resource name the appearance draws |font_index| with. Naming it
  // makes its resource part of the appearance.
  ByteString GetPDFFontAlias(int32_t font_index);

 private:
  struct FontEntry {
    FontEntry();
    FontEntry(FontEntry&& that) noexcept;
    FontEntry& operator=(FontEntry&& that) noexcept;
    ~FontEntry();

    RetainPtr<CPDF_Font> font;
    ByteString alias;
    bool named = false;  // the appearance names this alias (GetPDFFontAlias)
    Source source = Source::kDocumentFontDict;
    CFX_FontRegistry::FontId registered_font_id =
        CFX_FontRegistry::kInvalidFontId;
    std::map<uint32_t, uint32_t> glyph_to_unicode;
    // kDocumentProgram: the program loaded over the existing stream's bytes.
    std::unique_ptr<CFX_Font> program;
    RetainPtr<CPDF_StreamAcc> program_data;
    RetainPtr<CPDF_Stream> program_stream;
    ByteString base_font_name;
    CPDF_AnnotFontSubset::FaceIdentity identity;
    // Rich text: metrics in em and the CID mapping of the program.
    float ascent = 0.83f;
    float descent = 0.17f;
    bool degraded = false;
    std::unique_ptr<CPDF_AnnotFontSubset::GlyphIdentity> glyph_identity;
  };

  ByteString AllocateAppearanceAlias(const ByteString& preferred) const;
  CPDF_AnnotFontSubset::Embedding EmbeddingForRegisteredFonts() const;
  void InstallDrEntry(const ByteString& alias,
                      const CPDF_Dictionary* font_dict);
  void InstallDefaultAppearanceDrEntry(const CPDF_Dictionary* published);
  void ReleaseLayoutFonts();
  RetainPtr<CPDF_Font> CreateRegisteredLayoutFont(
      CFX_FontRegistry::FontId font_id);
  int32_t FindExistingRegisteredFont(CFX_FontRegistry::FontId font_id) const;
  int32_t AddRegisteredFallbackFont(CFX_FontRegistry::FontId font_id);
  // The entry drawing with a registered font, added when it is the first.
  int EntryForRegisteredFont(CFX_FontRegistry::FontId font_id);
  int ResolveRichFaceUncached(const WideString& family,
                              int weight,
                              bool italic,
                              WideStringView text,
                              uint32_t program);
  // The entry drawing with the document program |objnum|, added when it is
  // the first; -1 when the walk didn't find it or it can't author text.
  int EntryForDocumentProgram(uint32_t objnum);
  // The best-styled document program under |family| that is eligible and
  // covers |text|; -1 when none is.
  int FindDocumentProgram(const WideString& family,
                          int weight,
                          bool italic,
                          WideStringView text);
  int AddDocumentProgram(RetainPtr<CPDF_Stream> stream,
                         const ByteString& base_font_name,
                         const CPDF_AnnotFontSubset::FaceIdentity& identity);
  // The entry for a document program, when it can author text: an sfnt that
  // loads, has glyphs and a Unicode cmap, and whose licence allows editing.
  // Its layout font is what CPVT reads widths and charcodes from.
  std::optional<FontEntry> MakeDocumentProgramEntry(
      RetainPtr<CPDF_Stream> stream,
      const ByteString& base_font_name,
      const CPDF_AnnotFontSubset::FaceIdentity& identity);
  int AddStandardFont(const ByteString& base_font_name);
  // A standard font as AddStandardFont() writes it (Type1, WinAnsi but for
  // the symbolic two), not yet an entry; null without a document.
  RetainPtr<CPDF_Font> NewStandardFont(const ByteString& base_font_name);
  const CPDF_AnnotFontSubset::GlyphIdentity* GlyphIdentityOf(FontEntry* entry);

  UnownedPtr<CPDF_Document> const doc_;
  const bool allow_registered_fallbacks_;
  const bool install_dr_entry_;
  const Owner owner_;
  int da_entry_ = 0;
  // The scratch holders of the layout fonts' streams. Declared before
  // |fonts_| so they are destroyed after it: the fonts' dictionaries
  // reference streams in them.
  std::vector<std::unique_ptr<CPDF_IndirectObjectHolder>> layout_scratch_;
  std::vector<RetainPtr<CPDF_Dictionary>> ephemeral_font_dicts_;
  struct PinnedFace {
    WideString family;
    int weight;
    bool italic;
    int entry;
  };
  std::vector<PinnedFace> pinned_faces_;
  std::map<ByteString, int> resolved_faces_;  // FaceRequestKey -> entry
  // The standard fonts FindStandardFallback() asked about, by /BaseFont: a
  // font is an entry only once it draws something.
  std::map<ByteString, RetainPtr<CPDF_Font>> standard_fallback_probes_;
  std::vector<FontEntry> fonts_;
};

#endif  // CORE_FPDFDOC_CPDF_ANNOTFONTMAP_H_
