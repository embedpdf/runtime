// Copyright 2026 CloudPDF LTD
// SPDX-License-Identifier: Apache-2.0

// Uses a packaged runtime the way an app does: scripts/embedpdf-runtime/
// run-target.sh builds it against the archive's include/ and lib/, with the
// public C API only.
//
// - On a worker thread, then on two at once, it opens a PDF from memory,
//   reads the first page's text and renders the page.
// - It saves a new document twice. A new document has no /ID, so each save
//   draws one from the secure random source (EPDF_FillSecureRandom, which
//   the save fails without); the two must differ.
//
// Usage: epdf_run_target <file.pdf> <text the first page starts with>
// Prints what it saw, and "epdf_run_target: ok" with exit code 0 when every
// check holds.

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#endif

#include "epdf_view.h"
#include "fpdf_edit.h"
#include "fpdf_save.h"
#include "fpdf_text.h"
#include "fpdfview.h"

// The system's own threads: Windows threads on Windows, POSIX threads
// elsewhere.
#if defined(_WIN32)
typedef HANDLE Thread;
typedef DWORD ThreadResult;
#define THREAD_CALL WINAPI
#define THREAD_DONE 0
static void StartThread(Thread* thread,
                        ThreadResult(THREAD_CALL* run)(void*),
                        void* arg) {
  *thread = CreateThread(NULL, 0, run, arg, 0, NULL);
}
static void JoinThread(Thread thread) {
  WaitForSingleObject(thread, INFINITE);
  CloseHandle(thread);
}
#else
typedef pthread_t Thread;
typedef void* ThreadResult;
#define THREAD_CALL
#define THREAD_DONE NULL
static void StartThread(Thread* thread,
                        ThreadResult (*run)(void*),
                        void* arg) {
  pthread_create(thread, NULL, run, arg);
}
static void JoinThread(Thread thread) {
  pthread_join(thread, NULL);
}
#endif

typedef struct {
  const unsigned char* bytes;
  size_t size;
  const char* expected_text;
  int ok;
} ReadJob;

static ThreadResult THREAD_CALL ReadAndRender(void* arg) {
  ReadJob* job = (ReadJob*)arg;
  job->ok = 0;
  EPDF_InitThread();

  FPDF_DOCUMENT doc = FPDF_LoadMemDocument64(job->bytes, job->size, NULL);
  if (!doc) {
    printf("read: load failed, error %lu\n", FPDF_GetLastError());
    EPDF_ShutdownThread();
    return THREAD_DONE;
  }
  int pages = FPDF_GetPageCount(doc);
  FPDF_PAGE page = FPDF_LoadPage(doc, 0);
  if (!page) {
    printf("read: page 0 failed to load\n");
    FPDF_CloseDocument(doc);
    EPDF_ShutdownThread();
    return THREAD_DONE;
  }
  int width = (int)FPDF_GetPageWidthF(page);
  int height = (int)FPDF_GetPageHeightF(page);

  // The first 100 characters, as ASCII; anything else, line breaks included,
  // as a space.
  FPDF_TEXTPAGE text = FPDFText_LoadPage(page);
  int chars = FPDFText_CountChars(text);
  unsigned short utf16[101] = {0};
  int copied = FPDFText_GetText(text, 0, chars < 100 ? chars : 100, utf16);
  char ascii[101] = {0};
  for (int i = 0; i < copied && i < 100 && utf16[i]; ++i) {
    ascii[i] = utf16[i] >= 32 && utf16[i] < 127 ? (char)utf16[i] : ' ';
  }

  FPDF_BITMAP bitmap = FPDFBitmap_Create(width, height, 0);
  long painted = 0;
  if (bitmap) {
    FPDFBitmap_FillRect(bitmap, 0, 0, width, height, 0xFFFFFFFF);
    FPDF_RenderPageBitmap(bitmap, page, 0, 0, width, height, 0, FPDF_ANNOT);
    const uint8_t* pixels = (const uint8_t*)FPDFBitmap_GetBuffer(bitmap);
    int stride = FPDFBitmap_GetStride(bitmap);
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        const uint8_t* p = pixels + (size_t)y * stride + (size_t)x * 4;
        if (p[0] != 0xFF || p[1] != 0xFF || p[2] != 0xFF) {
          ++painted;
        }
      }
    }
    FPDFBitmap_Destroy(bitmap);
  }

  printf("read: pages=%d size=%dx%d chars=%d text=\"%s\" painted_pixels=%ld\n",
         pages, width, height, chars, ascii, painted);
  job->ok = pages > 0 && painted > 0 &&
            strncmp(ascii, job->expected_text, strlen(job->expected_text)) == 0;

  FPDFText_ClosePage(text);
  FPDF_ClosePage(page);
  FPDF_CloseDocument(doc);
  EPDF_ShutdownThread();
  return THREAD_DONE;
}

