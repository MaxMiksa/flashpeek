#pragma once

#include "Phase3Models.h"

namespace fp {
// Lowercase extension without the leading dot, as used by PreviewDocument.
constexpr OfficeKind officeKindForExtension(std::wstring_view extension) noexcept {
    if (extension == L"docx" || extension == L"doc") return OfficeKind::Word;
    if (extension == L"xlsx" || extension == L"xls") return OfficeKind::Excel;
    if (extension == L"pptx" || extension == L"ppt") return OfficeKind::PowerPoint;
    return OfficeKind::Unknown;
}
} // namespace fp
