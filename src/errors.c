/* Siu error catalog (single source of truth, docs/03 §3)
 * 76 SIU-E plus 4 SIU-W, 80 entries in total; sorted ascending by code string
 * so that `explain --list` stays ordered. This file does no rendering at all;
 * it only provides structured records.
 */
#include "errors.h"

#include <string.h>

/* ---- E01xx lex ---- */
static const char *e0101_causes[] = {
    "The source contains a character the lexer does not recognize, such as '@', '$', or a non-ASCII identifier character",
};
static const char *e0101_fixes[] = {
    "Use only ASCII letters, digits and underscores in names, and never let a name start with a digit",
    "When a special symbol is needed, use a built-in operator instead (concatenate strings with '..')",
};
static const char *e0101_related[] = { SIU_E0106, SIU_E0201 };

static const char *e0102_causes[] = {
    "A string was opened but the closing quote never appears",
    "The closing quote was accidentally typed as a full-width quote",
};
static const char *e0102_fixes[] = {
    "Append the closing double quote at the end of the string",
    "Check whether a newline slipped into the string (write \\n for a line break)",
};
static const char *e0102_related[] = { SIU_E0103, SIU_E0203 };

static const char *e0103_causes[] = {
    "A string contains a backslash escape that is not registered",
};
static const char *e0103_fixes[] = {
    "The only valid escapes are \\n \\t \\r \\\\ \\\" \\'",
    "Write two backslashes to produce one literal backslash",
};
static const char *e0103_related[] = { SIU_E0102 };

static const char *e0104_causes[] = {
    "The numeric literal is malformed, for example no digit after the decimal point or two decimal points",
};
static const char *e0104_fixes[] = {
    "A float needs digits on both sides: write 1.0 rather than 1.; write 0.5 rather than .5",
    "Do not put spaces or underscores inside a number",
};
static const char *e0104_related[] = { SIU_E0108 };

static const char *e0105_causes[] = {
    "A block comment was opened with /* and never closed with */",
};
static const char *e0105_fixes[] = {
    "Add */ where the comment ends",
    "When commenting out large chunks temporarily, use single-line // comments so a missing close is less likely",
};
static const char *e0105_related[] = { SIU_E0203, SIU_E0205 };

static const char *e0106_causes[] = {
    "The file is not valid UTF-8 (commonly caused by Windows Notepad saving it as GBK)",
};
static const char *e0106_fixes[] = {
    "Re-save the file as UTF-8 in your editor",
    "In Windows Notepad, pick UTF-8 as the encoding in Save As",
};
static const char *e0106_related[] = { SIU_E0601 };

static const char *e0107_causes[] = {
    "An identifier (variable or function name) exceeds 255 characters",
};
static const char *e0107_fixes[] = {
    "Shorten the name while keeping it meaningful",
    "Split a long name into several short variables",
};
static const char *e0107_related[] = { SIU_E0401 };

static const char *e0108_causes[] = {
    "An integer literal exceeds the signed 64-bit range (about +/-9.2x10^18)",
};
static const char *e0108_fixes[] = {
    "Switch to a float literal (write it in the form 1.0)",
    "Split the value across several computations, or confirm that a number this large is really needed",
};
static const char *e0108_related[] = { SIU_E0511 };

/* ---- E02xx parse ---- */
static const char *e0201_causes[] = {
    "A token appears here that the grammar does not allow",
};
static const char *e0201_fixes[] = {
    "Check the previous line for a missing semicolon or closing bracket",
    "A statement or expression is expected to begin here",
};
static const char *e0201_related[] = { SIU_E0202, SIU_E0210 };

static const char *e0202_causes[] = {
    "The parser expected one token here but read a different one",
};
static const char *e0202_fixes[] = {
    "Insert the expected token at the position the diagnostic names",
    "Compare the two tokens named in the error against the code",
};
static const char *e0202_related[] = { SIU_E0201, SIU_E0205 };

static const char *e0203_causes[] = {
    "The file ended while a structure (bracket, block or string) was still open",
};
static const char *e0203_fixes[] = {
    "Add the missing closing token as the diagnostic instructs",
    "Check whether the most recent {, ( or \" was left unclosed",
};
static const char *e0203_related[] = { SIU_E0205, SIU_E0102, SIU_E0105 };

static const char *e0204_causes[] = {
    "The left-hand side of the assignment is not assignable (literals and computed results cannot be assigned to)",
};
static const char *e0204_fixes[] = {
    "Only variables, list indices and map fields can be assigned to",
    "To rebind a value, declare it again with let",
};
static const char *e0204_related[] = { SIU_E0512 };

static const char *e0205_causes[] = {
    "An opening bracket has no matching closing bracket",
};
static const char *e0205_fixes[] = {
    "Add the matching closing bracket at the opening position the note points to",
};
static const char *e0205_related[] = { SIU_E0203, SIU_E0202 };

static const char *e0206_causes[] = {
    "Two parameters of the same function share one name",
};
static const char *e0206_fixes[] = {
    "Give the later parameter a different name",
};
static const char *e0206_related[] = { SIU_E0302 };

static const char *e0207_causes[] = {
    "A reserved word (let/fn/if/for ...) was used as a variable name",
};
static const char *e0207_fixes[] = {
    "Pick another name, or append an underscore such as let_",
};
static const char *e0207_related[] = { SIU_E0301 };

