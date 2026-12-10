#include "PreviewModel.h"

#include <utility>

namespace fp {

DelimitedTable parseDelimitedTable(const std::wstring& body, wchar_t delimiter) {
    constexpr size_t maxRecords = 500; // Includes the header record.
    constexpr size_t maxColumns = 64;
    DelimitedTable result;
    size_t pos = !body.empty() && body.front() == L'\uFEFF' ? 1 : 0;
    for (size_t record = 0; pos < body.size(); ++record) {
        if (record == maxRecords) {
            result.truncated = true;
            break;
        }
        std::vector<std::wstring> fields;
        for (;;) {
            const bool keep = fields.size() < maxColumns;
            if (!keep) result.truncated = true;
            std::wstring field;
            bool quoted = pos < body.size() && body[pos] == L'"';
            if (quoted) ++pos;
            while (pos < body.size()) {
                const auto c = body[pos];
                if (quoted && c == L'"') {
                    ++pos;
                    if (pos == body.size() || body[pos] != L'"') {
                        quoted = false;
                        continue;
                    }
                } else if (!quoted && (c == delimiter || c == L'\r' || c == L'\n')) {
                    break;
                }
                if (keep) field += c;
                ++pos;
            }
            if (keep) fields.push_back(std::move(field));
            if (pos == body.size()) break;
            if (body[pos++] == delimiter) continue;
            if (body[pos - 1] == L'\r' && pos < body.size() && body[pos] == L'\n') ++pos;
            break;
        }
        if (!record) result.headers = std::move(fields);
        else result.rows.push_back(std::move(fields));
    }
    return result;
}

} // namespace fp
