/* Siu 语言版本与限制常量（z 单一事实来源）
 * 作者：SuiYe_TR
 */
#ifndef SIU_VERSION_H
#define SIU_VERSION_H

#define SIU_VERSION        "0.1.0"
#define SIU_AUTHOR         "SuiYe_TR"
#define SIU_BC_VERSION     1

/* 硬限制（docs/05 §9） */
#define SIU_MAX_CALL_DEPTH   1000
#define SIU_MAX_LOCALS       65535
#define SIU_MAX_CONSTANTS    1048576
#define SIU_MAX_CODE         1048575
#define SIU_MAX_DIAGS        1000
#define SIU_MAX_JSON_DEPTH   200
#define SIU_MAX_SOURCE_BYTES (64u * 1024u * 1024u)
#define SIU_MAX_IDENT        255
#define SIU_MAX_PARSE_DEPTH  256
#define SIU_MAX_REGEX_DEPTH  64
#define SIU_MAX_HEADER_BYTES (16u * 1024u * 1024u)
#define SIU_MAX_PAYLOAD_BYTES (256u * 1024u * 1024u)
#define SIU_MAX_RENDER_LINE  160
#define SIU_DEFAULT_MAX_ERRORS 20

#endif /* SIU_VERSION_H */