static const char *e0208_causes[] = {
    "The in keyword is missing from a for loop",
};
static const char *e0208_fixes[] = {
    "Correct form: for x in list { ... }",
};
static const char *e0208_related[] = { SIU_E0513 };

static const char *e0209_causes[] = {
    "The fn keyword is followed directly by a parameter list with no function name",
};
static const char *e0209_fixes[] = {
    "Named function: fn name(params) { ... }",
    "Anonymous function: fn (params) { ... }",
};
static const char *e0209_related[] = { SIU_E0211 };

static const char *e0210_causes[] = {
    "A statement begins with a binary operator (+ - * ...)",
};
static const char *e0210_fixes[] = {
    "Move the operator to the end of the previous line so the expression forms one statement",
};
static const char *e0210_related[] = { SIU_E0201 };

static const char *e0211_causes[] = {
    "A bare block {} appears where an expression is required",
};
static const char *e0211_fixes[] = {
    "To use a block as a value, wrap it in a function: fn () { ... }()",
};
static const char *e0211_related[] = { SIU_E0209 };

static const char *e0212_causes[] = {
    "A map literal key is neither a string nor an identifier",
};
static const char *e0212_fixes[] = {
    "Valid forms: {\"key\": value} or {key: value}",
};
static const char *e0212_related[] = { SIU_E0504 };

static const char *e0213_causes[] = {
    "import is followed by something that is not recognized",
};
static const char *e0213_fixes[] = {
    "After import only a string path or a built-in module name such as math/str/list is allowed",
};
static const char *e0213_related[] = { SIU_E0306 };

/* ---- E03xx resolve ---- */
static const char *e0301_causes[] = {
    "A name is used that was never declared",
};
static const char *e0301_fixes[] = {
    "Declare the variable with let before using it",
    "When a similar name is suggested, fix the spelling accordingly",
};
static const char *e0301_related[] = { SIU_E0302, SIU_E0310 };

static const char *e0302_causes[] = {
    "let declares the same name twice in one scope",
};
static const char *e0302_fixes[] = {
    "Assign directly the second time instead of writing let again",
    "Or rename the later variable",
};
static const char *e0302_related[] = { SIU_E0206, SIU_W0303 };

static const char *e0303_causes[] = {
    "break appears outside a loop",
};
static const char *e0303_fixes[] = {
    "Move break into the for loop body",
    "To end a function early, use return",
};
static const char *e0303_related[] = { SIU_E0304, SIU_E0305 };

static const char *e0304_causes[] = {
    "continue appears outside a loop",
};
static const char *e0304_fixes[] = {
    "Move continue into the for loop body",
};
static const char *e0304_related[] = { SIU_E0303 };

static const char *e0305_causes[] = {
    "return appears outside a function (at module top level)",
};
static const char *e0305_fixes[] = {
    "Top level cannot return; wrap the logic in a fn",
};
static const char *e0305_related[] = { SIU_E0303 };

static const char *e0306_causes[] = {
    "The imported module path does not exist or is not on the allowed module whitelist",
};
static const char *e0306_fixes[] = {
    "Check the file path spelling and the directories that were searched",
    "Built-in whitelist: math str list map io fs path json time rand env hash re os fmt test diag",
};
static const char *e0306_related[] = { SIU_E0213, SIU_E0307 };

static const char *e0307_causes[] = {
    "Two or more modules import each other, forming a cycle",
};
static const char *e0307_fixes[] = {
    "Move the shared types and functions into a third common module",
    "Break one of the import edges",
};
static const char *e0307_related[] = { SIU_E0306 };

static const char *e0308_causes[] = {
    "export is followed by something other than a fn or let declaration",
};
static const char *e0308_fixes[] = {
    "export applies only to exported functions or constants: export fn f() {} / export let x = 1",
};
static const char *e0308_related[] = { SIU_E0311, SIU_E0310 };

static const char *e0310_causes[] = {
    "A name is accessed through a module that does not export it",
};
static const char *e0310_fixes[] = {
    "Add export to that declaration in the target module",
    "Pick the right one from the real exports listed in the note",
};
static const char *e0310_related[] = { SIU_E0308, SIU_E0301 };

static const char *e0311_causes[] = {
    "export appears inside a function body or block",
};
static const char *e0311_fixes[] = {
    "Move the export declaration to module top level",
};
static const char *e0311_related[] = { SIU_E0308 };

static const char *e0312_causes[] = {
    "A name introduced by import collides with an existing declaration in this module",
};
static const char *e0312_fixes[] = {
    "Alias it with as: import str as strlib",
    "Or rename one of the two sides",
};
static const char *e0312_related[] = { SIU_E0302 };

static const char *e0313_causes[] = {
    "The bytes list passed to fs.write_bytes has an element that is not int, or a value outside 0..255",
};
static const char *e0313_fixes[] = {
    "Use list<int> with every item in 0..255; for text use fs.write_text",
};
static const char *e0313_related[] = { SIU_E0604, SIU_E0501 };

