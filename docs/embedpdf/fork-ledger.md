# EmbedPDF fork ledger

This fork changes PDFium in ways upstream doesn't know about. This file lists those changes as
rules: what must stay true, why, where it lives, what guards it, and what to do when upstream
changes the same code.

Every change we make inside an upstream file names its rule, in a comment inside or just above the
change:

```cpp
// EmbedPDF(layer-door): <why this line is here>
```

- `scripts/embedpdf-runtime/check-fork-tags.py` lists changes that don't name a rule, or name one
  this file doesn't have.
- Files that exist only in the fork (`epdf_*`, `cpdf_layer_*`, ...) are ours as a whole and carry
  no tags.
- A merge conflict shows code, not commit messages. When a conflict block carries a tag, read its
  rule here before resolving it, and keep the rule while taking upstream's change.
- Rules change only with review. A sync never edits this file on its own.

Status: **draft** (Oct 12 2026), written from the fork's commits, its `EmbedPDF:` comments and the
platform plans. Rules come first; their "Guarded by" lines will grow as the safety net of the
upstream-sync plan lands (layer mode, the globals inventory).

---

## Layer and transactions

### layer-door
**Rule.** On a layer document, a write to an existing indirect object goes through
`GetMutableIndirectObject`, which first copies a base object up into the layer (`PromoteFromBase`,
`CloneForHolder`). A mutable handle copies on its first actual write, not when it is taken.
**Why.** Base objects are frozen and shared by every session on the same file. A write to one
changes every session's document and every later save.
**Where.** `CPDF_LayerDocument::GetMutableIndirectObject`, `PromoteFromBase`, the
`CloneForHolder` family on the object classes, stream bytes shared through `CFX_SharedBytes`.
**Guarded by.** `cpdf_layer_document_unittest.cpp`, `cpdf_layer_transaction_unittest.cpp`;
layer mode (`testing/tools/run_layer_mode.py`), which runs upstream's tests over a frozen base.
**When upstream touches this.** New code that writes an object it didn't create or get from the
door: route it through the door, or open its owner. A new `Clone` variant needs a `CloneForHolder`
twin.

### write-generation
**Rule.** Every stored object carries the generation that may write it
(`CPDF_Object::write_generation_`), and every mutator asserts `DCHECK_PDF_WRITABLE`. A frozen
base object is never writable; inside a transaction only that transaction's objects are.
**Why.** It catches writes that bypass the door, in debug builds and in CI.
**Where.** `cpdf_write_generation.{h,cpp}`, `CPDF_Object::IsWritable`, the `DCHECK_PDF_WRITABLE`
lines in the mutators of every object class.
**Guarded by.** The `EXPECT_DEATH(..., "IsWritable")` cases in
`cpdf_layer_transaction_unittest.cpp`.
**When upstream touches this.** A new mutator on an object class gets `DCHECK_PDF_WRITABLE(this)`.
Never drop one while resolving a conflict: nothing else notices.

### layer-transaction
**Rule.** A layer edit runs inside a transaction. Reads look down (transaction, layer, base),
writes land in the transaction, commit moves versions down and abort drops them. Saving inside a
transaction is refused.
**Why.** An engine action is all or nothing, without copying or undoing anything.
**Where.** `cpdf_layer_transaction.h`, `CPDF_LayerDocument`, `EPDFLayer_BeginTransaction` and
friends, `ForgetDerivedDataOf`.
**Guarded by.** `cpdf_layer_transaction_unittest.cpp`, `epdf_transaction_embeddertest.cpp`.
**When upstream touches this.** A new cache of derived data (fonts, colour spaces, images) must
forget dropped versions at commit and abort.

### layer-seam
**Rule.** Upstream methods we made `virtual` or `protected` so `CPDF_LayerDocument` and
`CPDF_BaseDocument` can override them: the document's root, info and page dictionary getters, its
page list storage, the indirect object holder, the document's page and render data.
**Why.** The layer steps in at these seams instead of changing every caller.
**Where.** `cpdf_document.{h,cpp}`, `cpdf_indirect_object_holder.h`, `cpdf_docpagedata.{h,cpp}`,
`cpdf_docrenderdata.{h,cpp}`.
**Guarded by.** The build: an `override` fails when its seam disappears. The layer tests.
**When upstream touches this.** Keep the seam when upstream renames or splits a method. A new
upstream accessor to the same state needs the same seam.

### view-scope
**Rule.** A base document resolves references through the current `CPDF_DocumentViewScope`: the
effective view (the base as a layer sees it) or the frozen base. Read entry points open a scope.
`EPDFPage_ApplyRedactions` holds the page's view while selecting marks and applying their regions.
**Why.** One frozen base serves many layers, and a reference must resolve to the version this
layer sees.
**Where.** `cpdf_document_view_scope.{h,cpp}`, `CPDF_BaseDocument`, read entry points in
`fpdfsdk/`. Every function in `epdf_annot.cpp` opens one before it walks the document's objects.
**Guarded by.** `cpdf_base_document_unittest.cpp`, `cpdf_layer_document_unittest.cpp`,
`EPDFAnnotEmbedderTest.ReadsResolveThroughTheLayer`,
`EPDFPageLabelsEmbedderTest.WritesInALayerTransaction` (`FPDF_GetPageLabel`),
`EPDFRedactEmbedderTest.MovedMarkRedactsItsNewPositionInTheSavedLayer`.
**When upstream touches this.** A new entry point that walks objects beyond its own page opens a
scope, whether it reads or writes: `FPDFPage_Flatten()` writes one page but reads every page's
`/Annots`. Without a scope, a base page with layer `/Annots` crashes the view detector.

### overlay-epoch
**Rule.** Anything that caches an object pointer, or something derived from one, re-reads it when
the document's `GetOverlayEpoch()` moves: page and form dictionaries, resources, images, annotation
contexts.
**Why.** The layer swaps object versions underneath long-lived holders; a stale pointer reads the
old version.
**Where.** `CPDF_PageObjectHolder`, `CPDF_Page`, `CPDF_Form`, `CPDF_AnnotContext`, `CPDF_Image`,
`CPDF_DocPageData`.
**Guarded by.** `epdf_transaction_embeddertest.cpp`.
**When upstream touches this.** A new field that caches an object pointer needs an epoch check. The
epoch moves only inside a transaction, so a test must open one to reproduce a bug.

### holder-readback
**Rule.** Code that sets a cached holder field (page or form `/Resources`) names the new value
first and never reads it back through a getter that re-resolves.
**Why.** On a layer, `CPDF_Page::GetResources()` re-reads `/Resources` whenever the epoch moved;
reading back right after setting returned null (wasm `unreachable`, native SIGSEGV, Oct 7 2026).
**Where.** `CPDF_PageContentGenerator::RealizeResource`.
**Guarded by.** `EPDFRedactEmbedderTest.AppliesOnAPageWithoutContentsOrResources`.
**When upstream touches this.** New code that sets resources and then calls `GetResources()`.

### reads-dont-write
**Rule.** Read paths (rendering, text, forms, name trees, links, annotation lists, page lookup)
use const accessors, never a mutable getter. A missing appearance is drawn from memory, never
saved.
**Why.** On a layer, a mutable getter promotes objects: the layer grows, the session reports unsaved
edits, and the copy happens outside any transaction. On a frozen base it writes shared state.
**Where.** Const walks in the content parser, `cpdf_interactiveform.cpp`, `cpdf_nametree.cpp`
(`CreateForReading`), `cpdf_linklist.cpp` and `cpdf_annotlist.cpp`; in-memory appearances in
`cpdf_annot.cpp`, and where one draws (`EPDFAnnot_GetDrawingRect` in `epdf_annot.cpp`). Writes
that read first: the field pruning in `fpdf_flatten.cpp` compares fields read const and takes an
array mutable only when an entry goes.
**Guarded by.** `cpdf_read_only_graph_guard_unittest.cpp`,
`EPDFAnnotEmbedderTest.DrawingARedactionMarkWithoutAppearanceWritesNone`,
`EPDFAnnotEmbedderTest.AskingWhereAMarkDrawsLeavesALayerAlone`,
`EPDFStampResizeEmbedderTest.ADrawingFromALayersPageLeavesTheLayerAlone`; layer mode's list of
tests that write (`testing/embedpdf_layer_mode_writers.txt`): a test that only reads must leave
nothing in a layer.
**When upstream touches this.** A new read path that calls `GetMutable*` or the appearance
generator: switch it to const access.

