// 路由分片：gnss、output、network、ntrip、bluetooth、diagnostics（WV2-P4b）。另一分片的路由返回 null。
import { bluetoothPage } from "./bluetooth";
import type { PageMounter } from "./context";
import { diagnosticsPage } from "./diagnostics";
import { fencePage } from "./fence";
import { gnssPage } from "./gnss";
import { networkPage } from "./network";
import { ntripPage } from "./ntrip";
import { outputPage } from "./output";

/** Mounts routes owned by this slice; routes belonging to another slice return null. */
export const mountB: PageMounter = (ctx) => {
    switch (ctx.route) {
        case "gnss": return gnssPage(ctx);
        case "output": return outputPage(ctx);
        case "network": return networkPage(ctx);
        case "ntrip": return ntripPage(ctx);
        case "bluetooth": return bluetoothPage(ctx);
        case "fence": return fencePage(ctx);
        case "diagnostics": return diagnosticsPage(ctx);
        default: return null;
    }
};
