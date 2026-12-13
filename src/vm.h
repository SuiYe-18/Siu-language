/* Siu virtual machine interface (docs/05 section 4-6)
 * Hard rule: Siu function calls always go through the heap-allocated frame
 * stack; C recursion is never used; all errors come back through full diagnostics.
 */
#ifndef SIU_VM_H
#define SIU_VM_H

#include <stdint.h>
#include <stdbool.h>
#include "status.h"
#include "value.h"
#include "diag.h"
#include "bytecode.h"

typedef struct VM VM;

VM  *vm_new(Program *prog, int64_t step_limit, bool trace_mode);
void vm_free(VM *vm);

/* Run the entry module; returns S_OK on normal completion. On failure
 * vm_has_error() is true. */
Status vm_run(VM *vm, Value *result);

/* Run the given module (by index into modules), used for module initialization. */
Status vm_run_module(VM *vm, int module_index, Value *out);

/* Used by standard library callbacks (list.map and others). A Siu closure
 * pushes a new frame and runs in place until it returns. */
Status vm_call_value(VM *vm, Value fn, int argc, const Value *argv,
                     const Span *call_span, Value *out);

bool              vm_has_error(const VM *vm);
const Diagnostic *vm_error(const VM *vm);
void              vm_clear_error(VM *vm);

/* Emit a runtime diagnostic; returns S_ERR so callers can write
 * `return vm_raise(...)`. */
Status vm_raise(VM *vm, const Span *span, const char *code, const char *fmt, ...);
/* Emit SIU-E9000 (internal error); msg must be human-readable; internal_id
 * looks like "vm-bad-opcode". */
Status vm_internal(VM *vm, const char *internal_id, const char *fmt, ...);

const Span *vm_current_span(const VM *vm);

/* Program arguments (used by env.args; excludes the script name) */
void    vm_set_argv(VM *vm, int argc, char **argv);
int     vm_argc(const VM *vm);
char  **vm_argv(VM *vm);

Program *vm_program(VM *vm);

/* Source access: assert expression text and diagnostic rendering both depend on it */
void  vm_set_sources(VM *vm, SourceSet *sources);
bool  vm_span_text(VM *vm, const Span *span, char *buf, size_t cap);

/* --no-warn and runtime warning counts (used by mod_diag.warn) */
void  vm_set_no_warn(VM *vm, bool value);
bool  vm_no_warn(const VM *vm);
void  vm_add_suppressed_warning(VM *vm, int n);
int   vm_suppressed_warnings(const VM *vm);

/* os.exit: stop immediately; the exit code is returned as-is (no diagnostics printed) */
void  vm_signal_exit(VM *vm, int code);
bool  vm_exited(const VM *vm);
int   vm_exit_code(const VM *vm);

#endif /* SIU_VM_H */