### annot-identity
**Rule.** An annotation keeps one identity: its object number or, for an inline annotation, its
page and birth index. Promoting a page's inline annotations records their births; a handle is
valid while its annotation is in its page's `/Annots`.
**Why.** The engine addresses annotations across edits, saves and reopening.
**Where.** `CPDF_LayerDocument::PromotePageAnnots`, `CPDF_AnnotContext`, `EPDFLayer_GetBirth*`.
**Guarded by.** `epdf_annot_identity_embeddertest.cpp`, `epdf_annot_raw_embeddertest.cpp`.
**When upstream touches this.** Annotation removal and reordering keep going through our raw paths;
promote before any structural write.

### chosen-object-numbers
**Rule.** A layer edit may write an object at a number the caller chose. A number is never reused,
and the last object number only rises.
**Why.** Optimistic edits name objects before the engine applies them.
**Where.** `CPDF_LayerDocument::RaiseLastObjectNumber`, `CanAddIndirectObjectAt`,
`AddIndirectObjectAt`, the explicit-number APIs in `fpdf_editpage.cpp`, the page numbers
`CPDF_PageExporter::ExportPages` takes for `EPDFDoc_ImportPages`.
**Guarded by.** `epdf_object_number_embeddertest.cpp`,
`EPDFPpoEmbedderTest.CopiesTakeTheChosenNumbers`.
**When upstream touches this.** The object number allocator: keep the free-number check. The page
exporter: keep creating each page at its chosen number.

### layer-open
**Rule.** A layer opens over a base file plus a saved delta: the parser reads the base bytes
followed by the delta.
**Why.** A session's edits persist as a small delta next to an unchanged original.
**Where.** `CPDF_Parser`, `CPDF_SyntaxParser`, `CPDF_ReadValidator`, delta ingest in
`CPDF_LayerDocument`.
**Guarded by.** `cpdf_layer_document_unittest.cpp`.
**When upstream touches this.** Parser offsets and cross-reference reading.

## Saving

### layer-save
**Rule.** Saving a layer writes only objects changed since load, skips empty revisions, shares
file-backed stream bytes and appends. It never null-replaces base pages, and collects objects
through the layer's view.
**Why.** Deltas stay small and the original file stays byte-identical.
**Where.** `CPDF_Creator` (skip-unchanged, append-only), `object_tree_traversal_util.cpp`
(`kEffectiveDocument`), page deletion in `cpdf_document.cpp`.
**Guarded by.** `cpdf_creator_unittest.cpp`, the independent save checker
(`testing/tools/check_saved_pdfs.py`).
**When upstream touches this.** Incremental save logic in the creator.

### save-generations
**Rule.** Writers carry a `CPDF_WriteContext`. References, cross-reference entries and encryption
keep each object's generation number.
**Why.** Renumbering generations breaks references in incremental saves of files that use non-zero
generations.
**Where.** `CPDF_WriteContext`, `CPDF_Object::WriteTo` and its overrides, `CPDF_Creator`,
`CPDF_Encryptor`.
**Guarded by.** `cpdf_creator_unittest.cpp`, the save checker.
**When upstream touches this.** Any change to a `WriteTo` signature.

### save-traversal
**Rule.** A save picks one trailer and root, walks live objects with a bounded reference index,
and reads objects through `CPDF_SaveObjectReader` and a byte-budgeted object stream cache, without
filling the live document's caches.
**Why.** Full rewrites of large files kept every object parsed in memory, and stale cross-reference
and encryption objects leaked into saves.
**Where.** `cpdf_save_trailer`, `cpdf_reference_index`, `cpdf_save_object_reader`,
`cpdf_object_stream_cache`, `CPDF_Parser::ParseIndirectObjectForSave`, and
`ByteStringPool::Clear()`: the save reader empties its own pool between objects. Upstream removed
`Clear()` as unused; we put it back.
**Guarded by.** `cpdf_save_trailer_unittest.cpp`, `cpdf_reference_index_unittest.cpp`,
`cpdf_object_stream_cache_unittest.cpp`.
**When upstream touches this.** The creator's traversal and the parser's object stream access.

### complete-xref
**Rule.** A full save's cross-reference table is one subsection, from object 0 through the last
number it writes. A number no written object holds is a free entry with generation 0; entry 0
heads the list of free entries, each links to the next higher one, and the last links back to 0.
Object numbers are never changed to close the holes.
**Why.** ISO 32000-1 7.5.4: a file that was never updated has one subsection, numbered from 0.
Editing sessions reserve numbers they may not use, and upstream gave the numbers between runs of
written objects no entry at all. Acrobat can't judge a later revision's changes against such a
table, so a signature over a rewritten file read as indeterminate after any edit
(`HasSparseXref`). Object numbers are the engine's identities.
**Where.** `CPDF_Creator::WriteDoc_Stage3`, the `kWriteXrefsNotIncremental81` stage.
**Guarded by.** `EPDFObjectNumberEmbedderTest.FullSaveListsUnusedNumbersAsFree`.
**When upstream touches this.** The full save's cross-reference writer: keep the one subsection
and the free list. Update sections (incremental saves) stay sparse.

### save-security
**Rule.** Pending encryption settings belong to the document, not to a global. AES-256 encryption
and password probing are ours. The file key, the `/U` and `/O` salts, every AES IV and every new
half of the trailer's `/ID` come from `EPDF_FillSecureRandom`: the embedder's source when it set one
(`FPDF_SetEntropySource`) and it succeeds, else the operating system's secure random source, never
`FX_Random`'s generator or `rand()`. When both fail, `EPDF_SetEncryption` or the save fails.
In WebAssembly the source is the host's `crypto.getRandomValues`, reached through our own bridge
that reports failure where Emscripten's `getentropy` aborts the module. On Android it is
`arc4random_buf`, as on Apple: bionic has it at every API level, `getrandom` only from API 28.
**Why.** Saves on different threads must not share pending security state. `FX_Random` is a
Mersenne Twister with a 32-bit seed (time, pid and a stack address outside Windows): the public
salts give the seed away, and with it a file key, without the password. A new `/ID` half is what
keeps a signed revision's digest from confirming a guess at the document (see `signatures`). An
abort skips the save's cleanup and ends in an exception instead of a failed save. An embedder that
sets a source chose it, and gets the bytes the exported function says it gets (Bob, Dec 20 2026,
S23).
**Where.** `CPDF_Document` pending security, `fpdf_save.cpp`, `cpdf_security_handler.cpp`,
`cpdf_crypto_handler.cpp`, `CPDF_Encryptor` and its callers in `cpdf_string.cpp` and
`cpdf_stream.cpp`, `CPDF_Creator::InitID` (`AppendNewIDHalf`),
`core/fxcrt/epdf_secure_random.{h,cpp}`, `FX_Random::FillFromEntropySource`, the note on
`FPDF_SetEntropySource` in `public/fpdfview.h`.
**Guarded by.** Encrypted save embedder tests (`EncryptedSavesShareNoKeyOrSalts`),
`epdf_secure_random_unittest.cpp` (the source first, the system when it fails), upstream's
`FPDFViewEmbedderTest.SetEntropySource`; the thread soak's encrypted save. On iOS and Android,
`run-target.sh` in the release workflow: two saves of a new document get different random `/ID`s,
in a simulator and an emulator. No fork suite runs WebAssembly, so nothing here covers the
bridge.
**When upstream touches this.** The security handler and the save paths. New key, salt or IV bytes
use `EPDF_FillSecureRandom` and fail when it fails. Two upstream draws still use `FX_Random`, and
neither is secret: the `/Perms` filler bytes (encrypted under the file key) and the R≥5 branch of
`OnCreate` (the creator calls `OnCreate` only for R2 and R3).

