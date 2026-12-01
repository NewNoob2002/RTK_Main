// 路由分片：firmware、system、system/factory（WV2-P4a）。另一分片的路由返回 null。
import type { PageMounter } from "./context";

/** Mounts routes owned by this slice; unimplemented routes fall back to the shared placeholder. */
export const mountA: PageMounter = () => null;
