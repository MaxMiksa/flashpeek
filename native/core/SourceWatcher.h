#pragma once

#include "PreviewModel.h"

#include <functional>
#include <memory>

namespace fp {

// One active local file per watcher. Control the watcher from its owner thread.
// The callback runs on the watcher thread: post UI work rather than waiting for
// the owner or calling start()/stop() from inside it.
class SourceWatcher {
public:
    using Callback = std::function<void(bool available)>;

    SourceWatcher();
    ~SourceWatcher();
    SourceWatcher(const SourceWatcher&) = delete;
    SourceWatcher& operator=(const SourceWatcher&) = delete;

    bool start(const std::wstring& filePath, const FileIdentity& baseline, Callback callback, DWORD debounceMs = 180);
    void markSelfSave(const FileIdentity& newIdentity);
    void stop() noexcept;

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace fp
