/* Siu 字节码容器与程序模型（docs/05）
 * 指令集固定 48 条（0..47）；.siuc 为自包含容器。
 */
#ifndef SIU_BYTECODE_H
#define SIU_BYTECODE_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "diag.h"
#include "value.h"
#include "common.h"

typedef enum Opcode {
    OP_HALT = 0,
    OP_CONST = 1,
    OP_LOAD_LOCAL = 2,
    OP_STORE_LOCAL = 3,
    OP_LOAD_UPVAL = 4,
    OP_STORE_UPVAL = 5,
    OP_LOAD_BUILTIN = 6,
    OP_POP = 7,
    OP_DUP = 8,
    OP_MAKE_LIST = 9,
    OP_MAKE_MAP = 10,
    OP_MAKE_CLOSURE = 11,
    OP_GET_FIELD = 12,
    OP_SET_FIELD = 13,
    OP_GET_INDEX = 14,
    OP_SET_INDEX = 15,
    OP_ADD = 16,
    OP_SUB = 17,
    OP_MUL = 18,
    OP_DIV = 19,
    OP_MOD = 20,
    OP_NEG = 21,
    OP_NOT = 22,
    OP_EQ = 23,
    OP_NE = 24,
    OP_LT = 25,
    OP_LE = 26,
    OP_GT = 27,
    OP_GE = 28,
    OP_CONCAT = 29,
    OP_JUMP = 30,
    OP_JUMP_IF_FALSE = 31,
    OP_JUMP_IF_TRUE = 32,
    OP_CALL = 33,
    OP_RETURN = 34,
    OP_RETURN_NIL = 35,
    OP_ITER_NEW = 36,
    OP_ITER_NEXT = 37,
    OP_IMPORT = 38,
    OP_CHECK_BOOL = 39,
    OP_NOP = 40,
    OP_NEWCELL = 41,   /* 槽 i 若已装箱，把它换成新 cell（沿用旧值）；未装箱 no-op */
    OP_BAND = 42,      /* pop b,a → push：按位与；两操作数必须 int，否则 E0501 */
    OP_BOR = 43,       /* pop b,a → push：按位或；类型规则同 BAND */
    OP_BXOR = 44,      /* pop b,a → push：按位异或；类型规则同 BAND */
    OP_BNOT = 45,      /* pop a → push：按位取反（=-a-1）；操作数必须 int，否则 E0501 */
    OP_SHL = 46,       /* pop b,a → push：a 当 uint64 左移 b 位截回 int64；
                        * 操作数非 int → E0501；移位量 b 非 int 或不在 0..63 → E0520 */
    OP_SHR = 47,       /* pop b,a → push：算术右移（符号位扩展）；
                        * 操作数非 int → E0501；移位量 b 非 int 或不在 0..63 → E0520 */
    OP__COUNT
} Opcode;

const char *opcode_name(int op);

typedef struct Insn {
    int op;        /* Opcode */
    int operand;   /* -1 表示无操作数 */
    int span;      /* Span 表下标；-1 表示无 */
} Insn;

typedef struct UpvalDesc {
    bool from_local;
    int  index;
} UpvalDesc;

typedef struct ExportDesc {
    char *name;
    int   slot;
} ExportDesc;

typedef struct Proto {
    char       *name;
    int         arity;        /* 固定参数个数 */
    int         nparams;
    char      **params;
    int         nlocals;
    uint8_t    *boxed;        /* nlocals：是否装箱 */
    UpvalDesc  *upvals;
    int         nupvals;
    ExportDesc *exports;
    int         nexports;
    int         max_stack;
    Insn       *code;
    int         ncode;
    Value      *consts;
    int         nconsts;
} Proto;

typedef struct ModuleDesc {
    char *path;
    char *name;
    int   proto;       /* protos 下标 */
    bool  is_entry;
} ModuleDesc;

typedef struct Program {
    Span       *spans;
    int         nspans;
    Proto      *protos;
    int         nprotos;
    ModuleDesc *modules;
    int         nmodules;
    char       *entry;        /* 入口模块名 */
    char       *source_root;
    StrPool    *pool;
} Program;

Program      *program_new(StrPool *pool);
void          program_free(Program *p);
const Span   *program_span(const Program *p, int index);
Proto        *program_find_proto(Program *p, const char *name);
int           program_module_index(const Program *p, const char *name);
int           program_entry_module(const Program *p);

typedef struct WriteInfo {
    const char *entry_path;    /* 写进 header 的 "entry" */
    const char *source_root;
} WriteInfo;

/* 原子写入：临时文件 + 改名。失败时 errbuf 写系统原因，返回 false（不产生半截文件）。 */
bool program_write_siuc(Program *p, const char *out_path, const WriteInfo *info,
                        char *errbuf, size_t errcap);

/* 读取并校验；任何失败都写入 diags（E0801..E0804），返回 NULL。 */
Program *program_read_siuc(const char *path, DiagList *diags, SourceSet *sources);

/* 从内存中的 .siuc 字节解析（PE 产物运行期 rt_main 使用）。
 * label 用于错误消息（如 "<embedded>"）。失败写 diags(E0801..E0804) 返回 NULL。 */
Program *program_read_siuc_mem(const unsigned char *raw, size_t sz, const char *label,
                               DiagList *diags, SourceSet *sources);

/* 校验指令合法性（opcode 越界/跳转越界/常量下标越界/槽越界），返回 NULL 表示通过，
 * 否则返回描述文本（由调用方转成 E0804）。 */
const char *program_validate(Program *p);

/* CRC32（标准多项式 0xEDB88320） */
uint32_t siu_crc32(const unsigned char *data, size_t len);

#endif /* SIU_BYTECODE_H */
