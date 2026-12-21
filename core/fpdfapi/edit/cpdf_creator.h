// Copyright 2014 The PDFium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Original code copyright 2014 Foxit Software Inc. http://www.foxitsoftware.com

#ifndef CORE_FPDFAPI_EDIT_CPDF_CREATOR_H_
#define CORE_FPDFAPI_EDIT_CPDF_CREATOR_H_

#include <stdint.h>

#include <map>
#include <memory>
#include <vector>

#include "core/fpdfapi/parser/cpdf_write_context.h"
#include "core/fxcrt/fx_stream.h"
#include "core/fxcrt/fx_string.h"
#include "core/fxcrt/mask.h"
#include "core/fxcrt/retain_ptr.h"
#include "core/fxcrt/unowned_ptr.h"

class CPDF_Array;
class CPDF_CryptoHandler;
class CPDF_SecurityHandler;
class CPDF_Dictionary;
class CPDF_Document;
class CPDF_Object;
class CPDF_Parser;
// EmbedPDF(save-traversal): the one trailer a save writes.
class CPDF_SaveTrailer;

// EmbedPDF(save-generations): the creator is the context its writers carry.
class CPDF_Creator final : public CPDF_WriteContext {
 public:
  enum CreateFlags : uint32_t {
    kNone = 0,
    kIncremental = (1 << 0),
    kNoOriginal = (1 << 1),
    kRemoveSecurityDeprecated = 3,
    kRemoveSecurity = (1 << 2),
    kSubsetNewFonts = (1 << 3),
    // EmbedPDF(layer-save): only the new revision, for a layer's delta.
    kIncrementalAppendOnly = (1 << 4),
    // EmbedPDF(layer-save): an incremental save of a layer document writes
    // nothing at all when no reachable object differs from the document the
    // layer was opened with; IsUnchangedSinceLoad() then reports it and the
    // caller returns the loaded bytes verbatim.
    kSkipIfUnchangedSinceLoad = (1 << 5),
  };

  // EmbedPDF(layer-save): why the last Create() failed; an append-only
  // delta's offsets can outgrow what an entry holds.
  enum class FailureReason {
    kNone,
    kAppendOnlyOffsetTooLarge,
    kArchiveError,
    kOther,
  };

  CPDF_Creator(CPDF_Document* doc,
               RetainPtr<IFX_RetainableWriteStream> archive);
  // EmbedPDF(save-generations): override: the creator is a CPDF_WriteContext.
  ~CPDF_Creator() override;

  bool Create(Mask<CreateFlags> flags, int32_t file_version);
  // EmbedPDF(layer-save): see FailureReason.
  FailureReason GetFailureReason() const { return failure_reason_; }

  // EmbedPDF(signatures): where signing finds its placeholders.
  // Experimental EmbedPDF Extension: where the last Create() wrote each
  // object it emitted, and where its cross-reference section starts. Valid
  // after a successful Create(); used to locate a signature dictionary's
  // placeholders in the saved bytes without searching.
  const std::map<uint32_t, FX_FILESIZE>& object_offsets() const {
    return object_offsets_;
  }
  FX_FILESIZE xref_start() const { return xref_start_; }

  // EmbedPDF(layer-save): FormatXrefOffset10() for tests.
  static ByteString FormatXrefOffset10ForTesting(FX_FILESIZE offset);

  // EmbedPDF(layer-save): what the last incremental save of a layer found. A
  // save writes what changed from the BASE (overlay objects equal to their
  // base twin are elided); whether anything reachable changed since the layer
  // was LOADED is a separate answer, used by callers to keep what they have.
  // Valid after Create() on a layer document.
  bool changed_since_load() const { return changed_since_load_; }
  // True when Create() wrote nothing because kSkipIfUnchangedSinceLoad was
  // set and nothing changed since load.
  bool IsUnchangedSinceLoad() const { return decided_unchanged_; }

  // EmbedPDF(save-security): encryption set by EPDF_SetEncryption().
  // Experimental EmbedPDF Extension: Set encryption for documents that weren't
  // originally encrypted. This sets both encrypt_dict_ (for trailer writing)
  // and security_handler_ (for GetCryptoHandler() used in stream/string
  // encryption).
  void SetEncryption(RetainPtr<CPDF_Dictionary> encrypt_dict,
                     RetainPtr<CPDF_SecurityHandler> security_handler);

  // EmbedPDF(signatures): for a signing candidate's save. The revision gets a
  // new second half of /ID (the changing identifier) even where InitID()
  // would keep the old one, in an incremental save of an encrypted file. The
  // bytes a signature covers then always hold 16 secure random bytes, so its
  // digest can't confirm a guess at the document.
  void RequireNewChangingID() { require_new_changing_id_ = true; }