typedef struct {
  FPDF_FILEWRITE base;  // First, so a FPDF_FILEWRITE* is a Buffer*.
  unsigned char* data;
  size_t size;
  size_t capacity;
} Buffer;

static int WriteBlock(FPDF_FILEWRITE* self, const void* data,
                      unsigned long size) {
  Buffer* buffer = (Buffer*)self;
  if (buffer->size + size > buffer->capacity) {
    size_t capacity = (buffer->size + size) * 2;
    unsigned char* grown = (unsigned char*)realloc(buffer->data, capacity);
    if (!grown) {
      return 0;
    }
    buffer->data = grown;
    buffer->capacity = capacity;
  }
  memcpy(buffer->data + buffer->size, data, size);
  buffer->size += size;
  return 1;
}

// The first half of the file's /ID, as hex digits; empty when there is none.
static void FirstIdHalf(const Buffer* file, char* hex, size_t hex_size) {
  hex[0] = 0;
  for (size_t i = 0; i + 3 <= file->size; ++i) {
    if (memcmp(file->data + i, "/ID", 3) != 0) {
      continue;
    }
    size_t at = i + 3;
    while (at < file->size &&
           (file->data[at] == ' ' || file->data[at] == '[')) {
      ++at;
    }
    if (at >= file->size || file->data[at] != '<') {
      continue;
    }
    size_t length = 0;
    for (++at; at < file->size && file->data[at] != '>' &&
               length + 1 < hex_size;
         ++at) {
      hex[length++] = (char)file->data[at];
    }
    hex[length] = 0;
    return;
  }
}

// Saves a new one-page document; returns 0 when the save fails.
static int SaveNewDocument(char* id_hex, size_t id_hex_size) {
  FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
  if (!doc) {
    return 0;
  }
  FPDF_PAGE page = FPDFPage_New(doc, 0, 200, 200);
  if (page) {
    FPDF_ClosePage(page);
  }
  Buffer file;
  memset(&file, 0, sizeof(file));
  file.base.version = 1;
  file.base.WriteBlock = WriteBlock;
  int saved = FPDF_SaveAsCopy(doc, &file.base, 0);
  FPDF_CloseDocument(doc);
  if (saved) {
    FirstIdHalf(&file, id_hex, id_hex_size);
  }
  free(file.data);
  return saved;
}

static int IsRandomId(const char* hex) {
  if (strlen(hex) != 32) {
    return 0;
  }
  for (const char* c = hex; *c; ++c) {
    if (*c != '0') {
      return 1;
    }
  }
  return 0;
}

static ThreadResult THREAD_CALL SaveTwice(void* arg) {
  int* ok = (int*)arg;
  *ok = 0;
  EPDF_InitThread();
  char first[80];
  char second[80];
  int saved = SaveNewDocument(first, sizeof(first)) &&
              SaveNewDocument(second, sizeof(second));
  printf("save: saved=%d id1=%s id2=%s\n", saved, saved ? first : "",
         saved ? second : "");
  *ok = saved && IsRandomId(first) && IsRandomId(second) &&
        strcmp(first, second) != 0;
  EPDF_ShutdownThread();
  return THREAD_DONE;
}

int main(int argc, char** argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: %s <file.pdf> <text the first page starts with>\n",
            argv[0]);
    return 2;
  }
  FILE* pdf = fopen(argv[1], "rb");
  if (!pdf) {
    perror(argv[1]);
    return 2;
  }
  fseek(pdf, 0, SEEK_END);
  long size = ftell(pdf);
  fseek(pdf, 0, SEEK_SET);
  unsigned char* bytes = (unsigned char*)malloc(size > 0 ? (size_t)size : 1);
  if (size <= 0 || fread(bytes, 1, (size_t)size, pdf) != (size_t)size) {
    fprintf(stderr, "%s: could not read\n", argv[1]);
    return 2;
  }
  fclose(pdf);

  // Each thread owns its own PDFium state when the library has per-thread
  // globals (EPDF_InitThread), as the app libraries do.
  ReadJob first = {bytes, (size_t)size, argv[2], 0};
  ReadJob second = {bytes, (size_t)size, argv[2], 0};
  Thread a;
  Thread b;
  StartThread(&a, ReadAndRender, &first);
  JoinThread(a);
  int alone = first.ok;
  StartThread(&a, ReadAndRender, &first);
  StartThread(&b, ReadAndRender, &second);
  JoinThread(a);
  JoinThread(b);

  int saved = 0;
  StartThread(&a, SaveTwice, &saved);
  JoinThread(a);
  free(bytes);

  int ok = alone && first.ok && second.ok && saved;
  printf("epdf_run_target: %s\n", ok ? "ok" : "FAILED");
  return ok ? 0 : 1;
}
