#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace fp {

inline constexpr size_t pdfTextMaxUnits = 64u * 1024;
inline constexpr size_t pdfTextMaxFileBytes = 16u * 1024 * 1024;
enum class PdfTextStatus : uint32_t { Ok, NoText, Unsupported, Invalid, Limit };
struct PdfPageTextResult {
    PdfTextStatus status = PdfTextStatus::Invalid;
    uint32_t pageCount = 0;
    std::wstring text;
};
// Basic classic-xref PDFs only. No OCR, font CMaps, encrypted/object streams or execution.
PdfPageTextResult parsePdfPageText(std::span<const uint8_t> input, uint32_t page);

} // namespace fp
