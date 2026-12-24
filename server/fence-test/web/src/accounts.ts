// 设备账户的纯文本处理，不依赖 DOM，便于单测。
export interface IssuedAccount {
  sn: string;
  password: string;
}

/** 每行、逗号或空白分隔的 SN；去重并保持输入顺序。 */
export function parseSnList(text: string): string[] {
  return [...new Set(text.split(/[\s,，;；]+/).filter(Boolean))];
}

export function accountsCsv(rows: IssuedAccount[], host: string, port: number): string {
  // SN 与密码均由服务端限制为字母、数字、- 和 _ 且不以 - 开头，无需转义；BOM 供 Excel 识别 UTF-8。
  return "\uFEFF" + ["SN,MQTT 用户名,MQTT 密码,地址,端口", ...rows.map((r) => [r.sn, r.sn, r.password, host, port].join(","))].join("\r\n") + "\r\n";
}