## Content and pages

### faithful-content-rewrite
**Rule.** Regenerating a page's or form's content writes back what the parser read: colour spaces
by their names, the matrix a form's content starts at, soft-mask matrices, Type3 glyphs, `TJ`
arrays, a form XObject's own resource names. A change to existing content writes every stream
again, and each stands alone (`q ... Q`, no `cm` outside it): where the content was cut into
streams makes no difference.
**Why.** Redaction and editing rewrite content, and anything the writer drops shows up far from the
edit (embedpdf/runtime#58, #59). Upstream writes only the streams that changed and gives each next
stream its CTM with a `cm` whose matrix product is the wrong way round. On a page cut into streams
inside `q ... cm ... Q`, as "Microsoft: Print To PDF" writes them, a redaction moved everything
from the third stream on.
**Where.** `CPDF_PageContentGenerator`, `CPDF_PageContentManager`, `CPDF_StreamContentParser`,
`CPDF_ColorState`, `CPDF_Type3Font`, `CPDF_PageObjectHolder::ForgetStreamCTMs`.
**Guarded by.** `epdf_content_rewrite_embeddertest.cpp` (`WhereContentIsCutIntoStreamsChangesNothing`
runs every case page again with its content cut into streams), `cpdf_contentnames_unittest.cpp`.
**When upstream touches this.** The content generator, and what the parser records about state.
The fork never reaches upstream's `cm` between streams: a pass appends a stream or writes them all.
If upstream corrects or moves it, a rewrite of every stream still forgets the stream CTMs first.

### redaction
**Rule.** Redaction removes text, paths, images and marked content under its regions, and draws
its overlays from one builder.
**Why.** A redaction must remove the content, not hide it.
**Where.** `cpdf_text_redactor`, `cpdf_path_redactor`, `cpdf_redaction_mark_sanitizer`, hooks in
the content generator and parser.
**Guarded by.** `epdf_redact_embeddertest.cpp`, `cpdf_text_redactor_unittest.cpp`,
`cpdf_path_redactor_unittest.cpp`.
**When upstream touches this.** Content generation and text objects.

### page-residency
**Rule.** A parsed page or form records the stream versions it was parsed from and its memory
size. Nested forms parse in their own later stage.
**Why.** The engine keeps pages loaded across edits, and must know when one is stale and what it
costs.
**Where.** `cpdf_contentversions`, `cpdf_parsedsize`, `CPDF_ContentParser`, `CPDF_Form`,
`CPDF_Page`.
**Guarded by.** `epdf_page_residency_embeddertest.cpp`.
**When upstream touches this.** Page and form parsing stages.

### rotation-override
**Rule.** A page can carry a rotation override (`CPDF_Page::SetRotationOverride`) that replaces
`/Rotate` for its size, matrix and rendering. `GetOriginalRotation()` still reads the dictionary,
and the page dictionary is never written.
**Why.** The engine loads pages normalized (rotation 0) to work in unrotated page space, and
reports the page's own rotation separately.
**Where.** `CPDF_Page::GetPageRotation`, `GetOriginalRotation`, `SetRotationOverride`; the callers
are `EPDF_LoadPageNormalized` and the normalized sliced load in `fpdf_view.cpp`.
**Guarded by.** None yet: the sliced-load tests only load with `normalized=false`. A normalized-load
embedder test is missing.
**When upstream touches this.** `GetPageRotation` or `UpdateDimensions`: keep the override check,
and keep `GetOriginalRotation` reading the dictionary.

### sliced-load
**Rule.** Page and form content decode and parse in slices that can pause between steps. A read
API finishes an in-progress load before it returns page data.
**Why.** A long stream must not block a worker, and a half-built page must never be visible.
**Where.** `CPDF_ContentParser`, `CPDF_StreamAcc`, incremental Flate in `flatemodule.cpp`,
`epdf_budget_pause.h`.
**Guarded by.** `epdf_sliced_load_embeddertest.cpp`.
**When upstream touches this.** The content parser's stages and stream decoding.

### sliced-render
**Rule.** A page render can stop between slices and be cancelled.
**Why.** Large renders must not block a worker, and a cancelled render must stop.
**Where.** `CPDF_ProgressiveRenderer`, `CPDF_RenderStatus`, `EPDF_RenderPageBitmapWithMatrix_Start`.
**Guarded by.** The slicing tests in `epdf_view_embeddertest.cpp`.
**When upstream touches this.** The progressive renderer.

### decoded-image-store
**Rule.** Decoded images can outlive a page load in a per-instance store, consulted only where a
page's image cache would decode. Renders stay byte-identical.
**Why.** Heavy images decoded again on every page load cost seconds.
**Where.** `cpdf_decodedimagestore`, `CPDF_PageImageCache`, `CPDF_DIB`.
**Guarded by.** The decoded-image tests in `epdf_view_embeddertest.cpp`.
**When upstream touches this.** The page image cache and image decoding.

### render-speedup
**Rule.** Our render and parse speed-ups keep output byte-identical: reused AGG path storage,
shared path geometry, paths built from batched points while parsing, skipping runs of objects
outside the clip, dedicated stretch loops. Each render speed-up has a `...ForTesting` switch so
tests compare off and on.
**Why.** Vector-heavy pages parse and render much faster.
**Where.** `cfx_agg_devicedriver.cpp`, `cstretchengine.cpp`, `cpdf_pageobjectholder.cpp`,
`cpdf_streamcontentparser.cpp`, `cpdf_progressiverenderer.cpp`, `cpdf_renderstatus.cpp`,
`agg_rasterizer_scanline_aa.h`.
**Guarded by.** The off/on tile comparisons in the embedder tests.
**When upstream touches this.** Rendering code. Re-run the off/on comparisons: a pixel difference
is a bug.

### lean-page-objects
**Rule.** The original bounds and matrix live only on text and image objects, and paths share one
matrix.
**Why.** Memory: a CAD drawing of six million strokes needs 192 MiB less heap.
**Where.** `cpdf_pageobject.h`, `cpdf_pathobject`, `cpdf_textobject`, `cpdf_imageobject`.
**Guarded by.** The rotated-bounds and image-matrix tests.
**When upstream touches this.** Page object fields.

### own-appearance-generator
**Rule.** Our appearance generator is `CPDF_AppearanceGenerator`
(`core/fpdfdoc/cpdf_appearancegenerator.{h,cpp}`, with one
`cpdf_appearancegenerator_<family>.cpp` per family and what they share in
`cpdf_appearancegenerator_internal.h`). None of our code calls upstream's `CPDF_GenerateAP`, and
upstream's `core/fpdfdoc/cpdf_generateap.{h,cpp}` stay byte-identical to upstream, compiled and
unused. An annotation's border is read in one place, `fpdfdoc::ReadAnnotBorder`, as ISO 32000-1
12.5.2 says: its `/BS`, and then `/Border` is not read at all; or else its `/Border`; or else solid
and 1 wide. Every drawer takes its border from that reading, and the `EPDFAnnot_*` border readers
report it. A border setter that changes the border leaves it in a `/BS` of the annotation's own:
a `/Border` is moved into it and removed, and a `/BS` or a `/D` that is an indirect object, which
another annotation may name too, is never written into. A setter that asks for what the border
already states writes nothing, so a `/Border` stays as it is, with the corner radii a `/BS`
cannot hold; a malformed border that only reads as the values is written anew.
**Why.** We rewrote most of the generator: appearances built in memory, rich text, rotation,
measurement, redaction overlays, form fields. Mixed into upstream's file, it was the worst conflict
file. Apart, upstream's file merges cleanly. With one reading of a border, an annotation is drawn
with the border the API reads for it, whichever key holds it.
**Where.** `cpdf_appearancegenerator*` and its unit test; the calls in `cpdf_annot.cpp`,
upstream's `FPDFAnnot_AppendObject` and `FPDFAnnot_SetFontColor` in `fpdf_annot.cpp`,
`epdf_annot.cpp`, `epdf_form.cpp`, `epdf_redact.cpp` and the rich text writer. A push button's
icon (`/MK /I`) is drawn in every layout that shows one. Alone (`/MK /TP 1`, an image field, and
any layout 2 to 6 without a caption) `GenerateIconButtonAP` draws it. With the caption (`/MK /TP`
2 to 6) `GeneratePushButtonFormAP` draws both, and shares the button between them by the rule of
upstream's form filler (`SplitButton`, after `GetPushButtonAppStream` in
`fpdfsdk/cpdfsdk_appstream.cpp`, which stays unchanged), so a button looks the same whichever drew
it. The engine writes layouts 0 and 1 only, a caption or an image field, so layouts 2 to 6 are
met only in buttons other apps made. Either way the icon fit (`/MK /IF`) is read through
upstream's `CPDF_IconFit` and the icon is placed by our own `IconPlacement`, by ISO 32000-2 Table
250: upstream's own placement (`CPDF_IconFit::GetScale` and `GetImageOffset`, used by its form
filler) puts an icon whose fit names no `/A` at the bottom left, where the table's default is the
middle, and reads an icon narrower than one unit as one unit wide. A field's appearance is a new
stream on every redraw, whatever kind the field is: the stream it had may be another widget's or
a picture a push button showed, so it is never written into, and the icon its resources named
goes with it. It also stays as it reads, so a capture taken before the redraw
(`public/epdf_capture.h`) brings the widget back with the appearance it named: an import never
replaces a stream the layer holds. What the old appearance said beyond its drawing is said of the
new one (`NameNormalAppearance`). A new stream takes what the stream it replaces says of any drawing
in it: its layer (`/OC`), its transparency group (`/Group`) and the default colour spaces in its
resources. It takes nothing that is about the old drawing: the rest of that stream's dictionary and
resources is left, so what it named is in no file saved in full afterwards. And a reference under
`/R` or `/D` that named a replaced stream names the new one, whether that entry is one stream or a
dictionary of states, and whatever `/N` is. A rollover or pressed appearance made apart stays.
Every appearance stream a form drawer makes holds `/Resources`, an empty one when its drawing
names nothing (a box, a check box or radio button state): Acrobat fails to check a signature
whose field's appearance has none ("Expected a dict object"). A box an older runtime drew has
none, so `EPDFSig_Prepare` gives the widget it signs a new stream with the same drawing and an
empty `/Resources` (`GiveBoxResources`). A drawing that names a resource keeps its stream: it reads
the name in its page's, and a copy of those would keep what the page later drops, such as the
pixels of a redacted image, in the file.
Before a form drawer replaces an appearance, a
widget whose `/AP` is an indirect object gets a copy of its own (`OwnAppearanceDict`), and
`epdf_annot.cpp` does the same for `/MK` and `/BS` before a setter writes one (`OwnMKForWriting`
and `BorderStyleDictForWrite`, both through `OwnDictEntry`): another annotation may name the same
dictionary. A `/DR` font that an appearance written into the file names, when the file holds it
inline (a dictionary inside `/DR`), gets its object number in
`CPDF_AnnotFontMap::PublishFontResources`. A failed appearance leaves it inline. On success the
form and appearance share the font so Acrobat displays the field. A colour is
set as a new array, never written into the one the entry named, which may be an object another
`/MK` names too. An `/MK` setter that changes nothing writes nothing, and it changes nothing only
when the entry is well formed and reads as the value (three numbers from 0 to 1, a string, an
integer): a malformed entry that reads the same is written anew. An icon is a form XObject
everywhere (`ButtonIconOf`, `MKIconForm`). The border: `cpdf_annot_border.{h,cpp}`, its drawers'
view of it in `cpdf_appearancegenerator_common.cpp` (`GetAnnotBorderStyleInfo`, `GetBorderWidth`,
`GetDashPatternString`), and `ReadStatedBorder` and `BorderStyleDictForWrite` in `epdf_annot.cpp`.
**Guarded by.** `check-fork-tags.py` fails when upstream's files differ from upstream
(`fork-pristine.txt`); `upstream-preview.py` lists new upstream callers of `CPDF_GenerateAP::`, and
upstream's commits to its generator. `epdf_widget_drawing_embeddertest.cpp` for a button's icon;
its `AButtonIsSharedAsTheFormFillerSharesIt` runs upstream's form filler on the same buttons and
compares the two. `CPDFAppearanceGeneratorTest.BorderArrayDrawsAsBorderStyleForEveryKind` draws
every kind that has a border from both keys; the border setters' tests are in
`epdf_annot_embeddertest.cpp` (`ABorderCallThatChangesNothingWritesNothing`,
`ASharedBorderStyleIsNotWrittenInto`). An inline
`/DR` font: `EPDFFormEmbedderTest.AFillMakesAnInlineFormFontAnObject` and
`AnInlineFormFontBecomesAnObjectInATransaction`. The failure path is covered by
`EPDFAnnotEmbedderTest.FailedFreeTextAppearanceKeepsFormFontInline`.
**When upstream touches this.** A commit to `cpdf_generateap.*`: port it to ours or skip it, with
the reason in the sync report. A new upstream caller of `CPDF_GenerateAP::`: route it to ours, or
accept it in the report. A change to what `CPDF_IconFit`'s readers return (`GetScaleMethod`,
`IsProportionalScale`, `GetIconBottomLeftPosition`, `GetFittingBounds`): `IconPlacement` reads the
file through them. A change to how `GetPushButtonAppStream` shares a button: `SplitButton`
follows it, and the comparing test fails until it does. A drawer ported from upstream reads `/BS`
alone, as upstream's form fields do: give it our reading, and a row in that test.