static const char *e0314_causes[] = {
    "The n passed to str.chr(n) is not int, is <0, is >0x10FFFF, or falls inside the surrogate range 0xD800..0xDFFF",
};
static const char *e0314_fixes[] = {
    "Use str.chr(0x4F60) instead of a negative or surrogate value",
};
static const char *e0314_related[] = { SIU_E0501, SIU_E0503 };

/* ---- E04xx compile ---- */
static const char *e0401_causes[] = {
    "A function holds more than 65535 local variables",
};
static const char *e0401_fixes[] = {
    "Split the large function into several small ones",
};
static const char *e0401_related[] = { SIU_E0402, SIU_E0403 };

static const char *e0402_causes[] = {
    "The whole program holds more than 1048576 constants",
};
static const char *e0402_fixes[] = {
    "Load the data from an external file at run time, or split the source files",
};
static const char *e0402_related[] = { SIU_E0401 };

static const char *e0403_causes[] = {
    "The function is so long that a jump instruction exceeds its maximum distance",
};
static const char *e0403_fixes[] = {
    "Split the oversized function",
};
static const char *e0403_related[] = { SIU_E0401 };

static const char *e0404_causes[] = {
    "The number of diagnostics exceeds the render limit of a single compilation",
};
static const char *e0404_fixes[] = {
    "Fix the errors already listed and recompile",
    "Use --max-errors to change how many are displayed at once",
};
static const char *e0404_related[] = { SIU_E0701 };

static const char *e0405_causes[] = {
    "This construct is not implemented by the native backend (--emit=native) code generator",
};
static const char *e0405_fixes[] = {
    "Run the sample through siu run (interpreter/container route) for now",
    "Or add x86-64 code generation for this construct in the native backend",
};
static const char *e0405_related[] = { SIU_E0403 };

/* ---- E05xx runtime ---- */
static const char *e0501_causes[] = {
    "A string and a number were concatenated with '+'",
    "int and float were mixed directly in arithmetic",
};
static const char *e0501_fixes[] = {
    "Concatenate strings: str(a) .. str(b)",
    "Unify numeric types: float(a) + b",
};
static const char *e0501_related[] = { SIU_E0510, SIU_E0515 };

static const char *e0502_causes[] = {
    "The right operand of division or modulo evaluates to 0",
};
static const char *e0502_fixes[] = {
    "Check that the denominator is not 0 before dividing",
};
static const char *e0502_related[] = { SIU_E0511 };

static const char *e0503_causes[] = {
    "The index is outside the valid range of the list or string",
};
static const char *e0503_fixes[] = {
    "Check that the index lies within 0..len-1 before accessing it",
    "Use len() to obtain the length",
};
static const char *e0503_related[] = { SIU_E0514 };

static const char *e0504_causes[] = {
    "A key that does not exist in the map was used",
};
static const char *e0504_fixes[] = {
    "Test it first with map.has(m, k)",
    "Correct the spelling according to the similar key given in the note",
};
static const char *e0504_related[] = { SIU_E0310, SIU_E0514 };

static const char *e0505_causes[] = {
    "Parentheses call a value that is not a function",
};
static const char *e0505_fixes[] = {
    "Check whether the variable name is misspelled",
    "Confirm that the value before the parentheses really is of type fn",
};
static const char *e0505_related[] = { SIU_E0506, SIU_E0301 };

static const char *e0506_causes[] = {
    "The number of arguments passed does not match the declaration",
};
static const char *e0506_fixes[] = {
    "Add or remove arguments as the note instructs",
    "Compare the argument count against the function signature",
};
static const char *e0506_related[] = { SIU_E0505, SIU_E0515 };

static const char *e0507_causes[] = {
    "A nonexistent field was accessed on a type",
};
static const char *e0507_fixes[] = {
    "Correct it according to the similar field given in the note",
    "Confirm that the object really is the type you think it is",
};
static const char *e0507_related[] = { SIU_E0504, SIU_E0514 };

static const char *e0508_causes[] = {
    "The assert condition evaluated to false at run time",
};
static const char *e0508_fixes[] = {
    "Locate the expression named in the message and check its input data",
    "If a test failed, fix the implementation or the expectation",
};
static const char *e0508_related[] = { SIU_E0509, SIU_E0510 };

static const char *e0509_causes[] = {
    "The program called error() / test.fail() deliberately",
};
static const char *e0509_fixes[] = {
    "This is an intentional termination path chosen by the author; debug the business logic from the message",
};
static const char *e0509_related[] = { SIU_E0508 };
/* E0509 help_policy = none: the author meant it; never teach users to remove error() */

static const char *e0510_causes[] = {
    "if/while/a predicate requires bool but received another type",
};
static const char *e0510_fixes[] = {
    "Produce a bool by comparison: x == true, x != nil, len(x) > 0",
};
static const char *e0510_related[] = { SIU_E0501, SIU_E0515 };

static const char *e0511_causes[] = {
    "An integer operation overflowed the 64-bit range",
};
static const char *e0511_fixes[] = {
    "Compute with float instead",
    "Estimate and check the bounds before the operation",
};
static const char *e0511_related[] = { SIU_E0108, SIU_E0502 };

static const char *e0512_causes[] = {
    "Attempted to assign to a single character of a string by index",
};
static const char *e0512_fixes[] = {
    "Strings are immutable; build a new string by concatenation",
};
static const char *e0512_related[] = { SIU_E0204 };

