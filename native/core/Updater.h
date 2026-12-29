#pragma once

#include <string>
#include <string_view>

namespace fp {

enum class UpdateStatus { Available, UpToDate, InvalidVersion, InvalidUrl, InvalidManifest, TooLarge, TimedOut, NetworkError };
struct UpdateResult {
    UpdateStatus status = UpdateStatus::InvalidManifest;
    std::wstring version, installerUrl, sha256, notes;
};

// Strict SemVer 2.0 precedence. Invalid input is never considered newer.
bool isNewerSemVer(std::wstring_view candidate, std::wstring_view current);
// Accepts the published flashpeek-update.json format (UTF-8, absolute HTTPS installer URL).
UpdateResult parseUpdateManifest(std::string_view json, std::wstring_view currentVersion);
// Synchronous metadata-only check: call off the UI thread. Does not download or execute installers.
UpdateResult checkForUpdate(std::wstring_view feedUrl, std::wstring_view currentVersion);

} // namespace fp
