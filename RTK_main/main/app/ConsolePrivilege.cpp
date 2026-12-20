#include "app/ConsolePrivilege.hpp"

namespace app {
namespace {
thread_local ExecPrivilege s_privilege =
    kConsoleProfile == ConsoleProfile::kDev ? ExecPrivilege::kAdmin : ExecPrivilege::kRestricted;
thread_local bool s_maintSession = false;
}

/** @brief 查询当前执行上下文是否具备管理员权限。 @retval true 管理员态。 */
bool consoleHasAdminPrivilege() noexcept
{
    return s_privilege == ExecPrivilege::kAdmin;
}

/** @brief 查询当前执行上下文是否来自维护会话。 @retval true 维护会话。 */
bool consoleIsMaintSession() noexcept
{
    return s_maintSession;
}

/** @brief 查询当前执行是否可绕过工厂口令。 @retval true 已授权。 */
bool factoryAuthorizedForCurrentExec() noexcept
{
    return consoleIsMaintSession() || consoleHasAdminPrivilege();
}

/** @brief 设置当前执行权限并保存旧值。 @param privilege 新权限。 */
ScopedExecPrivilege::ScopedExecPrivilege(ExecPrivilege privilege) noexcept
    : previous_(s_privilege), previousMaintSession_(s_maintSession)
{
    s_privilege = privilege;
    s_maintSession = privilege == ExecPrivilege::kAdmin && kConsoleProfile == ConsoleProfile::kProduction;
}

/** @brief 恢复构造前的执行权限。 */
ScopedExecPrivilege::~ScopedExecPrivilege() noexcept
{
    s_privilege = previous_;
    s_maintSession = previousMaintSession_;
}

} // namespace app