static const char *e0513_causes[] = {
    "for iterated over a value that is not iterable",
};
static const char *e0513_fixes[] = {
    "Only list and str are iterable; for a map use map.keys(m) first",
};
static const char *e0513_related[] = { SIU_E0208, SIU_E0515 };

static const char *e0514_causes[] = {
    "A field, index or call was taken on nil",
};
static const char *e0514_fixes[] = {
    "Check for nil before use: if x != nil { ... }",
};
static const char *e0514_related[] = { SIU_E0503, SIU_E0504 };

static const char *e0515_causes[] = {
    "A stdlib function received an argument of the wrong type or an invalid value",
};
static const char *e0515_fixes[] = {
    "Fix the call using the which-argument/expected-type/actual-type details in the message",
    "Convert where needed with str()/int()/float()",
};
static const char *e0515_related[] = { SIU_E0506, SIU_E0510 };

static const char *e0516_causes[] = {
    "Recursion depth exceeds the virtual machine limit",
};
static const char *e0516_fixes[] = {
    "Rewrite the recursion as a loop plus an explicit stack",
    "Check whether the recursion lacks a base case",
};
static const char *e0516_related[] = { SIU_E0519 };

static const char *e0517_causes[] = {
    "NaN or infinity was converted to int",
};
static const char *e0517_fixes[] = {
    "Test with math.is_nan / math.is_inf before converting",
};
static const char *e0517_related[] = { SIU_E0515 };

static const char *e0518_causes[] = {
    "The text passed to json.parse is not valid JSON",
};
static const char *e0518_fixes[] = {
    "Use the line and column in the message to find the error",
    "Check that commas, quotes and brackets are properly paired",
};
static const char *e0518_related[] = { SIU_E0102, SIU_E0205 };

static const char *e0519_causes[] = {
    "The program execution step count exceeds the safety limit (usually an infinite loop)",
};
static const char *e0519_fixes[] = {
    "Check whether the loop has an exit condition",
    "Once the loop is known to terminate, disable the limit with --max-steps=0",
};
static const char *e0519_related[] = { SIU_E0516 };

static const char *e0520_causes[] = {
    "The right operand of << / >> is outside 0..63 (Siu int is 64-bit)",
};
static const char *e0520_fixes[] = {
    "Siu int is 64-bit; a shift count >= 64 is undefined and rejected by contract",
};
static const char *e0520_related[] = { SIU_E0501 };

/* ---- E06xx io ---- */
static const char *e0601_causes[] = {
    "The file does not exist, or the current user cannot read it",
};
static const char *e0601_fixes[] = {
    "Check the path spelling, the relative base directory and file permissions",
};
static const char *e0601_related[] = { SIU_E0602, SIU_E0604 };

static const char *e0602_causes[] = {
    "The file opened but reading failed midway",
};
static const char *e0602_fixes[] = {
    "Check whether another program holds an exclusive lock on the file",
    "Confirm that the disk and the permissions are healthy",
};
static const char *e0602_related[] = { SIU_E0601, SIU_E0603 };

static const char *e0603_causes[] = {
    "Writing the file failed (directory missing, disk full, read-only)",
};
static const char *e0603_fixes[] = {
    "Confirm that the target directory exists and is writable",
};
static const char *e0603_related[] = { SIU_E0602, SIU_E0604 };

static const char *e0604_causes[] = {
    "The path itself is invalid (a directory used as a file, illegal characters, a cross-volume move, ...)",
};
static const char *e0604_fixes[] = {
    "Check whether the path names a file or a directory",
    "Remove illegal characters from the path",
};
static const char *e0604_related[] = { SIU_E0601, SIU_E0603 };

/* ---- E07xx cli ---- */
static const char *e0701_causes[] = {
    "The command line contains an option this subcommand does not recognize",
};
static const char *e0701_fixes[] = {
    "Run siu help to list every option the subcommand accepts",
};
static const char *e0701_related[] = { SIU_E0704, SIU_E0702 };

static const char *e0702_causes[] = {
    "An option is missing the argument it requires",
};
static const char *e0702_fixes[] = {
    "Add the argument as the usage text describes",
};
static const char *e0702_related[] = { SIU_E0701 };

static const char *e0703_causes[] = {
    "Two options that cannot be combined appear together",
};
static const char *e0703_fixes[] = {
    "Keep only one of them as the diagnostic suggests",
};
static const char *e0703_related[] = { SIU_E0701 };

static const char *e0704_causes[] = {
    "The first positional argument is not a known subcommand",
};
static const char *e0704_fixes[] = {
    "See the siu help output for the available subcommands",
};
static const char *e0704_related[] = { SIU_E0701 };

/* ---- E08xx bytecode ---- */
static const char *e0801_causes[] = {
    "The file handed to the VM does not begin with the Siu bytecode magic number (it may be some other file)",
};
static const char *e0801_fixes[] = {
    "Compile with siu to produce a .sgi file first, then run it",
};
static const char *e0801_related[] = { SIU_E0802, SIU_E0804 };

static const char *e0802_causes[] = {
    "The bytecode version does not match the version the current interpreter supports",
};
static const char *e0802_fixes[] = {
    "Recompile with the current siu version",
    "Or upgrade the interpreter",
};
static const char *e0802_related[] = { SIU_E0801 };

