// 生产启动步骤顺序和失败策略，主机测试用相同表项代入替身。
// kContinue：组件失败只记录并跳过；kDegrade：内存绑定、链路执行器等公共基础失败，先回落另一种射频，
// 仍失败才进入 console-only（ADR-0011 §7.2）。
// 本文件只声明步骤，调用线程约束见 BootSteps.hpp。
#if defined(CONFIG_RTK_FAMILY_ESP32_4M) || defined(CONFIG_RTK_FAMILY_ESP32_8M)
// 新产品族按 PN 识别板型（ADR-0032 §1），须在 identify 之前初始化 NVS（earlyConfig）。
BOOT_STEP(earlyConfig, stepEarlyConfig, kDegrade)
BOOT_STEP(identify, stepIdentify, kContinue)
BOOT_STEP(power, stepPower, kContinue)
BOOT_STEP(banner, stepBanner, kContinue)
#else
BOOT_STEP(identify, stepIdentify, kContinue)
BOOT_STEP(power, stepPower, kContinue)
BOOT_STEP(banner, stepBanner, kContinue)
BOOT_STEP(earlyConfig, stepEarlyConfig, kDegrade)
#endif
BOOT_STEP(radio, stepRadio, kContinue)
BOOT_STEP(contexts, stepContexts, kDegrade)
BOOT_STEP(console, stepConsole, kContinue)
BOOT_STEP(alloc, stepAlloc, kDegrade)
BOOT_STEP(bind, stepBind, kDegrade)
BOOT_STEP(seal, stepSeal, kDegrade)
BOOT_STEP(debug, stepDebug, kContinue)
BOOT_STEP(storage, stepStorage, kContinue)
BOOT_STEP(system, stepSystem, kContinue)
BOOT_STEP(link, stepLink, kDegrade)
BOOT_STEP(io, stepIo, kContinue)
BOOT_STEP(net, stepNet, kContinue)
BOOT_STEP(started, stepStarted, kDegrade)
