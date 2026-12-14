/* Siu bytecode container and program model (docs/05)
 * The instruction set is fixed at 48 opcodes (0..47); .sgi (formerly .siuc) is a self-contained
 * binary container: header flags say whether each section is LZ-packed and byte-whitened, so the
 * image stays opaque and does not expose paths, module names or constants as plain text.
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
    OP_NEWCELL = 41,   /* If slot i is already boxed, replace it with a new cell (keeping the old value); no-op if unboxed */
    OP_BAND = 42,      /* pop b,a -> push: bitwise AND; both operands must be int, otherwise E0501 */
    OP_BOR = 43,       /* pop b,a -> push: bitwise OR; type rules same as BAND */
    OP_BXOR = 44,      /* pop b,a -> push: bitwise XOR; type rules same as BAND */
    OP_BNOT = 45,      /* pop a -> push: bitwise NOT (=-a-1); operand must be int, otherwise E0501 */
    OP_SHL = 46,       /* pop b,a -> push: shift a left by b bits as uint64, truncate back to int64;
                        * non-int operand -> E0501; shift amount b non-int or outside 0..63 -> E0520 */
    OP_SHR = 47,       /* pop b,a -> push: arithmetic right shift (sign extension);
                        * non-int operand -> E0501; shift amount b non-int or outside 0..63 -> E0520 */
    OP__COUNT
} Opcode;

const char *opcode_name(int op);

typedef struct Insn {
    int op;        /* Opcode */
    int operand;   /* -1 means no operand */
    int span;      /* index into the Span table; -1 means none */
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
    int         arity;        /* number of fixed parameters */
    int         nparams;
    char      **params;
    int         nlocals;
    uint8_t    *boxed;        /* nlocals: whether each local is boxed */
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
    int   proto;       /* index into protos */
    bool  is_entry;
} ModuleDesc;

typedef struct Program {
    Span       *spans;
    int         nspans;
    Proto      *protos;
    int         nprotos;
    ModuleDesc *modules;
    int         nmodules;
    char       *entry;        /* entry module name */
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
    const char *entry_path;    /* the "entry" value written into the header */
    const char *source_root;
} WriteInfo;

/* Atomic write: temp file + rename. On failure, errbuf receives the system reason; returns false (no partial file is left behind). */
bool program_write_siuc(Program *p, const char *out_path, const WriteInfo *info,
                        char *errbuf, size_t errcap);

/* Read and validate; any failure is recorded in diags (E0801..E0804) and returns NULL. */
Program *program_read_siuc(const char *path, DiagList *diags, SourceSet *sources);

/* Decode a .sgi container (CRC + LZ + whitening) and print header and payload
 * as indented JSON. Returns false and fills errbuf on a malformed file. */
bool siu_bc_dump(const char *path, FILE *out, char *errbuf, size_t errcap);

/* Parse in-memory .siuc bytes (used at runtime by rt_main for PE artifacts).
 * label identifies the source in error messages (e.g. "<embedded>"). On failure, writes diags (E0801..E0804) and returns NULL. */
Program *program_read_siuc_mem(const unsigned char *raw, size_t sz, const char *label,
                               DiagList *diags, SourceSet *sources);

/* Validate instruction legality (opcode out of range, jump out of range, constant index out of
 * range, slot out of range); NULL means valid, otherwise returns a description (caller maps it to E0804). */
const char *program_validate(Program *p);

/* CRC32 (standard polynomial 0xEDB88320) */
uint32_t siu_crc32(const unsigned char *data, size_t len);

#endif /* SIU_BYTECODE_H */