## Text

### text-geometry
**Rule.** Text pages expose each character's geometry (loose and tight boxes, quads, matrix), one
character at a time or a range of characters in one call, and text markup reads oriented quads.
**Why.** Selection and markup on rotated and skewed text. A call per character costs more than the
geometry itself once it crosses into JavaScript, so a range of characters also comes in one call.
**Where.** `CPDF_TextPage`, `fpdf_text.cpp`, `EPDFText_GetCharGeometry`,
`EPDFText_GetPageGeometry`, quad reading in `cpdf_annot.cpp`.
**Guarded by.** `epdf_text_bounds_embeddertest.cpp`, the text embedder tests.
**When upstream touches this.** `CPDF_TextPage` character processing.

### substitute-font-bounds
**Rule.** Glyph bounds of substitute fonts are measured as drawn, including multiple-master design
changes.
**Why.** Text bounds of substituted fonts came out wrong, while renders were right.
**Where.** `cfx_face.cpp`, inside upstream's `PDF_ENABLE_FREETYPE` guards: the scoped variation
calls FreeType.
**Guarded by.** `epdf_text_bounds_embeddertest.cpp`.
**When upstream touches this.** `CFX_Face` metrics, and the FreeType and Fontations branches of
`CFX_Face`.

## Annotations, forms and features

### annot-appearance
**Rule.** Our appearance model: appearance states, box kinds drawn in a frame they measure, dashes,
note icons, canonical drawings, widget rendering, and the hooks into our appearance generator. A
drawing is a picture the document holds once: a form XObject, known by the digest of its canonical
bytes. A stamp's artwork and a mark in a widget each place it with a wrapper of their own, and a
push button's `/MK` names it as an icon, so one drawing serves all three. A drawing is never
written after it is made: placing one only reads it.
**Why.** Annotations look the same in every viewer and survive edits. A picture shown in many
places is in the file once, and a place added after a signature leaves the drawing the signature
covers as it was.
**Where.** `cpdf_annot.cpp`, `cpdf_annotlist.cpp`, `cpdf_annotcontext.cpp`; the drawing calls in
`epdf_annot.cpp` (`EPDFDoc_CanonicalDrawing`, `EPDFDoc_ImportDrawing`, `EPDFDoc_ExportDrawing`,
`EPDFDoc_GetDrawings`, `EPDFAnnot_SetDrawing`, `EPDFAnnot_GetDrawing`, `EPDFAnnot_SetMKIcon`,
`EPDFAnnot_GetMKIcon`) and the wrapper in `epdf_wrapped_appearance.{h,cpp}`.
**Guarded by.** `epdf_appearance_state_embeddertest.cpp`, the annotation embedder tests,
`epdf_widget_drawing_embeddertest.cpp`, and
`EPDFSignatureEmbedderTest.PlacingADrawingAgainLeavesTheSignedRevisionAlone`.
**When upstream touches this.** Annotation drawing and appearance lookup.

