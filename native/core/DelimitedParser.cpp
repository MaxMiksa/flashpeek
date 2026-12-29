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
        if (record) fields.reserve(result.rows.empty() ? result.headers.size() : result.rows.back().size());
        for (;;) {
            const bool keep = fields.size() < maxColumns;
            if (!keep) result.truncated = true;
            if (keep) fields.emplace_back();
            if (pos < body.size() && body[pos] == L'"') {
                ++pos;
                for (;;) {
                    const auto quote = body.find(L'"', pos);
                    const auto end = quote == body.npos ? body.size() : quote;
                    if (keep) fields.back().append(body, pos, end - pos);
                    pos = end;
                    if (pos == body.size()) break;
                    ++pos;
                    if (pos == body.size() || body[pos] != L'"') break;
                    if (keep) fields.back() += L'"';
                    ++pos;
                }
            }
            // Also preserve any unquoted suffix following a closing quote.
            const size_t start = pos;
            while (pos < body.size() && body[pos] != delimiter && body[pos] != L'\r' && body[pos] != L'\n') ++pos;
            if (keep && pos != start) fields.back().append(body, start, pos - start);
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
