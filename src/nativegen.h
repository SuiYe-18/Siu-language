/* Siu native backend (M1): resolved AST -> x64 machine code -> hand-written PE32+ .exe.
 *
 * Pipeline: Siu AST -> x64 machine code -> hand-written PE (no embedded
 *           exepc_runtime.bin, no .siud section, no interpreter container).
 *
 * Only the M1 subset is supported; constructs out of scope are always
 * reported through diags as SEV_ERROR(SIU-E0403), with no silent downgrade.
 * On success the native exe is written to out_exe and true is returned;
 * on failure / unsupported input false is returned (diags already filled).
 *
 * The PE layout / import table recipe is adapted from build_idata() in
 * D:\CBBC\src\pe.c and D:\CBBC\src\codegen.c; see
 * build/nativecodegen/01_cbbc_assessment.md.
 */
#ifndef SIU_NATIVEGEN_H
#define SIU_NATIVEGEN_H

#include <stddef.h>
#include <stdbool.h>
#include "diag.h"

/* entry_path: entry .siu file; out_exe: output exe path;
 * sources: SourceSet owned by the caller (the resolver registers source
 * files into it for diagnostic rendering).
 * On failure, errors are appended to diags. */
bool siu_native_build(const char *entry_path, DiagList *diags,
                      const char *out_exe, SourceSet *sources);

#endif /* SIU_NATIVEGEN_H */