### forms-model
**Rule.** The form model works without a form-fill environment: `ResolveCurrentDict`,
`ReconcileWidget`, raw values, explicit normalize, export flags, compact XML.
**Why.** The engine reads and writes forms headless, on layers.
**Where.** `cpdf_interactiveform.cpp`, `cpdf_formcontrol.cpp`, `cpdf_formfield.cpp`, `cfx_xml*`.
**Guarded by.** `epdf_form_embeddertest.cpp`.
**When upstream touches this.** `CPDF_InteractiveForm` and field export.

### actions
**Rule.** A detached, read-only action model, JavaScript scanning through const name trees, and
selective flattening.
**Why.** The engine runs actions itself and flattens without touching other annotations.
**Where.** `fpdf_javascript.cpp`, `epdf_action*.cpp`, `epdf_flatten.cpp`.
**Guarded by.** `epdf_action_embeddertest.cpp`.
**When upstream touches this.** JavaScript and action reading.

### attachments
**Rule.** Attachment extraction streams large and compressed files without loading them whole.
**Why.** Attachments can be hundreds of megabytes.
**Where.** `fpdf_attachment.cpp`, `FlateModule::FlateDecodeToSink`.
**Guarded by.** The attachment embedder tests.
**When upstream touches this.** Attachment APIs and Flate decoding.

### rich-text
**Rule.** Rich-text FreeText layout: parsing, line breaking, shaping, and font resolution.
**Why.** FreeText annotations with mixed styles and scripts.
**Where.** `cpdf_richtext*` (ours), line breaking in `fx_linebreak.cpp` and `fgas_linebreak.h`,
`fx_unicode`.
**Guarded by.** `cpdf_richtextlayout_unittest.cpp`, `cpdf_richtextparser_unittest.cpp`.
**When upstream touches this.** Line breaking and Unicode tables.

### fonts
**Rule.** Registered fonts, fallbacks, subsetting, CID-keyed CFF and font embedding policies. A
standard font (the 14, on an ANSI code page) draws with PDFium's built-in face on every platform,
never a system font. A character the substitute for a font the document does not hold lacks is
drawn in the registered fallback font that has it, at the widths the document gives.
**Why.** Text the user types must render and embed with the right font, and a document must draw
the same in every engine, WebAssembly (which has no system fonts) included.
**Where.** `cfx_fontregistry` (ours), `cpdf_font*`, `cfx_fontmapper.cpp`. Upstream's embedder tests
expect standard fonts from the test fonts, so the embedder test environment turns on
`CFX_FontMapper::SetStandardFontsFromSystemForTesting()`; our tests of the rule turn it off.
A document's fonts, their display programs and the resolver are ours (`cpdf_documentfonts`,
`cpdf_displayprogram`, `cpdf_fontresolver`, `cfx_sfnt`, `cfx_opentypewriter`, `cfx_glyphoutline`,
`cfx_codepointrange`, `cfx_bidiparagraph`). They reach into upstream files at three places:
`CPDF_Document::FontIndex`, the document's hold on its font index; `CPVT_NeedDivision`,
`CPVT_IsOpenStylePunctuation` and `CPVT_IsSpace` in `cpvt_section`, CPVT's own word breaking,
which the rich text layout breaks a field's lines with; and `CFX_Face::LoadUnscaledGlyphOutline`
and `GetMappedCodePointRanges`, defined in our `cfx_glyphoutline.cpp` and `cfx_codepointrange.cpp`.
**Guarded by.** The font embedder tests; `cfx_fontmapper_unittest.cpp` and
`EPDFViewEmbedderTest.StandardFontsDrawWithBuiltInFaces` for standard fonts;
`EPDFAnnotEmbedderTest.RegisteredFallbackFont*` for the page's own text;
`epdf_font_embeddertest.cpp` and `epdf_richtextlayout_embeddertest.cpp` (`FieldMatchesCpvt` for
the line breaks) for a document's fonts and the layout.
**When upstream touches this.** Font loading and mapping. A new upstream test that expects the test
fonts for a standard font passes as it is; one of ours that expects the built-in faces turns the
switch off. Our font code calls FreeType directly (`CFX_Face::GetFsTypeFlags()`, CID-keyed CFF,
the registry), so our builds keep `pdf_enable_freetype` on; a Fontations-only build would need
Skrifa versions of them. When upstream changes CPVT's word breaking, the layout follows on purpose:
a field breaks its lines where upstream's would. A registered fallback font has no
`CFX_SubstFont`, so code that reads one from a font `GetFontFallback()` returns must allow for
null. Keep `font_index_` declared after
`epdf_attachment_` in `CPDF_Document`, so the index goes before the attachment and the parser.

### measurement
**Rule.** Measurement dictionaries and dimension appearances.
**Why.** Measure annotations (distance, area, perimeter).
**Where.** `cpdf_measure` (ours), hooks in annotation code.
**Guarded by.** `cpdf_measure_unittest.cpp`, `epdf_measure_embeddertest.cpp`.
**When upstream touches this.** Annotation drawing.

### signatures
**Rule.** Revisions, signature reading and signing support, and the document security store. A
signing candidate's save always writes a new second half of `/ID` (the changing identifier), from
the secure random source, also where other incremental saves of an encrypted file keep the old one.
**Why.** Digital signatures, and keeping them checkable for years. Only a digest leaves for a
remote key or a timestamp authority; without bytes no one can guess, it confirms a guess at a
document made from a known template.
**Where.** `epdf_signature.cpp`, `epdf_revision_*`, `epdf_dss.cpp` (ours), hooks in the parser and
creator (`CPDF_Creator::RequireNewChangingID`).
**Guarded by.** `epdf_signature_embeddertest.cpp` (`*ChangingIdentifier`),
`epdf_dss_embeddertest.cpp`.
**When upstream touches this.** Parser revision handling and the creator.

### embed-metadata
**Rule.** EmbedPDF metadata stored on annotations and widgets.
**Why.** The engine keeps its own data with an annotation across saves.
**Where.** `cpdf_embed_metadata` (ours), hooks in annotation code.
**Guarded by.** The metadata embedder tests.
**When upstream touches this.** Annotation dictionaries.

### codecs
**Rule.** PNG encoding of page and image bitmaps (`EPDF_PNG_EncodeRGBA`, `public/epdf_png.h`).
**Why.** Thumbnails and exports without a second image library.
**Where.** `pngmodule` (ours), `epdf_png_shim.cpp`.
**Guarded by.** The image export embedder tests.
**When upstream touches this.** `fxcodec`.

## Threads

The contract lives in the embedpdf repo, `docs/conventions/runtime-confinement.md`.

### thread-confined-globals
**Rule.** Every global that PDFium or we own is thread-local (`EPDF_TLS`), atomic, or on the
globals allowlist as a setting written once at start-up.
**Why.** The native server runs PDFium on several threads in one process, each with its own copy of
PDFium's globals.
**Where.** `core/fxcrt/epdf_tls.h`, the `EPDF_TLS` globals, the lcms fixes.
**Guarded by.** The globals inventory (`scripts/embedpdf-runtime/check-globals.py` with
`globals-allowlist.txt`); the ThreadSanitizer soak (`testing/tools/epdf_thread_soak.cpp`).
**When upstream touches this.** A conflict block that contains `EPDF_TLS` is never resolved by
taking upstream's side without putting `EPDF_TLS` back, on the variable renamed or not.

