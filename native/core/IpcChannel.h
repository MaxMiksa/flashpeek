#pragma once

#include "PreviewModel.h"
#include <functional>
#include <thread>

namespace fp {

class CliPipeServer {
public:
    using Handler = std::function<CliResponse(const CliRequest&)>;

    CliPipeServer() = default;
    ~CliPipeServer();
    CliPipeServer(const CliPipeServer&) = delete;
    CliPipeServer& operator=(const CliPipeServer&) = delete;

    // The worker calls the handler serially. Marshal any UI work to the UI thread.
    // Start/stop belong to the owning thread; do not call them from the handler.
    bool start(const std::wstring& exePath, Handler handler);
    void stop() noexcept;

private:
    HANDLE stopEvent_ = nullptr;
    std::thread worker_;
};

} // namespace fp
