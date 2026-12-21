#pragma once

#include <cstdint>

#include "app/ConsoleProfile.hpp"

namespace app {

enum class ExecPrivilege : uint8_t { kRestricted, kAdmin };

[[nodiscard]] bool consoleHasAdminPrivilege() noexcept;
[[nodiscard]] bool consoleIsMaintSession() noexcept;
[[nodiscard]] bool factoryAuthorizedForCurrentExec() noexcept;

class ScopedExecPrivilege final {
public:
    explicit ScopedExecPrivilege(ExecPrivilege privilege, bool maintSession = false) noexcept;
    ~ScopedExecPrivilege() noexcept;
    ScopedExecPrivilege(const ScopedExecPrivilege &) = delete;
    ScopedExecPrivilege &operator=(const ScopedExecPrivilege &) = delete;

private:
    ExecPrivilege previous_;
    bool previousMaintSession_;
};

} // namespace app