/* E0803 help_policy = none: only a recompile is left, and the note says so */
static const char *e0803_causes[] = {
    "The bytecode CRC32 checksum does not match; the file was modified or corrupted",
};
static const char *e0803_fixes[] = {
    "Recompile with siu to produce a new .sgi file",
};
static const char *e0803_related[] = { SIU_E0804 };

static const char *e0804_causes[] = {
    "The bytecode structure is out of bounds or has an illegal field; the file is corrupted",
};
static const char *e0804_fixes[] = {
    "Recompile with siu build",
};
static const char *e0804_related[] = { SIU_E0803, SIU_E0801 };

/* ---- E10xx net ---- */
static const char *e1001_causes[] = {
    "The url has no host or no http(s):// prefix, or the platform has no HTTP backend: WinINet is missing on Windows, curl(1) is missing on Linux",
};
static const char *e1001_fixes[] = {
    "Pass a full url such as \"https://example.com/api\"",
    "On Linux install curl (apt install curl); the compiler needs no TLS stack of its own",
};
static const char *e1001_related[] = { SIU_E1002, SIU_E1003 };

static const char *e1002_causes[] = {
    "The HTTP request failed: the host is unreachable, TLS was rejected, the timeout expired, the server returned a status >= 400, or the url asked for wss:// while the Linux build has no TLS stack",
};
static const char *e1002_fixes[] = {
    "Check the host, the path and the request headers",
    "For a 4xx/5xx response, read the status code in the message",
};
static const char *e1002_related[] = { SIU_E1001 };

static const char *e1003_causes[] = {
    "The TCP connection could not be established, or the port could not be bound or resolved",
};
static const char *e1003_fixes[] = {
    "Check the host name and that the port is listening",
    "On Windows allow this program through the firewall; on Linux check that nothing else holds the port",
};
static const char *e1003_related[] = { SIU_E1004 };

static const char *e1004_causes[] = {
    "The handle does not name an open socket: it was closed already, belongs to the other protocol, or is out of range",
};
static const char *e1004_fixes[] = {
    "Keep the int returned by tcp_connect / tcp_listen / tcp_accept / udp_bind and close it once",
};
static const char *e1004_related[] = { SIU_E1003, SIU_E1005 };

static const char *e1005_causes[] = {
    "The socket read or write failed, or an argument is out of range (max_bytes, timeout_ms, port)",
};
static const char *e1005_fixes[] = {
    "Check that max_bytes is in 1..4194304 and timeout_ms in 0..3600000",
    "A closed peer shows up as an empty string from tcp_recv, not this error",
};
static const char *e1005_related[] = { SIU_E1003, SIU_E1004 };

/* ---- E9000 internal ---- */
/* E9000 help_policy = none: this is not a problem in the user's code */
static const char *e9000_causes[] = {
    "The interpreter hit an unexpected internal state (this is not a problem in your code)",
};
static const char *e9000_fixes[] = {
    "Report the internal error id to the author together with a minimal reproduction command",
};
static const char *e9000_related[] = { SIU_E0404 };

/* ---- W03xx resolve ---- */
static const char *w0301_causes[] = {
    "let declared a variable that is never read afterwards",
};
static const char *w0301_fixes[] = {
    "Remove the unused declaration, or actually use it",
    "When ignoring it intentionally, prefix the name with an underscore such as _x",
};
static const char *w0301_related[] = { SIU_W0303 };

static const char *w0302_causes[] = {
    "A statement follows a return and can never execute",
};
static const char *w0302_fixes[] = {
    "Remove the dead code, or move it before the return",
};
static const char *w0302_related[] = { SIU_E0305 };

static const char *w0303_causes[] = {
    "An inner declaration shadows an outer name; reads will see the inner one",
};
static const char *w0303_fixes[] = {
    "Rename the inner variable so the intent is clear",
};
static const char *w0303_related[] = { SIU_E0302, SIU_W0301 };

/* ---- W0901 runtime ---- */
static const char *w0901_causes[] = {
    "The program called diag.warn() at run time",
};
static const char *w0901_fixes[] = {
    "Handle the business warning according to its message",
};
static const char *w0901_related[] = { SIU_E0509 };

