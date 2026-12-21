// Copyright 2021 The PDFium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Original code copyright 2014 Foxit Software Inc. http://www.foxitsoftware.com

#include "core/fxcrt/fx_folder.h"

#include <memory>

#include "build/build_config.h"
#include "core/fxcrt/ptr_util.h"
#include "core/fxcrt/unowned_ptr.h"

#if BUILDFLAG(IS_WIN)
#error "built on wrong platform"
#endif

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

class FX_PosixFolder : public FX_Folder {
 public:
  ~FX_PosixFolder() override;

  bool GetNextFile(ByteString* filename, bool* bFolder) override;

 private:
  friend class FX_Folder;
  FX_PosixFolder(const ByteString& path, DIR* dir);

  const ByteString path_;
  UnownedPtr<DIR> dir_;
};

std::unique_ptr<FX_Folder> FX_Folder::OpenFolder(const ByteString& path) {
  DIR* dir = opendir(path.c_str());
  if (!dir) {
    return nullptr;
  }

  // Private ctor.
  return pdfium::WrapUnique(new FX_PosixFolder(path, dir));
}

FX_PosixFolder::FX_PosixFolder(const ByteString& path, DIR* dir)
    : path_(path), dir_(dir) {}

FX_PosixFolder::~FX_PosixFolder() {
  closedir(dir_.ExtractAsDangling());
}

bool FX_PosixFolder::GetNextFile(ByteString* filename, bool* bFolder) {
  struct dirent* de = readdir(dir_);
  if (!de) {
    return false;
  }

  ByteString fullpath({path_.AsStringView(), '/', de->d_name});
  // EmbedPDF(required-reason-apis): no stat(), one of Apple's required-reason
  // APIs. access() fails where stat() does, so an entry the scan can't reach,
  // such as a dangling link, still ends it. The entry's type tells a folder
  // from a file. A link, or an entry the file system gives no type for, is a
  // folder when its path resolves with a slash after it. Emscripten's file
  // system resolves a file's path with a slash after it too, so WebAssembly
  // keeps stat().
#if BUILDFLAG(IS_ASMJS)
  struct stat deStat;
  if (stat(fullpath.c_str(), &deStat) < 0) {
    return false;
  }

  *filename = de->d_name;
  *bFolder = S_ISDIR(deStat.st_mode);
#else
  if (access(fullpath.c_str(), F_OK) < 0) {
    return false;
  }

  *filename = de->d_name;
  if (de->d_type == DT_LNK || de->d_type == DT_UNKNOWN) {
    *bFolder = access((fullpath + "/").c_str(), F_OK) == 0;
  } else {
    *bFolder = de->d_type == DT_DIR;
  }
#endif
  return true;
}
