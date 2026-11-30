// 英文词典定义唯一的界面文案键集合。
export const en = {
    title: "SingularXYZ RTK",
    connecting: "Connecting",
    online: "Connected",
    offline: "Offline",
    left: "Session closed",
    exit: "Returning to Bluetooth mode",
    idle: "Session ended due to inactivity",
    reboot: "Receiver restarting",
    freset: "Receiver restarting after factory reset",
    device: "Device",
    capabilities: "Capabilities",
    configuration: "Configuration",
    status: "Status",
    theme: "Theme",
    light: "Light",
    dark: "Dark",
    system: "System",
    unavailable: "Unavailable",
} as const;
export type MessageKey = keyof typeof en;
