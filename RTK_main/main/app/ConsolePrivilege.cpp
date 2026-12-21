#include "app/ConsolePrivilege.hpp"

namespace app {
namespace {
// 受控制台命令串行执行约束（ADR-0031 §3），禁用 thread_local 以避免 FreeRTOS 静态任务 TLS 开销。
constinit ExecPrivilege s_privilege =
    kConsoleProfile == ConsoleProfile::kDev ? ExecPrivilege::kAdmin : ExecPrivilege::kRestricted;
constinit bool s_maint_session = false;
} // namespace

/** @brief 查询当前执行上下文是否具备管理员权限。 @retval true 管理员态。 */
bool consoleHasAdminPrivilege() noexcept
{
    return s_privilege == ExecPrivilege::kAdmin;
}

/** @brief 查询当前执行上下文是否来自已认证维护会话。 @retval true 维护会话。 */
bool consoleIsMaintSession() noexcept
{
    return s_maint_session;
}

/** @brief 查询当前执行是否因维护会话自动豁免工厂口令。 @retval true 已豁免。 */
bool factoryAuthorizedForCurrentExec() noexcept
{
    return s_maint_session;
}

/** @brief 设置当前执行权限并保存旧值。 @param privilege 新权限。 @param maintSession 是否为维护会话。 */
ScopedExecPrivilege::ScopedExecPrivilege(ExecPrivilege privilege, bool maintSession) noexcept
    : previous_(s_privilege), previousMaintSession_(s_maint_session)
{
    s_privilege = privilege;
    s_maint_session = maintSession && privilege == ExecPrivilege::kAdmin;
}

/** @brief 恢复构造前的执行权限。 */
ScopedExecPrivilege::~ScopedExecPrivilege() noexcept
{
    s_privilege = previous_;
    s_maint_session = previousMaintSession_;
}

} // namespace app