### per-thread-init
**Rule.** Library start-up runs once per thread. A process-wide value it writes must be
thread-local, or identical on every thread and on the allowlist. `EPDF_InitThread` and
`EPDF_ShutdownThread` are counted per thread: the last `EPDF_ShutdownThread` tears PDFium down.
**Why.** `EPDF_InitThread` calls `FPDF_InitLibrary` on every worker thread. Two runtimes on one
thread (two engines in a Node thread) share its PDFium, and each calls the pair.
**Where.** `fpdf_view.cpp` (`FPDF_InitLibrary`), `epdf_threading.cpp`.
**Guarded by.** The thread soak; `EPDFViewEmbedderTest.ThreadLifecycleIsCounted`.
**When upstream touches this.** Anything new in `FPDF_InitLibraryWithConfig` or
`FPDF_DestroyLibrary`.

### no-shared-refcounted-statics
**Rule.** No static `ByteString`, `WideString` or `RetainPtr` that two threads can copy.
**Why.** PDFium's reference counts are plain integers; copying a shared one from two threads is a
race.
**Where.** Everywhere.
**Guarded by.** The thread soak; the globals inventory (`check-globals.py`).
**When upstream touches this.** A new function-local static of those types.

## Tests

### layer-mode
**Rule.** With `EPDF_EMBEDDER_LAYER_MODE=1`, the embedder test harness opens every file as a fresh
layer over a frozen base. Like the engine, it sends the form-fill environment no page events and
doesn't draw with it. A document a test builds in memory goes through the layer too when the test
opens it with `EmbedderTest::OpenDocumentFromMemory()`, or with
`embedpdf_test::LoadMemDocumentForTest()` when it keeps the document itself; a test that writes
into a new document starts from `EmptyPdf()` (`NewTestDocument()` when it keeps the document), since
`CreateEmptyDocument()` and `FPDF_CreateNewDocument()` never make a layer. A test about plain
documents keeps one in layer mode too, and says why.
**Why.** Upstream's embedder tests then run through the layer's read and write paths, so a new
upstream feature is tested on a layer without anyone writing a layer test.
**Where.** `testing/embedpdf_layer_mode.{h,cpp}`, the `EmbedPDF(layer-mode)` hooks in
`testing/embedder_test.{h,cpp}`, `testing/tools/run_layer_mode.py` with
`testing/embedpdf_layer_mode_expectations.txt` and `testing/embedpdf_layer_mode_writers.txt`.
**Guarded by.** `run_layer_mode.py` fails when no test leaves an object in a layer, which is what
happens when a hook stops working.
**When upstream touches this.** `EmbedderTest`'s document opening, page loading and page
rendering: keep the hooks.

## Build

