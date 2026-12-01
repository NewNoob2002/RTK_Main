// 路由分片：gnss、output、network、ntrip、bluetooth、diagnostics（WV2-P4b）。另一分片的路由返回 null。
import type { PageMounter } from "./context";

/** Mounts routes owned by this slice; unimplemented routes fall back to the shared placeholder. */
export const mountB: PageMounter = () => null;
