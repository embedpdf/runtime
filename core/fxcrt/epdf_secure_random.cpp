// Copyright 2026 CloudPDF LTD
// SPDX-License-Identifier: Apache-2.0

#include "core/fxcrt/epdf_secure_random.h"

#include <stddef.h>

#include <algorithm>

#include "build/build_config.h"
#include "core/fxcrt/fx_random.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>

#include <bcrypt.h>
#elif BUILDFLAG(IS_APPLE) || BUILDFLAG(IS_ANDROID)
#include <stdlib.h>
#elif BUILDFLAG(IS_ASMJS)
#include <emscripten/em_js.h>
#elif BUILDFLAG(IS_LINUX)
#include <errno.h>
#include <sys/random.h>
#else
#error "EPDF_FillSecureRandom has no secure random source for this platform."
#endif

#if BUILDFLAG(IS_ASMJS)
// The host's crypto.getRandomValues, which every browser (pages on http and
// workers included), Node 19+ and the edge runtimes have. Returns 0 when the
// host has none or it throws. Emscripten's getentropy() aborts the module
// there, and an abort skips the caller's cleanup.
// clang-format off: the body is JavaScript, and `>>>` is not C++.
EM_JS(int, EPDF_FillFromHostCrypto, (uint8_t* data, size_t size), {
  var hostCrypto = globalThis.crypto;
  if (!hostCrypto || typeof hostCrypto.getRandomValues != 'function') {
    return 0;
  }
  // The heap reaches 4 GB: addresses past 2 GB arrive negative.
  data >>>= 0;
  size >>>= 0;
  try {
    hostCrypto.getRandomValues(HEAPU8.subarray(data, data + size));
  } catch (e) {
    return 0;
  }
  return 1;
});
// clang-format on
#endif

namespace {

// crypto.getRandomValues takes at most 65536 bytes per call.
constexpr size_t kMaxChunkSize = 64 * 1024;

bool FillChunk(pdfium::span<uint8_t> chunk) {
#if BUILDFLAG(IS_WIN)
  return BCRYPT_SUCCESS(::BCryptGenRandom(nullptr, chunk.data(),
                                          static_cast<ULONG>(chunk.size()),
                                          BCRYPT_USE_SYSTEM_PREFERRED_RNG));
#elif BUILDFLAG(IS_APPLE) || BUILDFLAG(IS_ANDROID)
  // Android too: bionic has arc4random_buf() at every API level, getrandom()
  // only from API 28.
  arc4random_buf(chunk.data(), chunk.size());
  return true;
#elif BUILDFLAG(IS_ASMJS)
  return EPDF_FillFromHostCrypto(chunk.data(), chunk.size()) == 1;
#elif BUILDFLAG(IS_LINUX)
  while (!chunk.empty()) {
    const ssize_t read = getrandom(chunk.data(), chunk.size(), 0);
    if (read < 0 && errno == EINTR) {
      continue;
    }
    if (read <= 0) {
      return false;
    }
    chunk = chunk.subspan(static_cast<size_t>(read));
  }
  return true;
#endif
}

}  // namespace

bool EPDF_FillSecureRandom(pdfium::span<uint8_t> buffer) {
  if (buffer.empty()) {
    return true;
  }
  // An embedder that set a source chose it; one that fails leaves the bytes to
  // the operating system, never to FX_Random's generator.
  if (FX_Random::FillFromEntropySource(buffer)) {
    return true;
  }
  pdfium::span<uint8_t> rest = buffer;
  while (!rest.empty()) {
    const size_t size =
        rest.size() < kMaxChunkSize ? rest.size() : kMaxChunkSize;
    if (!FillChunk(rest.first(size))) {
      std::ranges::fill(buffer, 0);
      return false;
    }
    rest = rest.subspan(size);
  }
  return true;
}
