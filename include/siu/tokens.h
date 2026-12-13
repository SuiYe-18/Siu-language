/* `siu tokens <file.siu> [--json]` - docs/08 sec 3 machine-readable token stream contract.
 *
 * This header is the sole public entry point for the tokens subcommand; kind string projection see docs/08 sec 1.
 * This module performs no semantic checking: lexical errors are recorded in DiagList by the lexer; this module only
 * prints the token stream to stdout per contract and renders diagnostics to stderr.
 */
#ifndef SIU_TOKENS_H
#define SIU_TOKENS_H

typedef struct SourceSet SourceSet;

/* Public kind strings (docs/08 sec 1.10). Falls back to "ERROR" when TokenKind is unknown. */
const char *siu_token_kind_name(int kind);

/* Run `siu tokens <file> [--json]`.
 * json_mode != 0: one JSON object per line on stdout (field order see docs/08 sec 3.2);
 * json_mode == 0: human-readable table on stdout.
 * Returns the process exit code:
 *   0  success (no lexical errors)
 *   64 usage error (missing file / extra file / unknown option - intercepted first by main.c, handled here as fallback)
 *   65 lexical error (stdout still emits the full token stream; diagnostics go to stderr)
 *   66 input file does not exist / is not readable (SIU-E0601)
 *   74 read failure or over the 64 MiB limit (SIU-E0602)
 */
int siu_cmd_tokens(const char *file, int json_mode, SourceSet *sources);

#endif /* SIU_TOKENS_H */