### runtime-exports
**Rule.** `FPDF_EXPORT` exports the public API in every build, not only in component builds. The
iOS and Android libraries export that API and nothing else.
**Why.** The runtime ships PDFium as one library (native shared libraries and wasm) built without
`COMPONENT_BUILD`, and its `FPDF*` and `EPDF*` functions must stay exported. An app loads a phone
library next to its own C++ library and often its own FreeType; whatever else the library exports
(FreeType's `FT_*`, the C++ library, the unwinder, compiler helpers) can clash with them.
**Where.** `public/fpdfview.h`, the `FPDF_EXPORT` block. For iOS and Android, the
`embedpdf_c_api_exports` config in `patches/embedpdf-runtime/shared-library.patch` and the lists in
`patches/embedpdf-runtime/exports/`, which name the API by its prefixes (`FPDF`, `EPDF`, `FORM_`,
`FSDK_`). On Android the config replaces `//build`'s default, which exports `JNI_OnLoad` alone. The
desktop and wasm libraries don't use the lists.
**Guarded by.** The runtime build and packaging (`scripts/embedpdf-runtime/`, the
`release-libpdfium.yml` workflow). For iOS and Android, `check-exports.py`, which
`package-target.sh` runs: the library's exports must equal the functions `public/*.h` declares for
that build.
**When upstream touches this.** Keep `FPDF_EXPORT` defined to the export attribute outside
component builds; don't bring back the empty `#else` branch. A public function with a new prefix
needs the prefix in both lists; `check-exports.py` names the function until it has one.

### apple-platforms
**Rule.** What upstream builds for the Mac alone, and PDFium's code asks for on every Apple
platform (`BUILDFLAG(IS_APPLE)`), is built for every Apple platform: its gn condition is
`is_apple`. That is the Apple platform sources and CoreGraphics in `core/fxge`, and CoreFoundation
in `core/fpdfapi/font` and in the library's own frameworks. AppKit stays the Mac's alone.
**Why.** The runtime builds for iOS. There the font and Quartz code compiles in, and the sources
and frameworks behind `is_mac` don't: the library doesn't link.
**Where.** `core/fxge/BUILD.gn`, `core/fpdfapi/font/BUILD.gn`, the `pdfium` target in `BUILD.gn`.
**Guarded by.** `release-libpdfium.yml` builds `ios-arm64` and `ios-sim-arm64` and runs the
simulator library (`run-target.sh`).
**When upstream touches this.** A new `is_mac` source list or framework for code under
`BUILDFLAG(IS_APPLE)`: make it `is_apple`. What only the Mac has (AppKit) stays `is_mac`.

### standalone-gn
**Rule.** `gn gen` runs for Android and iOS in a standalone checkout. `:skia` asks for
`//third_party/expat` only when `pdf_use_skia` is on, `:skia_opts` leaves its optimization to the
`skia_source_set` template, and `testing/test.gni` reads `ios_automatically_manage_certs` only
when `//build` declares it.
**Why.** The redaction's `:redaction_pathops` lives in `skia/BUILD.gn`, so every build loads that
file; upstream loads it only for a Skia build, and its `gn_check` group leaves `//skia` out on
Android. A standalone checkout has no expat (crbug.com/pdfium/1832), and a template's invocation
has no `configs` to take a config out of: either stopped `gn gen` for Android. The root `BUILD.gn`
defines the test targets, so `test.gni`'s iOS branch runs in every iOS `gn gen`, and `//build` no
longer declares that argument.
**Where.** `skia/BUILD.gn` (`:skia`, `:skia_opts`), `testing/test.gni`.
**Guarded by.** `release-libpdfium.yml` builds the four phone targets, `gn gen` first.
**When upstream touches this.** When the standalone DEPS fetches expat, drop the gate. When
upstream fixes `:skia_opts`'s Android block or the certificate check, take theirs.

### rust-free-build
**Rule.** The runtime builds without Rust. `pdfium.gni` doesn't require `enable_rust` or
`enable_rust_cxx`, `sync-deps.sh` doesn't check out the Rust toolchain (`checkout_rust`), and PNG
goes through libpng, which we keep after upstream removed it (`e469786aa`, Dec 14 2026): the
`third_party/libpng` DEPS entry (we roll it ourselves), the `//third_party:png` group, and the
libpng test codec (`testing/png_codec`, used when `enable_rust` is off).
**Why.** Upstream requires Rust since `f9199d7cd` (Dec 11 2026). `//build` has no Rust toolchain
for wasm (`chromium_toolchain_supports_platform = !is_wasm`), and the musl targets build with GCC:
taking the requirement stops `gn gen` for every target. Our PNG encoder (`CPDF_Image::SetPng`,
`EPDF_PNG_EncodeRGBA`) and the test binaries' golden images need a PNG codec. Rust support is a
plan of its own.
**Where.** `pdfium.gni`, `DEPS`, `third_party/BUILD.gn` (`:png`), `testing/png_codec/`,
`scripts/embedpdf-runtime/sync-deps.sh`.
**Guarded by.** `release-libpdfium.yml`: every target runs `gn gen` with `enable_rust` unset.
**When upstream touches this.** A new upstream target that needs Rust in a file our builds load
is gated on `enable_rust`. When another feature we build needs Rust, stop and ask: keeping the C++
code is a growing fork, adopting Rust a project.

### mobile-targets
**Rule.** The iOS and Android libraries (`ios-arm64`, `ios-sim-arm64`, `android-arm64`,
`android-x64`) are shared libraries with Chromium's C++ library linked in, like the desktop ones.
The static iOS targets follow rule static-apple-targets.
They are built for iOS 17 and Android 10 (API level 29) and later, and each of those floors is set
once, in `target-args.sh`. The Android libraries keep `//build`'s 16 KB page alignment and build
on a Linux host only, as `//build` asserts. iOS builds with `use_blink=true` and applies
`mac/build.patch` and `ios/build.patch` to `build/`.
**Why.** An app gets one library with a C API and no C++ library to match. API level 29 is
Chromium's own floor (`default_min_sdk_version`) and the first with native thread-local storage,
which the thread-local globals use. Arm64 devices from Android 15 on can run with 16 KB pages.
iOS 17 is our own choice, below `//build`'s default: no app has asked for an older iOS, and a
floor can be lowered later without breaking an app, but not raised.
`use_blink`: PDFium decodes JPEG with libjpeg_turbo, whose `BUILD.gn` asserts `use_blink`, and
`//build` turns it off for iOS. Besides that, the arg only adds `-Wno-deprecated-declarations` and
picks the test bundles' ICU data file: the library is byte-identical either way. `mac/build.patch`:
its header padding lets packaging rewrite the install name. (Apple libraries link the system
libc++abi since the S23 build roll, as Chromium's do; Chromium's libc++ stays inside.)
`ios/build.patch` takes `{{framework_dirs}}` out of the swift
tool's command: build commit 1bfb3b1e2 put it there for a `gn` change the pinned `gn` doesn't
have, and no iOS `gn gen` runs with it.
**Where.** `scripts/embedpdf-runtime/target-args.sh`, `apply-patches.sh`, `package-target.sh`,
`patches/embedpdf-runtime/ios/build.patch` (made against `build/` with `mac/build.patch` applied).
**Guarded by.** `scripts/embedpdf-runtime/tests/target-args.test.sh`, which holds every target's
gn args, floors included; `check-exports.py` and `check-globals.py` on the built libraries;
`check-android-library.py`, which `package-target.sh` runs on each Android library before it writes
the archive: the library is of its ABI by its ELF header, every LOAD segment is aligned to 16 KB,
it exports no JNI function (`Java_*`, `JNI_OnLoad`, `JNI_OnUnload`), and it needs only libc, libm,
libdl and liblog; `run-target.sh` on each released archive: it links a C program at the archive's
floor, and runs it in an iOS simulator (`ios-sim-arm64`) and in an Android emulator at that API
level (`android-x64`); both rows must run it (`EMBEDPDF_MUST_RUN`).
**When upstream touches this.** Drop `ios/build.patch` once DEPS' `gn_version` includes gn change
29340 (`{{framework_dirs}}` for the swift tool). Drop `use_blink=true` when libjpeg_turbo's assert
goes. A new floor or iOS deployment default in `//build` changes nothing here: the floors are ours.

### static-apple-targets
**Rule.** Beside the shared Apple libraries, four targets build the complete static library
(`obj/libembedpdf.a`) for an app that links PDFium into its own binary: `ios-static-arm64`,
`ios-sim-static-arm64`, `darwin-static-arm64` and `darwin-static-x64`. Each has its shared
target's gn args and patches but two: `pdf_is_complete_lib` stays on, with
`use_custom_libcxx=false`, and `shared-library.patch` isn't applied. The floors are the shared
targets'. The archive leaves to the app's link what a shared library links in itself: the SDK's
C++ library (`-lc++`), CoreFoundation and CoreGraphics, and AppKit on macOS. It carries no privacy
manifest: the app's own gives the reasons for the required-reason APIs it calls, `fstat` and
`stat` (rule required-reason-apis).
**Why.** An app that compiles its own code and PDFium into one binary, such as a Swift package
whose framework is built from Rust or C++ that calls the C API, can't take a shared library: it
would ship a second binary and call across it. Chromium's C++ library lives in its own namespace
(`std::__Cr`) as a separate target that `complete_static_lib` doesn't take into the archive:
built with it, the archive leaves those symbols undefined, and no app can link it. Built with
the SDK's, it needs only what every Apple app already has. `use_clang_modules` follows
`use_custom_libcxx` in `build/config/c++/c++.gni`, so Chromium's libc++ modules go with it.
**Where.** `scripts/embedpdf-runtime/target-args.sh`, `apply-patches.sh`, `package-target.sh`,
`run-target.sh`; the `build` and `apple` jobs of `release-libpdfium.yml`.
**Guarded by.** `tests/target-args.test.sh`: each static target's goldens differ from its shared
target's in those two args. `run-target.sh` in the `apple` job: a C program linked against each
archive at its floor with the SDK's libc++ and the frameworks, linker warnings fatal, and run in
the iOS simulators and on the Mac runner (`darwin-static-x64` under Rosetta);
`ios-static-arm64` is linked only. The writable globals are checked on the shared libraries,
built from the same code: an archive holds objects the shared library's link drops, such as
ICU's, and `check-globals.py` would count their globals too.
**When upstream touches this.** A new framework or system library in the `pdfium` target's
`frameworks` or `libs` on Apple goes into `run-target.sh`'s static link too. If `//build` turns
Chromium's libc++ into something `complete_static_lib` takes in, the static targets can keep the
default.

### wasm-exceptions
**Rule.** `wasm32-eh` is `wasm32` built for WebAssembly's exception handling: the same gn args,
with `patches/embedpdf-runtime/wasm/config-eh.gn` in place of `wasm/config.gn`, which compiles
with `-fwasm-exceptions` and `-sSUPPORT_LONGJMP=wasm`. It builds with emsdk 4.0.0; `wasm32` stays
on 3.1.72. Each wasm target's emsdk is set once, in `emsdk-version.sh`: `build-target.sh` refuses a
wasm build on another one, the release workflow installs it, and the archive's
`BUILD-METADATA.json` names it (`emsdkVersion`).
**Why.** A program whose own code uses WebAssembly exceptions links with `-fwasm-exceptions`.
Rust's standard library for `wasm32-unknown-emscripten` is one: it imports `__cpp_exception` as a
WebAssembly tag. `wasm32` builds PDFium's `setjmp`/`longjmp` (libpng's and libjpeg's error
handling) on emscripten's JavaScript emulation, `SUPPORT_LONGJMP=emscripten`, which em++ refuses
with `-fwasm-exceptions` (`SUPPORT_LONGJMP=emscripten is not compatible with -fwasm-exceptions`);
with `SUPPORT_LONGJMP=wasm` the link stops on `emscripten_longjmp`. Built with
`SUPPORT_LONGJMP=wasm`, PDFium and the program use one mechanism. The archive's objects are in
the legacy encoding, which emsdk 4.0.0 emits; the program's link picks the encoding it ships, and
`-sWASM_LEGACY_EXCEPTIONS=0` there translates to the standard one (`try_table`, `exnref`).
`wasm32` is unchanged for every program that links it today.
**Where.** `scripts/embedpdf-runtime/target-args.sh`, `apply-patches.sh`, `unapply-patches.sh`,
`emsdk-version.sh`, `build-target.sh`, `package-target.sh`, `patches/embedpdf-runtime/wasm/`.
**Guarded by.** `tests/target-args.test.sh`: `wasm32-eh`'s goldens equal `wasm32`'s.
`tests/emsdk-version.test.sh`. `release-libpdfium.yml` builds `wasm32-eh` with its emsdk.
**When upstream touches this.** A change to `wasm/config.gn` goes into `config-eh.gn` too.