/* ---- Master table: strictly ascending by code string ---- */
static const ErrorInfo kErrors[81] = {
    { SIU_E0101, "lex", "Illegal character",
      "Unrecognized character '{char}' (U+{code})",
      e0101_causes, 1, e0101_fixes, 2, e0101_related, 2, "always" },
    { SIU_E0102, "lex", "Unterminated string",
      "The string has no closing quote",
      e0102_causes, 2, e0102_fixes, 2, e0102_related, 2, "always" },
    { SIU_E0103, "lex", "Illegal escape",
      "Invalid escape '{esc}' in the string",
      e0103_causes, 1, e0103_fixes, 2, e0103_related, 1, "always" },
    { SIU_E0104, "lex", "Malformed numeric literal",
      "Malformed numeric literal '{text}'",
      e0104_causes, 1, e0104_fixes, 2, e0104_related, 1, "always" },
    { SIU_E0105, "lex", "Unterminated block comment",
      "Block comment is not closed (missing '*/')",
      e0105_causes, 1, e0105_fixes, 2, e0105_related, 2, "always" },
    { SIU_E0106, "lex", "Source is not valid UTF-8",
      "The source file is not valid UTF-8 (byte {offset})",
      e0106_causes, 1, e0106_fixes, 2, e0106_related, 1, "always" },
    { SIU_E0107, "lex", "Identifier too long",
      "Identifier too long ({n} characters, limit 255)",
      e0107_causes, 1, e0107_fixes, 2, e0107_related, 1, "always" },
    { SIU_E0108, "lex", "Integer literal overflow",
      "Integer literal '{text}' exceeds the 64-bit range",
      e0108_causes, 1, e0108_fixes, 2, e0108_related, 1, "always" },

    { SIU_E0201, "parse", "Unexpected token",
      "'{token}' is not allowed here",
      e0201_causes, 1, e0201_fixes, 2, e0201_related, 2, "always" },
    { SIU_E0202, "parse", "Unexpected symbol",
      "Expected '{expected}' but found '{found}'",
      e0202_causes, 1, e0202_fixes, 2, e0202_related, 2, "always" },
    { SIU_E0203, "parse", "Unexpected end of file",
      "The file ends here unexpectedly: still missing '{expected}'",
      e0203_causes, 1, e0203_fixes, 2, e0203_related, 3, "always" },
    { SIU_E0204, "parse", "Invalid assignment target",
      "Cannot assign to {desc}",
      e0204_causes, 1, e0204_fixes, 2, e0204_related, 1, "always" },
    { SIU_E0205, "parse", "Unclosed bracket",
      "'{open}' is not closed",
      e0205_causes, 1, e0205_fixes, 1, e0205_related, 2, "always" },
    { SIU_E0206, "parse", "Duplicate parameter",
      "Parameter '{name}' is declared twice",
      e0206_causes, 1, e0206_fixes, 1, e0206_related, 1, "always" },
    { SIU_E0207, "parse", "Reserved word used as identifier",
      "'{name}' is a reserved word and cannot be a variable name",
      e0207_causes, 1, e0207_fixes, 1, e0207_related, 1, "always" },
    { SIU_E0208, "parse", "for loop missing in",
      "The for loop is missing 'in'",
      e0208_causes, 1, e0208_fixes, 1, e0208_related, 1, "always" },
    { SIU_E0209, "parse", "fn is missing a name",
      "fn is missing a function name",
      e0209_causes, 1, e0209_fixes, 2, e0209_related, 1, "always" },
    { SIU_E0210, "parse", "Statement starts with an operator",
      "A statement cannot start with '{op}'",
      e0210_causes, 1, e0210_fixes, 1, e0210_related, 1, "always" },
    { SIU_E0211, "parse", "Bare block is not an expression",
      "Code block '{}' is not an expression",
      e0211_causes, 1, e0211_fixes, 1, e0211_related, 1, "always" },
    { SIU_E0212, "parse", "Illegal map key",
      "A map key must be a string or an identifier, got {type}",
      e0212_causes, 1, e0212_fixes, 1, e0212_related, 1, "always" },
    { SIU_E0213, "parse", "Illegal import",
      "import accepts only a string path or a built-in module name",
      e0213_causes, 1, e0213_fixes, 1, e0213_related, 1, "always" },

    { SIU_E0301, "resolve", "Undefined variable",
      "Undefined variable '{name}'",
      e0301_causes, 1, e0301_fixes, 2, e0301_related, 2, "always" },
    { SIU_E0302, "resolve", "Duplicate declaration in scope",
      "'{name}' is declared twice in this scope",
      e0302_causes, 1, e0302_fixes, 2, e0302_related, 2, "always" },
    { SIU_E0303, "resolve", "break outside a loop",
      "'break' may only appear inside a loop",
      e0303_causes, 1, e0303_fixes, 2, e0303_related, 2, "always" },
    { SIU_E0304, "resolve", "continue outside a loop",
      "'continue' may only appear inside a loop",
      e0304_causes, 1, e0304_fixes, 1, e0304_related, 1, "always" },
    { SIU_E0305, "resolve", "return outside a function",
      "'return' may only appear inside a function",
      e0305_causes, 1, e0305_fixes, 1, e0305_related, 1, "always" },
    { SIU_E0306, "resolve", "Module not found",
      "Module '{name}' not found",
      e0306_causes, 1, e0306_fixes, 2, e0306_related, 2, "always" },
    { SIU_E0307, "resolve", "Import cycle",
      "Import cycle detected: {chain}",
      e0307_causes, 1, e0307_fixes, 2, e0307_related, 1, "always" },
    { SIU_E0308, "resolve", "Illegal export target",
      "export applies only to fn or let declarations",
      e0308_causes, 1, e0308_fixes, 1, e0308_related, 2, "always" },
    { SIU_E0310, "resolve", "Unexported name",
      "Module '{module}' does not export '{name}'",
      e0310_causes, 1, e0310_fixes, 2, e0310_related, 2, "always" },
    { SIU_E0311, "resolve", "export outside top level",
      "export may only appear at module top level",
      e0311_causes, 1, e0311_fixes, 1, e0311_related, 1, "always" },
    { SIU_E0312, "resolve", "Import name conflict",
      "Imported name '{name}' conflicts with an existing declaration",
      e0312_causes, 1, e0312_fixes, 2, e0312_related, 1, "always" },
    { SIU_E0313, "runtime", "Byte value out of range",
      "Byte values must be ints in 0..255 (element {n} = {x})",
      e0313_causes, 1, e0313_fixes, 1, e0313_related, 2, "always" },
    { SIU_E0314, "runtime", "Illegal Unicode code point",
      "Code point must be in 0..0x10FFFF (actual = {x})",
      e0314_causes, 1, e0314_fixes, 1, e0314_related, 2, "always" },

    { SIU_E0401, "compile", "Too many local slots",
      "Function '{fn}' has too many locals ({n}, limit 65535)",
      e0401_causes, 1, e0401_fixes, 1, e0401_related, 2, "always" },
    { SIU_E0402, "compile", "Constant pool overflow",
      "Too many constants ({n}, limit 1048576)",
      e0402_causes, 1, e0402_fixes, 2, e0402_related, 1, "always" },
    { SIU_E0403, "compile", "Jump out of range",
      "Jump distance too large ({n} instructions, limit 1048575)",
      e0403_causes, 1, e0403_fixes, 1, e0403_related, 1, "always" },
    { SIU_E0404, "compile", "Too many diagnostics",
      "Too many diagnostics; rendering stopped",
      e0404_causes, 1, e0404_fixes, 2, e0404_related, 1, "none" },
    { SIU_E0405, "compile", "Unsupported in the native backend",
      "The native backend (--emit=native) does not implement this construct yet: {what}",
      e0405_causes, 1, e0405_fixes, 2, e0405_related, 1, "always" },

    { SIU_E0501, "runtime", "Operand type mismatch",
      "Operator '{op}' does not support {left} and {right}",
      e0501_causes, 2, e0501_fixes, 2, e0501_related, 2, "always" },
    { SIU_E0502, "runtime", "Division by zero",
      "Division by zero ({left} / {right})",
      e0502_causes, 1, e0502_fixes, 1, e0502_related, 1, "always" },
    { SIU_E0503, "runtime", "Index out of bounds",
      "Index {index} out of range (length {len}, valid 0..{max})",
      e0503_causes, 1, e0503_fixes, 2, e0503_related, 1, "always" },
    { SIU_E0504, "runtime", "Key not found",
      "The map has no key '{key}'",
      e0504_causes, 1, e0504_fixes, 2, e0504_related, 2, "always" },
    { SIU_E0505, "runtime", "Calling a non-function",
      "{value_desc} is not a function and cannot be called",
      e0505_causes, 1, e0505_fixes, 2, e0505_related, 2, "always" },
    { SIU_E0506, "runtime", "Wrong argument count",
      "Function '{fn}' expects {expected} arguments but received {got}",
      e0506_causes, 1, e0506_fixes, 2, e0506_related, 2, "always" },
    { SIU_E0507, "runtime", "Field not found",
      "{type} has no field '{name}'",
      e0507_causes, 1, e0507_fixes, 2, e0507_related, 2, "always" },
    { SIU_E0508, "runtime", "Assertion failed",
      "Assertion failed: {expr_text}",
      e0508_causes, 1, e0508_fixes, 2, e0508_related, 2, "always" },
    { SIU_E0509, "runtime", "Explicit error()",
      "The program reported an error: {msg}",
      e0509_causes, 1, e0509_fixes, 1, e0509_related, 1, "none" },
    { SIU_E0510, "runtime", "Condition is not bool",
      "The condition must be bool, got {type}",
      e0510_causes, 1, e0510_fixes, 1, e0510_related, 2, "always" },
    { SIU_E0511, "runtime", "Integer overflow",
      "Integer overflow: {a} {op} {b} exceeds the 64-bit range",
      e0511_causes, 1, e0511_fixes, 2, e0511_related, 2, "always" },
    { SIU_E0512, "runtime", "Strings are immutable",
      "A string cannot be assigned by index",
      e0512_causes, 1, e0512_fixes, 1, e0512_related, 1, "always" },
    { SIU_E0513, "runtime", "Not iterable",
      "{type} cannot be iterated by for",
      e0513_causes, 1, e0513_fixes, 1, e0513_related, 2, "always" },
    { SIU_E0514, "runtime", "Field or index on nil",
      "nil has no field or index '{name}'",
      e0514_causes, 1, e0514_fixes, 1, e0514_related, 2, "always" },
    { SIU_E0515, "runtime", "Bad builtin argument",
      "Argument {n} of {fn} must be {expected}, got {got}",
      e0515_causes, 1, e0515_fixes, 2, e0515_related, 2, "always" },
    { SIU_E0516, "runtime", "Recursion too deep",
      "Call depth too deep (exceeds {limit} levels)",
      e0516_causes, 1, e0516_fixes, 2, e0516_related, 1, "always" },
    { SIU_E0517, "runtime", "Non-finite value cannot convert",
      "{value} cannot be converted to int",
      e0517_causes, 1, e0517_fixes, 1, e0517_related, 1, "always" },
    { SIU_E0518, "runtime", "JSON parse failed",
      "JSON parse failed: {detail} (line {line}, column {col})",
      e0518_causes, 1, e0518_fixes, 2, e0518_related, 2, "always" },
    { SIU_E0519, "runtime", "Step limit exceeded",
      "Execution exceeded the step limit {limit}",
      e0519_causes, 1, e0519_fixes, 2, e0519_related, 1, "always" },
    { SIU_E0520, "runtime", "Shift count out of range",
      "The shift count must be an int in 0..63 (actual = {x})",
      e0520_causes, 1, e0520_fixes, 1, e0520_related, 1, "always" },

    { SIU_E0601, "io", "File missing or unreadable",
      "Cannot read file '{path}'",
      e0601_causes, 1, e0601_fixes, 1, e0601_related, 2, "always" },
    { SIU_E0602, "io", "Read failed",
      "Failed to read '{path}': {os_error}",
      e0602_causes, 1, e0602_fixes, 2, e0602_related, 2, "always" },
    { SIU_E0603, "io", "Write failed",
      "Failed to write '{path}': {os_error}",
      e0603_causes, 1, e0603_fixes, 1, e0603_related, 2, "always" },
    { SIU_E0604, "io", "Invalid path",
      "Path '{path}' is unusable: {os_error}",
      e0604_causes, 1, e0604_fixes, 2, e0604_related, 2, "always" },

    { SIU_E0701, "cli", "Unknown option",
      "Unknown option '{arg}'",
      e0701_causes, 1, e0701_fixes, 1, e0701_related, 2, "always" },
    { SIU_E0702, "cli", "Missing argument",
      "{command} is missing the argument '{what}'",
      e0702_causes, 1, e0702_fixes, 1, e0702_related, 1, "always" },
    { SIU_E0703, "cli", "Conflicting arguments",
      "'{a}' cannot be used together with '{b}'",
      e0703_causes, 1, e0703_fixes, 1, e0703_related, 1, "always" },
    { SIU_E0704, "cli", "Unknown subcommand",
      "Unknown subcommand '{cmd}'",
      e0704_causes, 1, e0704_fixes, 1, e0704_related, 1, "always" },

    { SIU_E0801, "bytecode", "Bytecode magic mismatch",
      "'{path}' is not a Siu bytecode file (bad magic)",
      e0801_causes, 1, e0801_fixes, 1, e0801_related, 2, "always" },
    { SIU_E0802, "bytecode", "Unsupported bytecode version",
      "Bytecode version {v} is not supported (this build supports 1)",
      e0802_causes, 1, e0802_fixes, 2, e0802_related, 1, "always" },
    { SIU_E0803, "bytecode", "Bytecode verification failed",
      "Bytecode verification failed (CRC32 mismatch; the file may be corrupted)",
      e0803_causes, 1, e0803_fixes, 1, e0803_related, 1, "none" },
    { SIU_E0804, "bytecode", "Corrupted bytecode structure",
      "Bytecode structure is corrupted: {detail}",
      e0804_causes, 1, e0804_fixes, 1, e0804_related, 2, "always" },

    { SIU_E1001, "net", "Network request could not start",
      "{method} {url}: {detail}",
      e1001_causes, 1, e1001_fixes, 2, e1001_related, 2, "always" },
    { SIU_E1002, "net", "HTTP request failed",
      "HTTP {status} for {method} {url}, or {method} {url}: {detail} when there was no response",
      e1002_causes, 1, e1002_fixes, 2, e1002_related, 1, "always" },
    { SIU_E1003, "net", "Connection failed",
      "{detail}",
      e1003_causes, 1, e1003_fixes, 2, e1003_related, 1, "always" },
    { SIU_E1004, "net", "Bad network handle",
      "handle {handle} is not an open {kind} socket",
      e1004_causes, 1, e1004_fixes, 1, e1004_related, 2, "always" },
    { SIU_E1005, "net", "Socket input/output failed",
      "{detail}",
      e1005_causes, 1, e1005_fixes, 2, e1005_related, 2, "always" },

    { SIU_E9000, "internal", "Internal error",
      "Siu internal error: {internal_id}",
      e9000_causes, 1, e9000_fixes, 1, e9000_related, 1, "none" },

    { SIU_W0301, "resolve", "Unused local",
      "Variable '{name}' is declared but never used",
      w0301_causes, 1, w0301_fixes, 2, w0301_related, 1, "always" },
    { SIU_W0302, "resolve", "Unreachable after return",
      "This line never executes (a return came before it)",
      w0302_causes, 1, w0302_fixes, 1, w0302_related, 1, "always" },
    { SIU_W0303, "resolve", "Shadows an outer variable",
      "'{name}' shadows an outer variable with the same name",
      w0303_causes, 1, w0303_fixes, 1, w0303_related, 2, "always" },
    { SIU_W0901, "runtime", "Program warning",
      "{msg}",
      w0901_causes, 1, w0901_fixes, 1, w0901_related, 1, "none" },
};

const ErrorInfo *errors_lookup(const char *code) {
    if (code == NULL) return NULL;
    for (size_t i = 0; i < 80; i++) {
        if (kErrors[i].code != NULL && strcmp(kErrors[i].code, code) == 0) {
            return &kErrors[i];
        }
    }
    return NULL;
}

size_t errors_count(void) {
    return 80;
}

const ErrorInfo *errors_at(size_t index) {
    if (index >= 80) return NULL;
    return &kErrors[index];
}
