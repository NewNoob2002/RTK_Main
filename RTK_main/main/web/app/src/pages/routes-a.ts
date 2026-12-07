// 路由分片：firmware、system、system/factory（WV2-P4a）。另一分片的路由返回 null。
import type { PageMounter } from "./context";
import { factory } from "./factory";
import { certs } from "./certs";
import { firmware } from "./firmware";
import { system } from "./system";

/** Mounts only the firmware and maintenance routes owned by this slice. */
export const mountA: PageMounter = (ctx) => {
    switch (ctx.route) {
        case "firmware": return firmware(ctx);
        case "system": return system(ctx);
        case "system/certs": return certs(ctx);
        case "system/factory": return factory(ctx);
        default: return null;
    }
};