### release-contents
**Rule.** A release holds, for each target, the one library as every package for that platform
ships it, with its headers, licences and build arguments (`package-target.sh`'s archive), and a
manifest that lists them. It publishes to no registry and holds no package for a language or a
registry (npm, NuGet, Maven, a Swift package): those are made where they are published, from the
archives. Apple is the one exception in form: an app can't ship a bare dynamic library, so the
release also holds `EmbedPDFRuntime.xcframework.zip`, made from the iOS and macOS archives without
building again. The static Apple archives (rule static-apple-targets) have no slice in it: an app
links the archive itself. At the zip's root is an XCFramework with a slice for iOS devices, one for the iOS
simulator and one for macOS: each a framework named `EmbedPDFRuntime` with every C header of
`public/` in one module, an `Info.plist` at the archive's floor and a privacy manifest. The iOS
slices are flat, with the install name `@rpath/EmbedPDFRuntime.framework/EmbedPDFRuntime`; the
simulator slice is signed ad hoc, the device slice is unsigned. The macOS slice joins
`darwin-arm64` and `darwin-x64` into one universal library, in the versioned layout (`Versions/A`,
with symbolic links at the top, which the zip keeps), with the install name
`@rpath/EmbedPDFRuntime.framework/Versions/A/EmbedPDFRuntime`, signed ad hoc. Its floor is the
darwin archives' `mac_deployment_target`, set once in `target-args.sh` next to the phone floors.
The manifest lists the XCFramework under `xcframework` (url and
SHA-256), apart from `artifacts`. The bundle identifier, the version and the privacy declarations
are set once, at the top of `package-xcframework.sh`. Every file a release lists is of the
manifest's commit, as the file says (an archive's `BUILD-METADATA.json`, each framework's
`EmbedPDFRuntimeCommit`), read by one helper, `release-file-commit.py`; each target has one archive.
**Why.** Packages for languages and registries differ in layout, naming and versioning, and each is
made and published where it is used. Made from one archive per target, they all ship the tested
library, and the checks on it stay here. Swift Package Manager takes a binary target as a zipped
XCFramework (url and checksum, the zip's SHA-256), and Xcode takes it as a framework to drag in.
App Store validation wants dot-separated integer versions and releases are named by commit, so the
version is the commit's UTC date. Apple wants a privacy manifest in every third-party framework,
giving a reason for each required-reason API it calls; it asks for the reasons on iOS, iPadOS,
tvOS, visionOS and watchOS, not macOS, but the macOS library calls the same functions for the same
ends, and its slice says so too. `mac_deployment_target` is also `//build`'s default: stating it
changes no file `gn gen` writes for the darwin targets. A Windows library that imports only
Windows' own DLLs needs no Visual C++ runtime installed next to the app. `artifacts` keeps one key
per target. A release is named by its commit, and its tests ran on that commit's files: the jobs of
a run start at different times and a re-run later still, so a file of another commit would ship
code nothing tested under the release's name.
**Where.** `scripts/embedpdf-runtime/package-xcframework.sh`, `archive-arg.sh`,
`release-file-commit.py`, `write-manifest.sh`, `run-target.sh`, `target-args.sh`,
`testing/tools/epdf_run_target.c` and `epdf_run_target.swift`, and the `upstream-gate`, `apple`,
`run` and `release` jobs of `release-libpdfium.yml`: every job checks out the commit the gate job
checked out.
**Guarded by.** `package-xcframework.sh` in the `apple` job: the archives are of the
checked-out commit; each library's `LC_BUILD_VERSION` matches its `Info.plist` floor (each darwin
library before they are joined, both of the same floor); each slice imports as one module from
Objective-C, C, C++ and Swift (the macOS slice for arm64 and x86_64), and its library calls no
required-reason API the privacy manifest doesn't declare (Apple's C functions, also as a libSystem
variant such as `fstat$INODE64`, the CoreFoundation and Foundation date and capacity keys,
`CFPreferences…`, Objective-C); the simulator and macOS slices' signatures verify.
`run-target.sh` in the `apple` and `run` jobs: a Swift program built against each slice at the
archive's floor, with linker warnings fatal, run in the iOS simulators and on the Mac runner (x86_64
under Rosetta) and linked for devices; on macOS the C program runs against the slice too. In the
Windows rows, before the C program is linked, the archive's DLL must be for the row's machine and
import only kernel32, user32, gdi32, advapi32 and bcrypt, read with the `llvm-objdump` that comes
with the runner's clang. The C program then runs if the machine's CPU, as `IsWow64Process2` gives
it, is the row's: asked another way, an emulated process gets the emulated CPU. Every row but
`ios-arm64` and `android-arm64` sets `EMBEDPDF_MUST_RUN`, so a runner that can't run its target
fails the row.
`write-manifest.sh` writes no manifest without the XCFramework, nor with a file of another commit
or a second archive of a target (`tests/write-manifest.test.py`, in the release gate).
**When upstream touches this.** A new public header joins the module: the umbrella header lists
every `public/*.h`. When packaging stops on a required-reason symbol, find the code that uses it
and what for, and add the reason to the privacy manifest (review). When the Windows check stops on
a new import, find what brings it in; a DLL that ships with every Windows the library supports can
join the list (review).

### required-reason-apis
**Rule.** Code the Apple libraries run calls one of Apple's required-reason APIs only where a reason
in the privacy manifest describes the call. The font folder scan (`FX_PosixFolder::GetNextFile`)
tells a folder from a file without `stat`: `access(path, F_OK)` fails where `stat` does, so an entry
the scan can't reach (a dangling link, a loop, a link through a file) still ends it; the entry's
type from `readdir` says folder or not, and a symbolic link, or an entry the file system gives no
type for (`DT_UNKNOWN`), is a folder when its path resolves with a slash after it. Every POSIX build
does this but WebAssembly, which keeps `stat`.
**Why.** Apple asks for a reason for each required-reason API a framework calls; the file timestamp
category lists `stat`, `fstat`, `fstatat`, `lstat` and the `getattrlist` family, not `access` or
`readdir`. The manifest's reasons, files in the app's containers (C617.1) and files the user
granted (3B52.1), describe a document the app opens, not the system's font folders. One rule for
every native POSIX target, so the Linux source tests run the code the Apple libraries ship.
Emscripten's file system resolves a file's path with a slash after it (`access("file/")`
succeeds), and no privacy manifest applies there.
**Where.** `core/fxcrt/fx_folder_posix.cpp`; the manifest and its declared symbols in
`package-xcframework.sh` (release-contents).
**Guarded by.** `epdf_folder_unittest.cpp` (`EPDFFolderTest`): every kind of entry gets the answer
`stat` gives it, call by call, links, a FIFO and a folder without permissions included.
`package-xcframework.sh` in the `apple` job: each library imports exactly the declared
required-reason symbols.
**When upstream touches this.** Keep `GetNextFile` free of the file timestamp APIs when taking
upstream's change to it. When packaging stops on a new required-reason symbol, find the code that
calls it: use an API off Apple's list that answers the same, or give the call's reason in the
manifest (release-contents, review).

## Elsewhere

### epdf-api
**Rule.** An `EPDF*` function or declaration placed inside an upstream API file
(`fpdfsdk/fpdf_*.cpp`, `public/fpdf_*.h`), or a core helper that exists only to back one.
**Why.** It was put there when the API was added.
**Where.** The implementations still in `fpdf_view.cpp`, `fpdf_doc.cpp`, `fpdf_attachment.cpp`,
`fpdf_save.cpp` and `fpdf_text.cpp`; the two colour types `public/fpdf_annot.h` adds for
`public/epdf_annot.h`; core helpers such as `CPDF_Dest::GetPageObjectNumber` and
`CPDF_AnnotContext::CreateOwningPage` (a `*Raw` annotation handle keeps its page, and closing the
handle frees it). Every declaration we added to a public header now lives in our own:
`public/epdf_<name>.h` next to upstream's `public/fpdf_<name>.h` (`epdf_view.h` and `epdf_layer.h`
for `fpdfview.h`), and the annotation API in `fpdfsdk/epdf_annot.cpp`.
**Guarded by.** The embedder tests of each API. `epdf.CApiTest` (`fpdfsdk/epdf_c_api_test.c`) takes
every `EPDF*` function's address from C, so each header compiles as C and each declaration links;
`check-c-api.py` keeps its list complete.
**When upstream touches this.** Keep ours and take upstream's around it. A new `EPDF*` declaration
goes in our `public/epdf_<name>.h`, never in upstream's header. The implementations left in
`fpdf_*.cpp` move to `epdf_*.cpp` when they conflict (upstream-sync plan §6.1).

### bug-fix
**Rule.** Our fix of an upstream bug. The comment says what the bug was.
**Why.** We needed the fix before upstream had one.
**Where.** Anywhere.
**Guarded by.** The test added with the fix.
**When upstream touches this.** If upstream fixed the same bug, take their fix and drop ours.
