// Copyright 2026 CloudPDF LTD
// SPDX-License-Identifier: Apache-2.0

// Uses EmbedPDFRuntime.xcframework the way a Swift app does: it imports the
// module, opens a PDF by its path and reads the first page's text.
// scripts/embedpdf-runtime/run-target.sh builds it against a slice of the
// framework that scripts/embedpdf-runtime/package-xcframework.sh made.
//
// Usage: epdf_run_target_swift <file.pdf> <text the first page starts with>
// Prints what it read, and "epdf_run_target.swift: ok" with exit code 0 when
// the text starts as expected.

import Darwin
import EmbedPDFRuntime

// The first page's text, or nil when the document or the page fails to load.
func firstPageText(path: String) -> String? {
  guard let document = FPDF_LoadDocument(path, nil) else {
    print("read: load failed, error \(FPDF_GetLastError())")
    return nil
  }
  defer { FPDF_CloseDocument(document) }
  guard let page = FPDF_LoadPage(document, 0) else {
    print("read: page 0 failed to load")
    return nil
  }
  defer { FPDF_ClosePage(page) }
  guard let textPage = FPDFText_LoadPage(page) else {
    print("read: no text on page 0")
    return nil
  }
  defer { FPDFText_ClosePage(textPage) }

  let count = FPDFText_CountChars(textPage)
  if count <= 0 {
    return ""
  }
  // UTF-16, with room for the terminating 0 the count includes.
  var utf16 = [UInt16](repeating: 0, count: Int(count) + 1)
  let written = FPDFText_GetText(textPage, 0, count, &utf16)
  return String(decoding: utf16.prefix(max(Int(written) - 1, 0)), as: UTF16.self)
}

let arguments = CommandLine.arguments
if arguments.count != 3 {
  print("usage: \(arguments[0]) <file.pdf> <text the first page starts with>")
  exit(2)
}

// Each thread that uses the runtime calls EPDF_InitThread first.
EPDF_InitThread()
let text = firstPageText(path: arguments[1])
EPDF_ShutdownThread()

// The first 100 characters, line breaks as spaces.
let shown = String((text ?? "").prefix(100).map { $0.isNewline ? " " : $0 })
print("read: text=\"\(shown)\"")
let ok = text?.hasPrefix(arguments[2]) ?? false
print("epdf_run_target.swift: \(ok ? "ok" : "FAILED")")
exit(ok ? 0 : 1)
