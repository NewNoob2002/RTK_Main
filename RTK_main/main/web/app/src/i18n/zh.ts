// 只翻译界面标签，协议键和值由调用方原样显示。
import type { MessageKey } from "./en";

export const zh = {
    title: "SingularXYZ RTK",
    connecting: "正在连接",
    online: "已连接",
    offline: "离线",
    left: "会话已关闭",
    exit: "正在返回蓝牙模式",
    idle: "会话因空闲结束",
    reboot: "接收机正在重启",
    freset: "恢复出厂设置后接收机正在重启",
    device: "设备",
    capabilities: "能力",
    configuration: "配置",
    status: "状态",
    theme: "主题",
    light: "浅色",
    dark: "深色",
    system: "跟随系统",
    unavailable: "不可用",
} satisfies Record<MessageKey, string>;
