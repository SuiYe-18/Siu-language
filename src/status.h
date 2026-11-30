/* Siu 统一状态码（docs/07 §4）
 * SIU_OK  = 0 成功
 * SIU_ERR = 1 失败；失败细节放在 DiagList 或 VM 的诊断对象里
 * 注意：不要用 S_OK/S_ERR —— Windows SDK 里 S_OK 是宏，会发生名称冲突。
 */
#ifndef SIU_STATUS_H
#define SIU_STATUS_H

typedef enum Status {
    SIU_OK  = 0,
    SIU_ERR = 1
} Status;

#endif /* SIU_STATUS_H */
