#pragma once
#include <atomic>

namespace fp {
// Borrowed for the synchronous call. The pipeline ticket owns the flag.
using CancelToken = const std::atomic_bool*;
}
