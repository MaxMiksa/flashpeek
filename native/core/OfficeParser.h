#pragma once

#include "Phase3Models.h"
#include "PreviewModel.h"
#include <atomic>

namespace fp {
// Local Word preview: literal blocks, with a bounded opening-size sample in markdown.
OfficePreview readWordModel(const std::wstring& path, MarkdownDocument& model,
                            const std::atomic_bool* cancelled = nullptr);

// Lowercase extension without the leading dot, as used by PreviewDocument.
constexpr OfficeKind officeKindForExtension(std::wstring_view extension) noexcept {
    if (extension == L"docx" || extension == L"doc") return OfficeKind::Word;
    if (extension == L"xlsx" || extension == L"xls") return OfficeKind::Excel;
    if (extension == L"pptx" || extension == L"ppt") return OfficeKind::PowerPoint;
    return OfficeKind::Unknown;
}
} // namespace fp
