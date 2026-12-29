#pragma once

#include "Phase3Models.h"
#include "PreviewModel.h"
#include <atomic>

namespace fp {
// Parse the workbook catalogue but inflate only the requested worksheet.
OfficePreview readOfficeTab(const std::wstring& path, size_t selected, CancelToken cancel);

// Local Word and PowerPoint preview: literal blocks, with a bounded opening-size sample in markdown.
OfficePreview readWordModel(const std::wstring& path, MarkdownDocument& model,
                            const std::atomic_bool* cancelled = nullptr);

// Read-only text extraction. These packages are not Word documents.
constexpr bool isTextPackage(std::wstring_view ext) noexcept {
    return ext == L"odt" || ext == L"odp" || ext == L"ods" || ext == L"epub";
}
MarkdownDocument readPackageText(const std::wstring& path, bool epub, CancelToken cancel);

// Lowercase extension without the leading dot, as used by PreviewDocument.
constexpr OfficeKind officeKindForExtension(std::wstring_view extension) noexcept {
    if (extension == L"docx" || extension == L"doc") return OfficeKind::Word;
    if (extension == L"xlsx" || extension == L"xls") return OfficeKind::Excel;
    if (extension == L"pptx" || extension == L"ppt") return OfficeKind::PowerPoint;
    return OfficeKind::Unknown;
}
} // namespace fp
