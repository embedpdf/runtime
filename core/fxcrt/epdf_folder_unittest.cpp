// Copyright 2026 CloudPDF LTD
// SPDX-License-Identifier: Apache-2.0

// FX_Folder::GetNextFile() on POSIX, for every kind of entry a font folder
// can hold. It tells folders from files without stat() (fx_folder_posix.cpp,
// the ledger's required-reason-apis); these tests hold it to the answers
// stat() gives.

#include "core/fxcrt/fx_folder.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "build/build_config.h"
#include "core/fxcrt/bytestring.h"
#include "testing/gtest/include/gtest/gtest.h"

#if !BUILDFLAG(IS_POSIX)
#error "Built on wrong platform"
#endif

namespace {

// The entries the folder holds besides "." and "..": a symbolic link names
// its target, anything else is made as its kind says.
struct Entry {
  const char* name;
  const char* link_to;
};

constexpr Entry kEntries[] = {
    {"file.ttf", nullptr},
    {"dir", nullptr},
    {"fifo", nullptr},
    {"dir-mode-000", nullptr},
    {"link-to-file", "file.ttf"},
    {"link-to-dir", "dir"},
    {"link-to-fifo", "fifo"},
    {"link-to-dev-null", "/dev/null"},
    {"link-to-dir-mode-000", "dir-mode-000"},
    {"dangling", "missing"},
    {"loop", "loop"},
    {"link-through-file", "file.ttf/x"},
};

class EPDFFolderTest : public testing::Test {
 protected:
  void SetUp() override {
    const char* tmp = getenv("TMPDIR");
    std::string pattern =
        std::string(tmp && *tmp ? tmp : "/tmp") + "/epdf_folder_XXXXXX";
    ASSERT_TRUE(mkdtemp(pattern.data()));
    root_ = pattern;

    FILE* file = fopen(Path("file.ttf").c_str(), "w");
    ASSERT_TRUE(file);
    fclose(file);
    ASSERT_EQ(0, mkdir(Path("dir").c_str(), 0700));
    ASSERT_EQ(0, mkfifo(Path("fifo").c_str(), 0600));
    ASSERT_EQ(0, mkdir(Path("dir-mode-000").c_str(), 0700));
    ASSERT_EQ(0, chmod(Path("dir-mode-000").c_str(), 0));
    for (const Entry& entry : kEntries) {
      if (entry.link_to) {
        ASSERT_EQ(0, symlink(entry.link_to, Path(entry.name).c_str()));
      }
    }
  }

  void TearDown() override {
    if (root_.empty()) {
      return;
    }
    chmod(Path("dir-mode-000").c_str(), 0700);
    for (const Entry& entry : kEntries) {
      std::string path = Path(entry.name);
      if (unlink(path.c_str()) != 0) {
        rmdir(path.c_str());
      }
    }
    rmdir(root_.c_str());
  }

  std::string Path(const char* name) const { return root_ + "/" + name; }

  // What GetNextFile() answers, one string per call, for as many calls as
  // the folder has entries: "<name>: folder", "<name>: file" or "no entry".
  std::vector<std::string> Answers() const {
    std::vector<std::string> answers;
    std::unique_ptr<FX_Folder> folder = FX_Folder::OpenFolder(root_.c_str());
    if (!folder) {
      ADD_FAILURE() << "can't open " << root_;
      return answers;
    }
    for (size_t i = 0; i < std::size(kEntries) + 2; ++i) {
      ByteString name;
      bool is_folder = false;
      answers.push_back(folder->GetNextFile(&name, &is_folder)
                            ? std::string(name.c_str()) +
                                  (is_folder ? ": folder" : ": file")
                            : "no entry");
    }
    ByteString name;
    bool is_folder = false;
    EXPECT_FALSE(folder->GetNextFile(&name, &is_folder))
        << "the folder has more entries than it was made with";
    return answers;
  }

  std::string root_;
};

}  // namespace

// Each kind of entry, by name: links answer as their targets do, a folder
// without permissions is a folder, and an entry whose path doesn't resolve
// gets no answer of its own.
TEST_F(EPDFFolderTest, EveryKindOfEntry) {
  std::map<std::string, int> counts;
  for (const std::string& answer : Answers()) {
    ++counts[answer];
  }
  const std::map<std::string, int> expected = {
      {".: folder", 1},
      {"..: folder", 1},
      {"dir: folder", 1},
      {"dir-mode-000: folder", 1},
      {"fifo: file", 1},
      {"file.ttf: file", 1},
      {"link-to-dev-null: file", 1},
      {"link-to-dir: folder", 1},
      {"link-to-dir-mode-000: folder", 1},
      {"link-to-fifo: file", 1},
      {"link-to-file: file", 1},
      {"no entry", 3},  // dangling, loop, link-through-file
  };
  EXPECT_EQ(expected, counts);
}

// The answers, call by call, are the ones stat() gives in the order readdir()
// gives the entries: no entry where stat() fails, so the caller's scan ends
// there; otherwise a folder where stat() says one.
TEST_F(EPDFFolderTest, AnswersAsStatDoes) {
  std::vector<std::string> expected;
  DIR* dir = opendir(root_.c_str());
  ASSERT_TRUE(dir);
  while (struct dirent* entry = readdir(dir)) {
    struct stat entry_stat;
    if (stat(Path(entry->d_name).c_str(), &entry_stat) < 0) {
      expected.push_back("no entry");
    } else {
      expected.push_back(std::string(entry->d_name) +
                         (S_ISDIR(entry_stat.st_mode) ? ": folder" : ": file"));
    }
  }
  closedir(dir);
  ASSERT_EQ(std::size(kEntries) + 2, expected.size());
  EXPECT_EQ(expected, Answers());
}
