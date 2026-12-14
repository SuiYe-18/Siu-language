/* Siu error code catalog (single source of truth, docs/03 section 3)
 * errors.c holds all structured records; this header only exposes the query
 * interface and code constants.
 */
#ifndef SIU_ERRORS_H
#define SIU_ERRORS_H

#include <stddef.h>

typedef struct ErrorInfo {
    const char *code;              /* "SIU-E0501" */
    const char *phase;             /* "lex"/"parse"/... */
    const char *title;             /* short title, e.g. "operator type mismatch" */
    const char *message_template;  /* message template */
    const char *const *causes;
    int         ncauses;
    const char *const *fixes;
    int         nfixes;
    const char *const *related;
    int         nrelated;
    const char *help_policy;       /* "always"/"optional"/"none" */
} ErrorInfo;

const ErrorInfo *errors_lookup(const char *code);
size_t           errors_count(void);
const ErrorInfo *errors_at(size_t index);

/* Code constants: the implementation always uses these macros to avoid typos in hand-written strings */
#define SIU_E0101 "SIU-E0101"
#define SIU_E0102 "SIU-E0102"
#define SIU_E0103 "SIU-E0103"
#define SIU_E0104 "SIU-E0104"
#define SIU_E0105 "SIU-E0105"
#define SIU_E0106 "SIU-E0106"
#define SIU_E0107 "SIU-E0107"
#define SIU_E0108 "SIU-E0108"

#define SIU_E0201 "SIU-E0201"
#define SIU_E0202 "SIU-E0202"
#define SIU_E0203 "SIU-E0203"
#define SIU_E0204 "SIU-E0204"
#define SIU_E0205 "SIU-E0205"
#define SIU_E0206 "SIU-E0206"
#define SIU_E0207 "SIU-E0207"
#define SIU_E0208 "SIU-E0208"
#define SIU_E0209 "SIU-E0209"
#define SIU_E0210 "SIU-E0210"
#define SIU_E0211 "SIU-E0211"
#define SIU_E0212 "SIU-E0212"
#define SIU_E0213 "SIU-E0213"

#define SIU_E0301 "SIU-E0301"
#define SIU_E0302 "SIU-E0302"
#define SIU_E0303 "SIU-E0303"
#define SIU_E0304 "SIU-E0304"
#define SIU_E0305 "SIU-E0305"
#define SIU_E0306 "SIU-E0306"
#define SIU_E0307 "SIU-E0307"
#define SIU_E0308 "SIU-E0308"
#define SIU_E0310 "SIU-E0310"
#define SIU_E0311 "SIU-E0311"
#define SIU_E0312 "SIU-E0312"
#define SIU_E0313 "SIU-E0313"
#define SIU_E0314 "SIU-E0314"

#define SIU_E0401 "SIU-E0401"
#define SIU_E0402 "SIU-E0402"
#define SIU_E0403 "SIU-E0403"
#define SIU_E0404 "SIU-E0404"
#define SIU_E0405 "SIU-E0405"

#define SIU_E0501 "SIU-E0501"
#define SIU_E0502 "SIU-E0502"
#define SIU_E0503 "SIU-E0503"
#define SIU_E0504 "SIU-E0504"
#define SIU_E0505 "SIU-E0505"
#define SIU_E0506 "SIU-E0506"
#define SIU_E0507 "SIU-E0507"
#define SIU_E0508 "SIU-E0508"
#define SIU_E0509 "SIU-E0509"
#define SIU_E0510 "SIU-E0510"
#define SIU_E0511 "SIU-E0511"
#define SIU_E0512 "SIU-E0512"
#define SIU_E0513 "SIU-E0513"
#define SIU_E0514 "SIU-E0514"
#define SIU_E0515 "SIU-E0515"
#define SIU_E0516 "SIU-E0516"
#define SIU_E0517 "SIU-E0517"
#define SIU_E0518 "SIU-E0518"
#define SIU_E0519 "SIU-E0519"
#define SIU_E0520 "SIU-E0520"

#define SIU_E0601 "SIU-E0601"
#define SIU_E0602 "SIU-E0602"
#define SIU_E0603 "SIU-E0603"
#define SIU_E0604 "SIU-E0604"

#define SIU_E0701 "SIU-E0701"
#define SIU_E0702 "SIU-E0702"
#define SIU_E0703 "SIU-E0703"
#define SIU_E0704 "SIU-E0704"

#define SIU_E0801 "SIU-E0801"
#define SIU_E0802 "SIU-E0802"
#define SIU_E0803 "SIU-E0803"
#define SIU_E0804 "SIU-E0804"

#define SIU_E1001 "SIU-E1001"
#define SIU_E1002 "SIU-E1002"
#define SIU_E1003 "SIU-E1003"
#define SIU_E1004 "SIU-E1004"
#define SIU_E1005 "SIU-E1005"

#define SIU_E9000 "SIU-E9000"

#define SIU_W0301 "SIU-W0301"
#define SIU_W0302 "SIU-W0302"
#define SIU_W0303 "SIU-W0303"
#define SIU_W0901 "SIU-W0901"

#endif /* SIU_ERRORS_H */
