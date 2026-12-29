#pragma once
#include <charconv>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <windows.h>
#include <wincrypt.h>

// Only inspect the already pinned byte prefix. Never execute an image, fetch
// a tracker, install a certificate or resolve a certificate chain.
namespace fp::info {
// Plain text for simple RTF; fall back to the original source for encoded
// runs or binary destinations instead of invoking an embedded object handler.
inline std::wstring simpleRtf(std::wstring_view source) {
    std::wstring text;
    int depth = 0, skip = 0;
    for (size_t i = 0; i < source.size();) {
        wchar_t c = source[i++];
        if (c == L'{') { if (++depth > 64) return {}; continue; }
        if (c == L'}') {
            if (depth == skip) skip = 0;
            if (--depth < 0) return {};
            continue;
        }
        if (c != L'\\') {
            if (!skip && c != L'\n' && c != L'\r') text += c;
            continue;
        }
        if (i == source.size()) return {};
        c = source[i++];
        if (c == L'\\' || c == L'{' || c == L'}') { if (!skip) text += c; continue; }
        if (c == L'*') { if (!skip) skip = depth; continue; }
        if (c < L'a' || c > L'z') return {};
        const auto start = i - 1;
        while (i < source.size() && source[i] >= L'a' && source[i] <= L'z') ++i;
        const auto word = source.substr(start, i - start);
        if (i < source.size() && source[i] == L'-') ++i;
        while (i < source.size() && source[i] >= L'0' && source[i] <= L'9') ++i;
        if (i < source.size() && source[i] == L' ') ++i;
        if (word == L"bin" || word == L"u") return {};
        if (skip) continue;
        if (word == L"par" || word == L"line") text += L'\n';
        else if (word == L"tab") text += L'\t';
        else if (word == L"fonttbl" || word == L"colortbl" || word == L"stylesheet" ||
                 word == L"info" || word == L"pict" || word == L"object") skip = depth;
    }
    if (depth) return {};
    return text;
}

inline std::wstring executable(std::string_view bytes) {
    if (bytes.size() < 64 || !bytes.starts_with("MZ")) return {};
    DWORD offset{};
    std::memcpy(&offset, bytes.data() + 60, 4);
    if (offset < 64 || offset > bytes.size() - 24 || bytes.substr(offset, 4) != std::string_view("PE\0\0", 4)) return {};
    IMAGE_FILE_HEADER header{};
    std::memcpy(&header, bytes.data() + offset + 4, sizeof(header));
    const auto cpu = header.Machine == IMAGE_FILE_MACHINE_AMD64 ? L"x64" :
        header.Machine == IMAGE_FILE_MACHINE_ARM64 ? L"ARM64" :
        header.Machine == IMAGE_FILE_MACHINE_I386 ? L"x86" : L"Other";
    return std::wstring(L"Windows PE\n\nArchitecture: ") + cpu + L"\nSections: " +
        std::to_wstring(header.NumberOfSections) + L"\nType: " +
        ((header.Characteristics & IMAGE_FILE_DLL) ? L"DLL" : L"EXE");
}

inline std::wstring certificate(std::string_view bytes) {
    struct Library {
        HMODULE handle = LoadLibraryExW(L"crypt32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        ~Library() { if (handle) FreeLibrary(handle); }
    } library;
    if (!library.handle) return {};
    const auto resolve = [&](auto& target, const char* name) {
        const auto address = GetProcAddress(library.handle, name);
        static_assert(sizeof(target) == sizeof(address));
        std::memcpy(&target, &address, sizeof(target));
        return target != nullptr;
    };
    decltype(&CertCreateCertificateContext) create{};
    decltype(&CertFreeCertificateContext) release{};
    decltype(&CertGetNameStringW) getName{};
    if (!resolve(create, "CertCreateCertificateContext") || !resolve(release, "CertFreeCertificateContext") ||
        !resolve(getName, "CertGetNameStringW")) return {};
    std::unique_ptr<const CERT_CONTEXT, decltype(release)> cert(
        create(X509_ASN_ENCODING, reinterpret_cast<const BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size())), release);
    if (!cert) return {};
    wchar_t subject[512]{}, issuer[512]{};
    getName(cert.get(), CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, subject, 512);
    getName(cert.get(), CERT_NAME_SIMPLE_DISPLAY_TYPE, CERT_NAME_ISSUER_FLAG, nullptr, issuer, 512);
    SYSTEMTIME expiry{};
    FileTimeToSystemTime(&cert->pCertInfo->NotAfter, &expiry);
    return std::wstring(L"X.509\n\nSubject: ") + subject + L"\nIssuer: " + issuer +
        L"\nExpires (UTC): " + std::to_wstring(expiry.wYear) + L"-" + std::to_wstring(expiry.wMonth) +
        L"-" + std::to_wstring(expiry.wDay);
}

// Bounded bencode reader. Skip raw piece hashes rather than treating them as text.
struct Torrent {
    std::string_view input;
    std::wstring name;
    uint64_t length = 0;
    unsigned nodes = 0;
    bool string(std::string_view& result) {
        size_t n{};
        const auto end = input.data() + input.size();
        const auto [p,ec] = std::from_chars(input.data(), end, n);
        if (ec != std::errc{} || p == end || *p != ':' || n > static_cast<size_t>(end - p - 1)) return false;
        result = {p + 1, n};
        input.remove_prefix(static_cast<size_t>(p + 1 - input.data()) + n);
        return true;
    }
    bool value(unsigned depth, std::string_view key) {
        if (input.empty() || depth > 24 || ++nodes > 8192) return false;
        const auto tag = input.front();
        if (tag == 'd' || tag == 'l') {
            input.remove_prefix(1);
            while (!input.empty() && input.front() != 'e') {
                std::string_view child;
                if ((tag == 'd' && !string(child)) || !value(depth + 1, child)) return false;
            }
            if (input.empty()) return false;
            input.remove_prefix(1);
        } else if (tag == 'i') {
            int64_t number{};
            const auto end = input.data() + input.size();
            auto [p,ec] = std::from_chars(input.data() + 1, end, number);
            if (ec != std::errc{} || p == end || *p != 'e') return false;
            input.remove_prefix(static_cast<size_t>(p + 1 - input.data()));
            if (key == "length" && number >= 0 && static_cast<uint64_t>(number) <= UINT64_MAX - length)
                length += static_cast<uint64_t>(number);
        } else {
            std::string_view text;
            if (!string(text)) return false;
            if (depth == 2 && key == "name" && !text.empty() && text.size() < 1024) {
                wchar_t buffer[1024]{};
                int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), buffer, 1024);
                if (n > 0) name.assign(buffer, static_cast<size_t>(n));
            }
        }
        return true;
    }
};
inline std::wstring describe(std::wstring_view ext, std::string_view bytes) {
    if (ext == L"exe") return executable(bytes);
    if (ext == L"cer") return certificate(bytes);
    Torrent reader{bytes, {}};
    if (!reader.value(0, {}) || !reader.input.empty() || reader.name.empty()) return {};
    return L"BitTorrent\n\nName: " + reader.name + L"\nSize: " + std::to_wstring(reader.length) + L" bytes";
}
} // namespace fp::info
