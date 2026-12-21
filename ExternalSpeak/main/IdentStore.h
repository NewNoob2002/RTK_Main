// 外置喇叭 fctry NVS 分区产品信息平台存储层。
// 仅由控制任务调用；不提供擦除命令，分区缺失时安静降级。
#pragma once

#include "Ident.h"

/**
 * @brief 初始化 fctry 分区并加载产品信息（只尝试一次，分区缺失不报错不重试）
 * @note 正常模式与仅充电模式都可调用，确保 GET 与遥测可用
 */
void ident_store_init(void);

/**
 * @brief 返回缓存的产品信息快照
 * @retval 不可变快照指针（生命周期为整个程序运行期）
 */
const ident_data_t *ident_store_get(void);

/**
 * @brief 执行写一次持久化（未配置写入并最后置 prov=1；同值幂等；不同值冲突）
 * @param req: 已校验的产品信息请求
 * @retval ident_apply_result_t 写入结果
 * @note 仅控制任务在正常模式下调用
 */
ident_apply_result_t ident_store_write(const ident_data_t *req);
