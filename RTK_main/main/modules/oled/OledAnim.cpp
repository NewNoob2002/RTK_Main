// OLED 纯定点动画引擎与按键手势消歧实现（OL2，无浮点、无堆、无 IDF/FreeRTOS 依赖）。
// 所有函数由 OLED 任务或主机测试单线程串行调用；不阻塞、不分配堆，非 ISR。
// 堆档位：禁止区；本文件不分配堆。
#include "modules/oled/OledAnim.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>

namespace app::oled {
namespace {

constexpr int32_t kSpringSettlePosQ8 = FixedSpring::kScale / 2; // 0.5 px 吸附阈值
constexpr int32_t kSpringSettleVelQ8 = FixedSpring::kScale * 2; // 2 px/s 吸附阈值
constexpr int32_t kMsPerSec = 1000;
constexpr int32_t kHalfScale = FixedSpring::kScale / 2;
constexpr uint32_t kEaseCubeShift = 20U; // 1024^3 >> 20 == 1024
struct SpringParams {
    int32_t stiffness;
    int32_t damping;
};
constexpr std::array<SpringParams, 5> kMotionPresets{
    {{720, 48}, {220, 26}, {360, 22}, {2800, 94}, {5200, 118}}};
constexpr uint32_t kSegments = 32U;
constexpr uint32_t kInterval = kEaseScale / kSegments;
using Curve = std::array<uint16_t, kSegments + 1U>;

/** @brief 采样三次贝塞尔纵坐标，控制点为 (0,0,0,1) 或 (0,1,1,1)。
 * @param easeOut: 是否使用缓出控制点。
 * @retval 包含两个端点的 Q10 表。
 */
consteval Curve makeBezier(bool easeOut)
{
    Curve samples{};
    for (uint32_t index = 0; index <= kSegments; ++index) {
        const uint32_t time = (easeOut ? kSegments - index : index) * kInterval;
        const auto cube = (time * time * time) >> kEaseCubeShift;
        // Q10 立方归一化后仍在 0..1024。
        samples[index] = static_cast<uint16_t>(easeOut ? kEaseScale - cube : cube);
    }
    return samples;
}
constexpr auto kEaseIn = makeBezier(false);
constexpr auto kEaseOut = makeBezier(true);

/** @brief 对相邻 Q10 样点做线性插值。
 * @param curve: 缓动表。
 * @param time: Q10 时间。
 * @retval 插值后的 Q10 进度。
 */
[[nodiscard]] uint16_t sample(const Curve &curve, uint32_t time) noexcept
{
    if (time >= kEaseScale) {
        return kEaseScale;
    }
    const auto index = time / kInterval;
    const auto fraction = time % kInterval;
    // 凸组合不超过最大采样值 1024。
    return static_cast<uint16_t>(
        (curve[index] * (kInterval - fraction) + curve[index + 1U] * fraction) / kInterval);
}

/**
 * @brief Q10 三次缓入缓出，上半段镜像下半段，保证整数对称。
 * @param elapsed: 已经过的时间（ms）。
 * @param duration: 动画总时长（ms）。
 * @retval 0..1024 的进度。
 */
[[nodiscard]] uint16_t easeInOutCubic(uint32_t elapsed, uint32_t duration) noexcept
{
    if (elapsed >= duration) {
        return kEaseScale;
    }
    const uint32_t mirrorMs = std::min(elapsed, duration - elapsed);
    const uint32_t t =
        static_cast<uint32_t>(static_cast<uint64_t>(mirrorMs) * kEaseScale / duration);
    const uint32_t half = sample(kEaseIn, 2U * t) / 2U;
    return static_cast<uint16_t>(elapsed > duration / 2U ? kEaseScale - half : half);
}

} // namespace

void ClickDetector::reset() noexcept
{
    pending_ = false;
    firstPressMs_ = 0U;
}

ClickEvent ClickDetector::onPress(uint32_t pressMs) noexcept
{
    if (!pending_) {
        pending_ = true;
        firstPressMs_ = pressMs;
        return ClickEvent::kNone;
    }
    const int32_t diff = static_cast<int32_t>(pressMs - firstPressMs_);
    if ((diff < 0) || (static_cast<uint32_t>(diff) < kDoubleClickWindowMs)) {
        pending_ = false;
        return ClickEvent::kDouble;
    }
    firstPressMs_ = pressMs;
    return ClickEvent::kSingle;
}

ClickEvent ClickDetector::pollTimeout(uint32_t nowMs) noexcept
{
    if (!pending_) {
        return ClickEvent::kNone;
    }
    if (static_cast<int32_t>(nowMs - deadlineMs()) >= 0) {
        pending_ = false;
        return ClickEvent::kSingle;
    }
    return ClickEvent::kNone;
}

uint32_t ClickDetector::remainingMs(uint32_t nowMs) const noexcept
{
    if (!pending_) {
        return 0U;
    }
    const int32_t rem = static_cast<int32_t>(deadlineMs() - nowMs);
    return (rem <= 0) ? 0U : static_cast<uint32_t>(rem);
}

uint16_t easeOutCubic(uint32_t elapsedMs, uint32_t durationMs) noexcept
{
    if ((durationMs == 0U) || (elapsedMs >= durationMs)) {
        return kEaseScale;
    }
    if (elapsedMs == 0U) {
        return 0U;
    }
    // 使用 uint64_t 计算 t = elapsed * 1024 / duration，杜绝任何大时长乘法溢出。
    const uint32_t t = static_cast<uint32_t>((static_cast<uint64_t>(elapsedMs) * kEaseScale) /
                                             static_cast<uint64_t>(durationMs));
    return sample(kEaseOut, t);
}

int16_t lerpFixed(int16_t from, int16_t to, uint16_t progressQ10) noexcept
{
    if (progressQ10 == 0U) {
        return from;
    }
    if (progressQ10 >= kEaseScale) {
        return to;
    }
    const int32_t diff = static_cast<int32_t>(to) - static_cast<int32_t>(from);
    // diff 在 [-32768..32767]，乘以 progressQ10(<=1024) 在 int32_t 内，加半步舍入后处于 [from, to]。
    const int32_t scaled = diff * static_cast<int32_t>(progressQ10);
    const int32_t half = static_cast<int32_t>(kEaseScale / 2U);
    const int32_t delta = (scaled >= 0) ? ((scaled + half) / static_cast<int32_t>(kEaseScale))
                                        : ((scaled - half) / static_cast<int32_t>(kEaseScale));
    return static_cast<int16_t>(static_cast<int32_t>(from) + delta);
}

void FixedSpring::snap(int16_t posPx) noexcept
{
    posQ8_ = static_cast<int32_t>(posPx) * kScale;
    targetQ8_ = posQ8_;
    velQ8_ = 0;
    moving_ = false;
}

void FixedSpring::retarget(int16_t targetPx) noexcept
{
    const int32_t nextTarget = static_cast<int32_t>(targetPx) * kScale;
    if ((nextTarget == targetQ8_) && !moving_) {
        return;
    }
    targetQ8_ = nextTarget;
    moving_ = true;
}

void FixedSpring::step(uint32_t dtMs, MotionPreset preset) noexcept
{
    if (!moving_ || (dtMs == 0U)) {
        return;
    }
    const auto [stiffness, damping] = kMotionPresets[static_cast<size_t>(preset)];
    const int32_t prevPos = posQ8_;
    const int32_t prevVel = velQ8_;
    uint32_t remaining = std::min(dtMs, kMaxStepMs);
    while (remaining > 0U) {
        const uint32_t sub = std::min(remaining, kSubStepMs);
        remaining -= sub;
        const int64_t errQ8 = static_cast<int64_t>(targetQ8_) - static_cast<int64_t>(posQ8_);
        const int64_t accQ8 = (errQ8 * stiffness) - (static_cast<int64_t>(velQ8_) * damping);
        // sub <= 8 ms，中间值采用 int64_t 避免溢出，单步速度/位置增量远小于 int32_t 范围。
        const int64_t nextVel =
            static_cast<int64_t>(velQ8_) + ((accQ8 * static_cast<int64_t>(sub)) / kMsPerSec);
        const int64_t nextPos =
            static_cast<int64_t>(posQ8_) + ((nextVel * static_cast<int64_t>(sub)) / kMsPerSec);
        velQ8_ = static_cast<int32_t>(nextVel);
        posQ8_ = static_cast<int32_t>(nextPos);
    }

    const int32_t absErr = std::abs(targetQ8_ - posQ8_);
    const int32_t absVel = std::abs(velQ8_);
    const bool stalled = (posQ8_ == prevPos) && (velQ8_ == prevVel) && (absErr <= kScale);
    if (stalled || ((absErr <= kSpringSettlePosQ8) && (absVel <= kSpringSettleVelQ8))) {
        posQ8_ = targetQ8_;
        velQ8_ = 0;
        moving_ = false;
    }
}

int16_t FixedSpring::position() const noexcept
{
    const int32_t rounded =
        (posQ8_ >= 0) ? ((posQ8_ + kHalfScale) / kScale) : ((posQ8_ - kHalfScale) / kScale);
    // 屏幕像素坐标均在 int16_t 范围内，窄化安全。
    return static_cast<int16_t>(rounded);
}

int16_t FixedSpring::target() const noexcept
{
    return static_cast<int16_t>(targetQ8_ / kScale);
}

int16_t JellyCursor::position() const noexcept
{
    return std::min(head_.position(), tail_.position());
}

int16_t JellyCursor::stretch() const noexcept
{
    // 两边均为屏幕内的入口或列表坐标，差值不超过 128 px。
    return static_cast<int16_t>(std::abs(head_.position() - tail_.position()));
}

void NumberRoll::reset() noexcept
{
    initialized_ = false;
    rolling_ = false;
    prev_ = 0;
    curr_ = 0;
    startMs_ = 0U;
}

/**
 * @brief 喂入最新数值，发生有效变化时启动 180 ms 滚动动画
 * @param value: 新数值
 * @param nowMs: 当前单调时间（ms）
 */
void NumberRoll::update(int32_t value, uint32_t nowMs) noexcept
{
    if (!initialized_) {
        initialized_ = true;
        prev_ = value;
        curr_ = value;
        rolling_ = false;
        return;
    }
    if (value != curr_) {
        prev_ = curr_;
        curr_ = value;
        startMs_ = nowMs;
        rolling_ = true;
    } else if (rolling_ && ((nowMs - startMs_) >= kNumberRollMs)) {
        rolling_ = false;
        prev_ = curr_;
    }
}

bool NumberRoll::active(uint32_t nowMs) const noexcept
{
    return rolling_ && ((nowMs - startMs_) < kNumberRollMs);
}

uint16_t NumberRoll::progressQ10(uint32_t nowMs) const noexcept
{
    if (!rolling_) {
        return kEaseScale;
    }
    return easeOutCubic(nowMs - startMs_, kNumberRollMs);
}

void SquishAnim::trigger(uint32_t nowMs) noexcept
{
    startMs_ = nowMs;
    active_ = true;
}

void SquishAnim::clear() noexcept
{
    active_ = false;
}

bool SquishAnim::pollActive(uint32_t nowMs) noexcept
{
    if (!active_) {
        return false;
    }
    if ((nowMs - startMs_) >= kSquishDurationMs) {
        active_ = false;
        return false;
    }
    return true;
}

int16_t SquishAnim::insetPx(uint32_t nowMs) const noexcept
{
    if (!active_) {
        return 0;
    }
    const uint32_t elapsed = nowMs - startMs_;
    if (elapsed >= kSquishDurationMs) {
        return 0;
    }
    if (elapsed < kSquishPressMs) {
        return lerpFixed(0, kSquishMaxPx, easeOutCubic(elapsed, kSquishPressMs));
    }
    const uint32_t reboundElapsed = elapsed - kSquishPressMs;
    const uint32_t reboundDur = kSquishDurationMs - kSquishPressMs;
    return lerpFixed(kSquishMaxPx, 0, easeOutCubic(reboundElapsed, reboundDur));
}

/**
 * @brief 启动一次页面过渡动画
 * @param newKind: 过渡类型
 * @param from: 离开页
 * @param to: 进入页
 * @param anchor: 图标锚点矩形
 * @param nowMs: 起始单调时间（ms）
 * @param durMs: 过渡时长（ms）
 */
void PageTransition::start(TransitionKind newKind, OledPage from, OledPage to, Rect anchor,
                           uint32_t nowMs, uint32_t durMs) noexcept
{
    const bool reverse =
        (kind == TransitionKind::kExpandFromIcon && newKind == TransitionKind::kCollapseToIcon) ||
        (kind == TransitionKind::kCollapseToIcon && newKind == TransitionKind::kExpandFromIcon);
    const auto elapsed = nowMs - startMs;
    if (reverse && from == toPage && to == fromPage && anchor == iconRect && elapsed < durationMs) {
        startMs = nowMs - (durationMs - elapsed);
        kind = newKind;
        fromPage = from;
        toPage = to;
        return;
    }
    kind = newKind;
    fromPage = from;
    toPage = to;
    iconRect = anchor;
    startMs = nowMs;
    durationMs = (durMs == 0U) ? kPageTransitionMs : durMs;
}

void PageTransition::clear() noexcept
{
    kind = TransitionKind::kNone;
}

bool PageTransition::pollActive(uint32_t nowMs) noexcept
{
    if (kind == TransitionKind::kNone) {
        return false;
    }
    if ((nowMs - startMs) >= durationMs) {
        kind = TransitionKind::kNone;
        return false;
    }
    return true;
}

uint16_t PageTransition::progressQ10(uint32_t nowMs) const noexcept
{
    if (kind == TransitionKind::kNone) {
        return kEaseScale;
    }
    return easeInOutCubic(nowMs - startMs, durationMs);
}

TransitionPose PageTransition::pose(uint32_t nowMs, Rect screen) const noexcept
{
    if (kind == TransitionKind::kNone) {
        return {.viewport = screen};
    }
    const uint32_t elapsed = std::min(nowMs - startMs, durationMs);
    const uint32_t openMs =
        kind == TransitionKind::kCollapseToIcon ? durationMs - elapsed : elapsed;
    const uint16_t p = easeInOutCubic(openMs, durationMs);
    const uint32_t contentMs = openMs > kContentStaggerMs ? openMs - kContentStaggerMs : 0U;
    const uint32_t contentDuration =
        durationMs > kContentStaggerMs ? durationMs - kContentStaggerMs : 0U;
    const int16_t lift =
        lerpFixed(kTransitionContentLiftPx, 0, easeInOutCubic(contentMs, contentDuration));
    if (kind == TransitionKind::kSlideLeft) {
        return {.viewport = {lerpFixed(screen.w, screen.x, p), screen.y, screen.w, screen.h},
                .contentOffsetY = lift};
    }
    return {.viewport = {lerpFixed(iconRect.x, screen.x, p), lerpFixed(iconRect.y, screen.y, p),
                         lerpFixed(iconRect.w, screen.w, p), lerpFixed(iconRect.h, screen.h, p)},
            .contentOffsetY = lift};
}

int16_t PageTransition::rowOffsetY(uint32_t nowMs, uint8_t rowIdx) const noexcept
{
    if (kind == TransitionKind::kNone) {
        return 0;
    }
    const uint32_t elapsed = std::min(nowMs - startMs, durationMs);
    const uint32_t openMs =
        kind == TransitionKind::kCollapseToIcon ? durationMs - elapsed : elapsed;
    const uint32_t delayMs = (static_cast<uint32_t>(rowIdx) + 1U) * kContentStaggerMs;
    if (openMs <= delayMs) {
        return kTransitionContentLiftPx;
    }
    const uint32_t rowDur = (durationMs > delayMs) ? (durationMs - delayMs) : 1U;
    return lerpFixed(kTransitionContentLiftPx, 0, easeInOutCubic(openMs - delayMs, rowDur));
}

} // namespace app::oled
