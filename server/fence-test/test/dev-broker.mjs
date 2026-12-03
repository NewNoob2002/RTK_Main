// 本地联调用最小 MQTT broker（aedes，匿名，无持久化）。仅用于开发/测试，勿暴露公网。
import aedesPkg from "aedes";
import { createServer } from "node:net";
const aedes = aedesPkg.createBroker ? aedesPkg.createBroker() : new aedesPkg();
const port = Number(process.env.PORT ?? 1883);
const host = process.env.HOST ?? "127.0.0.1";
createServer(aedes.handle).listen(port, host, () => console.log(`dev broker mqtt://${host}:${port}`));