 private:
  enum class Stage {
    kInvalid = -1,
    kInit0 = 0,
    kWriteHeader10 = 10,
    kWriteIncremental15 = 15,
    kInitWriteObjs20 = 20,
    // EmbedPDF(save-traversal): no kWriteOldObjs21: a full save is written at
    // kInitWriteObjs20 (WriteFullDocument()).
    kInitWriteNewObjs25 = 25,
    kWriteNewObjs26 = 26,
    kWriteEncryptDict27 = 27,
    kInitWriteXRefs80 = 80,
    kWriteXrefsNotIncremental81 = 81,
    kWriteXrefsIncremental82 = 82,
    kWriteTrailerAndFinish90 = 90,
    kComplete100 = 100,
  };

  bool Continue();
  void Clear();

  // EmbedPDF(layer-save): picks what an incremental save writes; replaces
  // InitNewObjNumOffsets().
  void PrepareIncrementalObjects();
  // EmbedPDF(save-security): false when the secure random source fails.
  bool InitID();
  // EmbedPDF(save-traversal): picks the trailer, root, /Info and /Encrypt.
  bool BuildTrailer();

  CPDF_Creator::Stage WriteDoc_Stage1();
  CPDF_Creator::Stage WriteDoc_Stage2();
  CPDF_Creator::Stage WriteDoc_Stage3();
  CPDF_Creator::Stage WriteDoc_Stage4();

  // EmbedPDF(save-traversal): a full save's walk from the trailer's roots;
  // replaces WriteOldIndirectObject() and WriteOldObjs().
  bool WriteFullDocument();
  // EmbedPDF(save-traversal): the objects that aren't in use in the loaded
  // file, in order: the ones upstream's InitNewObjNumOffsets() lists for a
  // full save.
  std::vector<uint32_t> NewObjectNumbers() const;
  bool WriteNewObjs();
  bool WriteIndirectObj(uint32_t objnum, const CPDF_Object* pObj);
  // EmbedPDF(bug-fix): whether |objnum| is the document's metadata stream,
  // kept in the clear by /EncryptMetadata false.
  bool IsClearMetadata(uint32_t objnum) const;
  // EmbedPDF(layer-save): refuses an offset an entry can't hold.
  bool CheckEmittedOffset(FX_FILESIZE offset);
  // EmbedPDF(bug-fix): writes the line ending an update owes the file it is
  // appended to (line_ending_owed_), before the update's first object.
  bool StartUpdateOnOwnLine();
  // EmbedPDF(save-generations): the creator as CPDF_WriteContext, and
  // references written with their generations.
  uint32_t GetObjectGeneration(uint32_t object_number) const override;
  bool WriteReference(uint32_t object_number);

  void RemoveSecurity();

  CPDF_CryptoHandler* GetCryptoHandler();

  UnownedPtr<CPDF_Document> const document_;
  UnownedPtr<CPDF_Parser> const parser_;
  RetainPtr<const CPDF_Dictionary> encrypt_dict_;
  RetainPtr<CPDF_Dictionary> new_encrypt_dict_;
  RetainPtr<CPDF_SecurityHandler> security_handler_;
  uint32_t last_obj_num_;
  std::unique_ptr<IFX_ArchiveStream> archive_;
  FX_FILESIZE saved_offset_ = 0;
  Stage stage_ = Stage::kInvalid;
  uint32_t cur_obj_num_ = 0;
  FX_FILESIZE xref_start_ = 0;
  std::map<uint32_t, FX_FILESIZE> object_offsets_;
  std::vector<uint32_t> new_obj_num_array_;  // Sorted, ascending.
  // EmbedPDF(layer-save): what the last save of a layer found.
  bool changed_since_load_ = false;
  bool decided_unchanged_ = false;
  // EmbedPDF(layer-save): a layer save with nothing to write appends no
  // revision at all.
  bool skip_empty_revision_ = false;
  RetainPtr<CPDF_Array> id_array_;
  // EmbedPDF(save-traversal): the trailer BuildTrailer() picked.
  std::unique_ptr<CPDF_SaveTrailer> trailer_;
  int32_t file_version_ = 0;
  bool security_changed_ = false;
  bool is_incremental_ = false;
  bool is_original_ = false;
  bool subset_new_fonts_ = false;
  // EmbedPDF(layer-save): the append-only mode, and why a save failed.
  bool is_incremental_append_only_ = false;
  FailureReason failure_reason_ = FailureReason::kNone;
  // EmbedPDF(signatures): see RequireNewChangingID().
  bool require_new_changing_id_ = false;
  // EmbedPDF(bug-fix): the file an update is appended to doesn't end in a
  // line ending, and the update has written nothing yet.
  bool line_ending_owed_ = false;
};

#endif  // CORE_FPDFAPI_EDIT_CPDF_CREATOR_H_
