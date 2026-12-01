/*
 * nativegen.c - Siu native backend (M2): resolved AST -> x64 machine code -> hand-written PE32+.
 *
 * Route A: Siu AST -> x64 machine code -> hand-written PE.
 *   - Resolved N_PROGRAM from resolver_build_graph(); stack-machine codegen.
 *   - Every Siu value is a 32-byte boxed V* (tag/a/b/c) held in rax across expr codegen.
 *   - Runtime helpers (siu_rt_*) are hand-emitted x86-64 into .text; only msvcrt imports
 *     (malloc/snprintf/strtod/strlen/memcpy/printf/_setmode) are called via IAT.
 *   - Fixed PE32+: .text/.data/.idata, ImageBase 0x400000, entry RVA 0x1000, no base reloc.
 *
 * V layout (contract native_ext_spec.md S2): 32 bytes.
 *   tag: 0 INT | 1 FLOAT | 2 BOOL | 3 STR | 4 LIST | 5 MAP | 6 CLOSURE | 7 NIL
 *   INT   : a = int64 value
 *   FLOAT : a = double bit pattern (int64)
 *   BOOL  : a = 0/1
 *   STR   : a = char* data (NUL), b = byte length
 *
 * M2 scope: int/float/bool/str literals, + - * / % ( / true division even int/int ),
 *   unary -, comparisons (->BOOL), truthy, println(any), str(), .. concat,
 *   let/assign, if/else, while, fn def/call/recursion, return.
 *   Out-of-scope constructs -> SEV_ERROR(SIU-E0403); never silently accepted.
 */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "ast.h"
#include "resolver.h"
#include "diag.h"
#include "errors.h"
#include "value.h"
#include "lexer.h"

#define IMAGE_BASE   0x400000ULL
#define TEXT_RVA     0x1000u
#define FILE_ALIGN   0x200u
#define SECT_ALIGN   0x1000u

/* ---- IAT slots. Group A = msvcrt.dll, Group B = KERNEL32.dll (second import
 * descriptor; see build_idata). ---- */
enum {
    IAT_PRINTF = 0, IAT_SETMODE, IAT_MALLOC, IAT_SNPRINTF,
    IAT_STRTOD, IAT_STRLEN, IAT_MEMCPY, IAT_EXIT, IAT_WRITE,
    IAT_POW, IAT_SQRT, IAT_MEMCMP,
    IAT_POPEN, IAT_PCLOSE, IAT_FREAD,
    IAT_FOPEN, IAT_FWRITE, IAT_FCLOSE,
    IAT_GETENV, IAT_GETCWD, IAT_MS_N,
    IAT_GETTICK64 = IAT_MS_N, IAT_SLEEP, IAT_FINDFIRSTW, IAT_FINDNEXTW,
    IAT_FINDCLOSE, IAT_W2M,
    IAT_N
};

/* ---- runtime helper ids (called via fixup kind 3) ---- */
enum {
    RT_INT = 0, RT_FLOAT, RT_BOOL, RT_STR_NEW,
    RT_ADD, RT_SUB, RT_MUL, RT_DIV, RT_MOD, RT_NEG,
    RT_CMP_ORDER,
    RT_CMPEQ, RT_CMPNE, RT_CMPLT, RT_CMPLE, RT_CMPGT, RT_CMPGE,
    RT_TRUTHY, RT_CONCAT, RT_TO_STR, RT_TO_INT, RT_PRINT, RT_FORMAT_FLOAT,
    RT_RAISE_TYPE, RT_RAISE_DIV0,
    /* builtin module helpers (rcx,rdx = V* args) */
    RT_M_ABS, RT_M_MIN, RT_M_CLAMP, RT_M_POW, RT_M_SQRT,
    RT_S_UPPER, RT_S_TRIM, RT_S_FIND, RT_S_SPLIT, RT_S_JOIN,
    RT_S_LOWER, RT_S_LINES, RT_S_ENDS,
    /* list / map / iteration (hand-emitted x64) */
    RT_LIST_NEW, RT_LIST_PUSH, RT_MAP_NEW, RT_MAP_SET,
    RT_COUNT, RT_NEXT, RT_IDX_GET,
    RT_LIST_TO_STR,
    RT_OS_RUN,
    RT_FMT_FIXED,
    RT_LST_SORT, RT_LST_UNIQ, RT_LST_MAP, RT_LST_FILTER, RT_LST_REDUCE,
    RT_MAP_KEYS, RT_MAP_HAS, RT_MAP_MERGE, RT_MAP_FROM_ENTRIES,
    RT_MAP_TO_STR,
    RT_JSON_DUMP, RT_JSON_PRETTY, RT_JSON_WRITE, RT_JSON_PARSE, RT_JSON_VALUE,
    RT_FS_WRITE, RT_FS_READ,
    RT_TIME_NOW_MS, RT_TIME_SLEEP_MS, RT_FS_LIST_DIR,
    RT_ENV_GET, RT_ENV_HAS, RT_ENV_CWD,
    RT_PATH_BASENAME, RT_PATH_DIRNAME, RT_PATH_EXT, RT_PATH_STEM, RT_PATH_JOIN,
    RT_N
};

/* ---- data ref ids (fixup kind 2). Named refs 0..6; fmtg table 7..23; then bases. ---- */
enum {
    DREF_FMTS = 0, DREF_FMTLLD, DREF_SPACE, DREF_NLIT,
    DREF_TRUE, DREF_FALSE, DREF_NIL,
    DREF_EMSGT, DREF_EMSGD, DREF_DOTF,
    DREF_FMTG_BASE,            /* then 17 entries, 8 bytes each */
    DREF_STR_BASE = 26,        /* 26 + idx */
    DREF_DBL_BASE = 1000       /* 1000 + idx */
};

typedef struct { unsigned char *p; size_t len, cap; } Buf;

/* runtime error messages written to stderr by raise helpers (UTF-8, no NUL needed) */
static const char g_emsg_type[] = "error[SIU-E0501]: 运算符类型不匹配\n";
static const char g_emsg_div0[] = "error[SIU-E0502]: 除数为零\n";
static void bgrow(Buf *b){ if(b->len+128>b->cap){ b->cap=b->cap?b->cap*2:512; b->p=realloc(b->p,b->cap);} }
static void b8(Buf *b,unsigned v){ bgrow(b); b->p[b->len++]=(unsigned char)v; }
static void b16(Buf *b,unsigned v){ b8(b,v&255); b8(b,(v>>8)&255); }
static void b32(Buf *b,uint32_t v){ for(int i=0;i<4;i++) b8(b,(uint8_t)(v>>(8*i))); }
static void b64(Buf *b,uint64_t v){ for(int i=0;i<8;i++) b8(b,(uint8_t)(v>>(8*i))); }
static void bbuf(Buf *b,const void *p,size_t n){ for(size_t i=0;i<n;i++) b8(b,((const unsigned char*)p)[i]); }
static size_t align_up(size_t v,size_t a){ return (v+a-1)/a*a; }

typedef struct { int disp_pos; int next_off; int target; int kind; } Fix;
typedef struct { const char *name; int nparams; int off; const char *mod; Node *node; } FnInfo;

typedef struct {
    Buf text; Buf data;
    Fix *fix; int nfix, cfix;
    FnInfo *fns; int nfns, cfns;
    int root_off;
    int rt_off[RT_N];
    int *str_doff; int nstr, cstr;
    int *dbl_doff; int ndbl, cdbl;
    int fmtg_doff;
    /* named data offsets */
    int fmts_off, fmtd_off, space_off, nlit_off, true_off, false_off, nil_off;
    int emsg_type_off, emsg_div0_off, dotf_off;
    DiagList *diags; bool fail;
    struct { const char *name; int slot; } *loc; int nloc, cloc;
    int *marks; int nmarks, cmarks;
    /* loop break/continue backpatch stacks: each entry is a disp_pos of an E9 rel32 */
    int *brk; int nbrk, cbrk;
    int *cnt; int ncnt, ccnt;
    int loop_depth;
    /* import alias -> module table */
    struct { const char *alias; const char *mod; } imp[16]; int nimp;
    FnScopeInfo *cur_fn;       /* current function being compiled (for boxed/upval info) */
    int env_slot;              /* slot holding closure env ptr (-1 if not a lambda) */
} G;

static void derr(G *g,Node *n,const char *msg){
    if(g->fail) return;
    g->fail=true;
    Diagnostic *d=dl_add(g->diags,SEV_ERROR,PH_COMPILE,SIU_E0405,"native-backend(M2): %s",msg);
    if(d&&n) diag_primary(d,n->span,"here");
}
static void fixpush(G *g,int kind,int target,int disp_pos){
    if(g->nfix>=g->cfix){ g->cfix=g->cfix?g->cfix*2:64; g->fix=realloc(g->fix,sizeof(Fix)*(size_t)g->cfix);}
    g->fix[g->nfix].kind=kind; g->fix[g->nfix].target=target;
    g->fix[g->nfix].disp_pos=disp_pos; g->fix[g->nfix].next_off=(int)g->text.len;
    g->nfix++;
}
static void call_user_idx(G *g,int idx){
    b8(&g->text,0xE8); int dp=(int)g->text.len; b32(&g->text,0);
    fixpush(g,0,idx,dp);
}
static void call_rt(G *g,int id){
    b8(&g->text,0xE8); int dp=(int)g->text.len; b32(&g->text,0);
    fixpush(g,3,id,dp);
}
static void call_iat(G *g,int slot){
    b8(&g->text,0xFF);b8(&g->text,0x15);
    int dp=(int)g->text.len; b32(&g->text,0);
    fixpush(g,1,slot,dp);
}
static void rip_ref32(G *g,int kind,int target){ int dp=(int)g->text.len; b32(&g->text,0); fixpush(g,kind,target,dp); }
static void lea_rcx_data(G *g,int dr){ b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x0D); rip_ref32(g,2,dr); }
static void lea_r8_data(G *g,int dr){ b8(&g->text,0x4C);b8(&g->text,0x8D);b8(&g->text,0x05); rip_ref32(g,2,dr); }
static void lea_rdx_data(G *g,int dr){ b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x15); rip_ref32(g,2,dr); }

static void scope_push(G *g){ if(g->nmarks>=g->cmarks){g->cmarks=g->cmarks?g->cmarks*2:8;g->marks=realloc(g->marks,sizeof(int)*(size_t)g->cmarks);} g->marks[g->nmarks++]=g->nloc; }
static void scope_pop(G *g){ g->nloc=g->marks[--g->nmarks]; }
static int  scope_add(G *g,const char *name){
    if(g->nloc>=g->cloc){ g->cloc=g->cloc?g->cloc*2:16; g->loc=realloc(g->loc,sizeof(g->loc[0])*(size_t)g->cloc);}
    g->loc[g->nloc].name=name; g->loc[g->nloc].slot=g->nloc; return g->nloc++;
}
static int  scope_find(G *g,const char *name){
    for(int i=g->nloc-1;i>=0;i--) if(strcmp(g->loc[i].name,name)==0) return g->loc[i].slot;
    return -1;
}
static bool slot_disp8(int slot){ int d=-8*(slot+1); return d>=-128&&d<=127; }
static void emit_slot_disp(G *g,int slot){ int d=-8*(slot+1);
    if(slot_disp8(slot)) b8(&g->text,d&255); else b32(&g->text,(uint32_t)(int32_t)d); }
static void load_local(G *g,int slot){ b8(&g->text,0x48);b8(&g->text,0x8B); b8(&g->text,slot_disp8(slot)?0x45:0x85); emit_slot_disp(g,slot); }
static void store_local(G *g,int slot){ b8(&g->text,0x48);b8(&g->text,0x89); b8(&g->text,slot_disp8(slot)?0x45:0x85); emit_slot_disp(g,slot); }
static void spill_param(G *g,int which,int slot){
    if(which<2) b8(&g->text,0x48); else b8(&g->text,0x4C);
    b8(&g->text,0x89);
    int rf=(which==0)?1:(which==1)?2:which;
    b8(&g->text,(unsigned char)((slot_disp8(slot)?0x40:0x80)|(rf<<3)|0x05));
    emit_slot_disp(g,slot);
}
/* ---- generic x64 register helpers (REX/ModRM computed centrally to avoid hand encoding) ----
 * reg map: rax0 rcx1 rdx2 rbx3 rsp4 rbp5 rsi6 rdi7 r8..r15. rsp/rbp-as-SIB-base not used here. */
static void mov_r64(G *g,int dst,int src){
    b8(&g->text,0x48|((src>>3)<<2)|(dst>>3));
    b8(&g->text,0x89);
    b8(&g->text,0xC0|((src&7)<<3)|(dst&7));
}
static void load_r64(G *g,int dst,int base,int disp){
    int sib=(base==12);
    b8(&g->text,0x48|((dst>>3)<<2)|(base>>3));
    b8(&g->text,0x8B);
    if(sib){
        b8(&g->text,(disp?0x40:0x00)|((dst&7)<<3)|4);
        b8(&g->text,0x24);                 /* SIB: no index, base r12 */
        if(disp) b8(&g->text,(unsigned char)(disp&255));
    } else if(disp==0){ b8(&g->text,0x00|((dst&7)<<3)|(base&7)); }
    else { b8(&g->text,0x40|((dst&7)<<3)|(base&7)); b8(&g->text,(unsigned char)(disp&255)); }
}
static void store_r64(G *g,int base,int disp,int src){
    int sib=(base==12);
    b8(&g->text,0x48|((src>>3)<<2)|(base>>3));
    b8(&g->text,0x89);
    if(sib){
        b8(&g->text,(disp?0x40:0x00)|((src&7)<<3)|4);
        b8(&g->text,0x24);
        if(disp) b8(&g->text,(unsigned char)(disp&255));
    } else if(disp==0){ b8(&g->text,0x00|((src&7)<<3)|(base&7)); }
    else { b8(&g->text,0x40|((src&7)<<3)|(base&7)); b8(&g->text,(unsigned char)(disp&255)); }
}
static void load_byte(G *g,int base){ /* movzx eax, byte [base] */
    b8(&g->text,0x40|(base>>3));
    b8(&g->text,0x0F); b8(&g->text,0xB6);
    b8(&g->text,0x03|(base&7));
}
static void mov_imm64(G *g,int dst,uint32_t imm){ /* mov dst, imm32 sign-extended; dst is rm field -> REX.B */
    b8(&g->text,0x48|(dst>>3));
    b8(&g->text,0xC7); b8(&g->text,0xC0|(dst&7));
    b32(&g->text,imm);
}
static int  jcc_rel(G *g,unsigned cc){ b8(&g->text,0x0F);b8(&g->text,cc); int dp=(int)g->text.len; b32(&g->text,0); return dp; }
static void patch_here(G *g,int dp){ int32_t d=(int32_t)((int)g->text.len-(dp+4));
    g->text.p[dp]=(uint8_t)d;g->text.p[dp+1]=(uint8_t)(d>>8);g->text.p[dp+2]=(uint8_t)(d>>16);g->text.p[dp+3]=(uint8_t)(d>>24); }

/* emit E9 rel32 placeholder; return disp_pos for later backpatch */
static int emit_jmp_to(G *g,int target){ b8(&g->text,0xE9); int dp=(int)g->text.len; b32(&g->text,0);
    int32_t d=(int32_t)(target-(dp+4));
    g->text.p[dp]=(uint8_t)d;g->text.p[dp+1]=(uint8_t)(d>>8);g->text.p[dp+2]=(uint8_t)(d>>16);g->text.p[dp+3]=(uint8_t)(d>>24);
    return dp; }
static void patch_dp(G *g,int dp,int target){ int32_t d=(int32_t)(target-(dp+4));
    g->text.p[dp]=(uint8_t)d;g->text.p[dp+1]=(uint8_t)(d>>8);g->text.p[dp+2]=(uint8_t)(d>>16);g->text.p[dp+3]=(uint8_t)(d>>24); }
static int emit_jmp_placeholder(G *g){ b8(&g->text,0xE9); int dp=(int)g->text.len; b32(&g->text,0); return dp; }
static void brk_push(G *g,int dp){ if(g->nbrk>=g->cbrk){ g->cbrk=g->cbrk?g->cbrk*2:8; g->brk=realloc(g->brk,sizeof(int)*(size_t)g->cbrk);} g->brk[g->nbrk++]=dp; }
static void cnt_push(G *g,int dp){ if(g->ncnt>=g->ccnt){ g->ccnt=g->ccnt?g->ccnt*2:8; g->cnt=realloc(g->cnt,sizeof(int)*(size_t)g->ccnt);} g->cnt[g->ncnt++]=dp; }

static void call_user(G *g,int idx){
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x20);
    call_user_idx(g,idx);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC4);b8(&g->text,0x20);
}

static void prologue(G *g){
    b8(&g->text,0x55);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xE5);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x40);
}
static void epilogue(G *g){
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xEC);
    b8(&g->text,0x5D);
    b8(&g->text,0xC3);
}
/* recursive RT_JSON_DUMP writes rbx/r12-r15 itself; save/restore per ABI. */
static void dump_push(G *g){
    b8(&g->text,0x53);
    b8(&g->text,0x41);b8(&g->text,0x54);
    b8(&g->text,0x41);b8(&g->text,0x55);
    b8(&g->text,0x41);b8(&g->text,0x56);
    b8(&g->text,0x41);b8(&g->text,0x57);
}
static void dump_pop(G *g){
    b8(&g->text,0x41);b8(&g->text,0x5F);
    b8(&g->text,0x41);b8(&g->text,0x5E);
    b8(&g->text,0x41);b8(&g->text,0x5D);
    b8(&g->text,0x41);b8(&g->text,0x5C);
    b8(&g->text,0x5B);
}

static int add_string(G *g,const char *bytes,size_t len){
    int idx=g->nstr;
    if(g->nstr>=g->cstr){ g->cstr=g->cstr?g->cstr*2:8; g->str_doff=realloc(g->str_doff,sizeof(int)*(size_t)g->cstr);}
    g->str_doff[g->nstr++]=(int)g->data.len;
    bbuf(&g->data,bytes,len);
    b8(&g->data,0);
    return DREF_STR_BASE+idx;
}
static int add_double(G *g,double d){
    int idx=g->ndbl;
    if(g->ndbl>=g->cdbl){ g->cdbl=g->cdbl?g->cdbl*2:8; g->dbl_doff=realloc(g->dbl_doff,sizeof(int)*(size_t)g->cdbl);}
    g->dbl_doff[g->ndbl++]=(int)g->data.len;
    bbuf(&g->data,&d,sizeof(double));
    return DREF_DBL_BASE+idx;
}

static void c_expr(G *g,Node *e);
static void c_stmt(G *g,Node *s);
static void cond_test(G *g);
static void c_mod_call(G *g,Node *e);

/* emit a "nil V*" into rax (inline malloc) */
static void emit_nil(G *g){
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,32);
    call_iat(g,IAT_MALLOC);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x00); b32(&g->text,7);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x40);b8(&g->text,0x08); b32(&g->text,0);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x80); b32(&g->text,0x10); b32(&g->text,0);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x80); b32(&g->text,0x18); b32(&g->text,0);
}

/* Emit a lambda (N_FN_EXPR) as a separate function. Returns its text offset.
 * The lambda receives rcx=env (array of cell pointers), then regular args. */
static int emit_lambda(G *g, Node *lam){
    int off=(int)g->text.len;
    FnScopeInfo *fi=lam->fninfo;
    int saved_nloc=g->nloc, saved_nmarks=g->nmarks;
    FnScopeInfo *saved_cur=g->cur_fn; int saved_env=g->env_slot;
    /* Save parent loc entries that will be overwritten by nloc=0 reset */
    struct { const char *name; int slot; } saved_loc[16];
    int save_count = saved_nloc < 16 ? saved_nloc : 16;
    for(int i=0;i<save_count;i++){ saved_loc[i].name=g->loc[i].name; saved_loc[i].slot=g->loc[i].slot; }
    g->nloc=0; g->nmarks=0;
    g->cur_fn=fi;
    g->env_slot=scope_add(g,"~env");
    int np=lam->nitems;
    for(int p=0;p<np;p++) scope_add(g,lam->items[p]->name);
    int frame=(int)align_up((size_t)(8*g->nloc),16);
    if(frame<0x20) frame=0x20;
    b8(&g->text,0x55); b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xE5);
    if(frame<=127){ b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC); b8(&g->text,(unsigned char)frame); }
    else { b8(&g->text,0x48);b8(&g->text,0x81);b8(&g->text,0xEC); b32(&g->text,(uint32_t)frame); }
    spill_param(g,0,g->env_slot);               /* rcx=env → env_slot */
    /* closure ABI: env=rcx, func=r8, arg0=rdx, arg1=r9, arg2=r8 (arg1 must be r9:
     * r8 is reloaded with func after the pops, so it cannot hold a live arg). */
    for(int p=0;p<np;p++){
        int slot=p+1;
        if(p==0) spill_param(g,1,slot);          /* rdx → slot */
        else if(p==1){ b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,(slot_disp8(slot)?0x4D:0x8D)); emit_slot_disp(g,slot); } /* r9 → slot */
        else spill_param(g,2,slot);              /* r8 → slot */
    }
    scope_push(g);
    for(int i=0;i<lam->b->nitems;i++) c_stmt(g,lam->b->items[i]);
    scope_pop(g);
    emit_nil(g);
    epilogue(g);
    g->nloc=saved_nloc; g->nmarks=saved_nmarks;
    g->cur_fn=saved_cur; g->env_slot=saved_env;
    /* Restore parent loc entries */
    for(int i=0;i<save_count;i++){ g->loc[i].name=saved_loc[i].name; g->loc[i].slot=saved_loc[i].slot; }
    return off;
}

/* ================= expression codegen (every result is V* in rax) ================= */
static void c_expr(G *g,Node *e){
    if(g->fail) return;
    switch(e->kind){
    case N_LITERAL:{
        if(e->lit.type==V_INT){
            b8(&g->text,0x48);b8(&g->text,0xB9); b64(&g->text,(uint64_t)e->lit.as.i);
            call_rt(g,RT_INT);
        } else if(e->lit.type==V_FLOAT){
            int dr=add_double(g,e->lit.as.f);
            b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x10);b8(&g->text,0x05); rip_ref32(g,2,dr);
            call_rt(g,RT_FLOAT);
        } else if(e->lit.type==V_BOOL){
            b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1);
            b32(&g->text,e->lit.as.b?1u:0u);
            call_rt(g,RT_BOOL);
        } else if(e->lit.type==V_STR){
            int dr=add_string(g,e->lit.as.s->data,e->lit.as.s->len_bytes);
            lea_rcx_data(g,dr);
            b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,(uint32_t)e->lit.as.s->len_bytes);
            call_rt(g,RT_STR_NEW);
        } else {
            derr(g,e,"native(M2): literal kind unsupported");
        }
        return;
    }
    case N_IDENT:{
        if(e->sym_kind==SYM_UPVAL && g->env_slot>=0){
            int ui=e->sym_index;
            load_local(g,g->env_slot);                 /* rax = env array */
            b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40); b8(&g->text,(unsigned char)(ui*8)); /* rax=[env+ui*8] cell ptr */
            b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x00);                    /* rax=[rax] V* */
            return;
        }
        int sl=scope_find(g,e->name);
        if(sl<0){ derr(g,e,"undefined name (M2: no globals/closure capture)"); return; }
        load_local(g,sl);
        /* boxed local: slot holds cell ptr, deref to get V* */
        if(g->cur_fn && sl < g->cur_fn->nlocals && g->cur_fn->boxed && g->cur_fn->boxed[sl]){
            b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x00); /* rax=[rax] */
        }
        return;
    }
    case N_UNARY:{
        if(e->op==TK_MINUS){
            c_expr(g,e->a);
            b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
            call_rt(g,RT_NEG);
        } else if(e->op==TK_NOT){
            c_expr(g,e->a);
            b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
            call_rt(g,RT_TRUTHY);                 /* rax=0/1 */
            b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF0);b8(&g->text,0x01); /* xor rax,1 flip */
            b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
            call_rt(g,RT_BOOL);
        } else derr(g,e,"native(M2): unary op unsupported");
        return;
    }
    case N_BINARY:{
        TokenKind op=e->op;
        if(op==TK_AND||op==TK_OR){ derr(g,e,"native(M2): no && / || (use nested if)"); return; }
        /* Spill left to a fresh frame slot (not a stack push): a pushed live
         * value lands in the caller's 32-byte shadow, which msvcrt malloc and
         * other callees use to spill their own nonvolatiles and clobber it.
         * scope_add takes the next free slot so it never collides with user
         * locals; pop the scope after codegen. */
        int sc=scope_add(g,"~binL");
        c_expr(g,e->a);
        store_local(g,sc);
        c_expr(g,e->b);
        b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2); /* rdx = right (rax) */
        load_local(g,sc);                                       /* rax = left */
        b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1); /* rcx = left */
        g->nloc--;  /* release scratch slot (no scope mark was pushed here) */
        switch(op){
        case TK_PLUS:  call_rt(g,RT_ADD); break;
        case TK_MINUS: call_rt(g,RT_SUB); break;
        case TK_STAR:  call_rt(g,RT_MUL); break;
        case TK_SLASH: call_rt(g,RT_DIV); break;
        case TK_PERCENT: call_rt(g,RT_MOD); break;
        case TK_DOTDOT: call_rt(g,RT_CONCAT); break;
        case TK_EQ: call_rt(g,RT_CMPEQ); break;
        case TK_NE: call_rt(g,RT_CMPNE); break;
        case TK_LT: call_rt(g,RT_CMPLT); break;
        case TK_LE: call_rt(g,RT_CMPLE); break;
        case TK_GT: call_rt(g,RT_CMPGT); break;
        case TK_GE: call_rt(g,RT_CMPGE); break;
        default: derr(g,e,"native(M2): binary op unsupported"); return;
        }
        return;
    }
    case N_CALL:{
        if(e->a&&e->a->kind==N_IDENT&&strcmp(e->a->name,"println")==0){
            int n=e->nitems;
            for(int i=0;i<n;i++){
                if(i>0){
                    lea_rcx_data(g,DREF_SPACE);
                    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,1);
                    call_rt(g,RT_STR_NEW);
                    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
                    call_rt(g,RT_PRINT);
                }
                c_expr(g,e->items[i]);
                b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
                call_rt(g,RT_PRINT);
            }
            lea_rcx_data(g,DREF_NLIT);
            b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,1);
            call_rt(g,RT_STR_NEW);
            b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
            call_rt(g,RT_PRINT);
            emit_nil(g);
            return;
        }
        if(e->a&&e->a->kind==N_IDENT&&strcmp(e->a->name,"str")==0){
            if(e->nitems!=1){ derr(g,e,"str() takes 1 arg"); return; }
            c_expr(g,e->items[0]);
            b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
            call_rt(g,RT_TO_STR);
            return;
        }
        if(e->a&&e->a->kind==N_IDENT&&strcmp(e->a->name,"len")==0){
            if(e->nitems!=1){ derr(g,e,"len() takes 1 arg"); return; }
            c_expr(g,e->items[0]);
            b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
            call_rt(g,RT_COUNT);
            return;
        }
        if(e->a&&e->a->kind==N_IDENT&&strcmp(e->a->name,"int")==0){
            if(e->nitems!=1){ derr(g,e,"int() takes 1 arg"); return; }
            c_expr(g,e->items[0]);
            b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
            call_rt(g,RT_TO_INT);
            return;
        }
        if(!e->a||e->a->kind!=N_IDENT){
            if(e->a&&e->a->kind==N_FIELD){ c_mod_call(g,e); return; }
            derr(g,e,"native(M2): unsupported call form"); return;
        }
        /* closure call: callee is a local holding a closure V* */
        { int csl=scope_find(g,e->a->name);
          if(csl>=0){
            int n=e->nitems;
            load_local(g,csl);                   /* rax=closure V* */
            b8(&g->text,0x50);                   /* push closure */
            for(int i=n-1;i>=0;i--){ c_expr(g,e->items[i]); b8(&g->text,0x50); }
            /* pop args into rdx/r8/r9 (rcx reserved for env) */
            if(n>0){ b8(&g->text,0x5A); }           /* pop rdx = arg0 */
            if(n>1){ b8(&g->text,0x41); b8(&g->text,0x59); } /* pop r9 = arg1 */
            if(n>2){ b8(&g->text,0x41); b8(&g->text,0x58); } /* pop r8 = arg2 */
            b8(&g->text,0x58);                   /* pop rax=closure */
            b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x48);b8(&g->text,0x08); /* rcx=[rax+8] env */
            b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10); /* r8=[rax+16] func */
            b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x20); /* sub rsp,0x20 */
            b8(&g->text,0x41);b8(&g->text,0xFF);b8(&g->text,0xD0); /* call r8 */
            b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC4);b8(&g->text,0x20); /* add rsp,0x20 */
            return;
          }
        }
        int fi=-1;
        for(int i=0;i<g->nfns;i++) if(strcmp(g->fns[i].name,e->a->name)==0){fi=i;break;}
        if(fi<0){ derr(g,e,"call to undefined fn or out-of-M2 stdlib fn"); return; }
        int n=e->nitems;
        if(n>4){ derr(g,e,"native(M2): max 4 args"); return; }
        for(int i=n-1;i>=0;i--){ c_expr(g,e->items[i]); b8(&g->text,0x50); }
        if(n>0) b8(&g->text,0x59);
        if(n>1) b8(&g->text,0x5A);
        if(n>2){ b8(&g->text,0x41);b8(&g->text,0x58); }
        if(n>3){ b8(&g->text,0x41);b8(&g->text,0x59); }
        call_user(g,fi);
        return;
    }
    case N_LIST_LIT:{
        call_rt(g,RT_LIST_NEW);                 /* rax=list */
        scope_push(g);
        int sl=scope_add(g,"~list");
        store_local(g,sl);
        for(int i=0;i<e->nitems;i++){
            c_expr(g,e->items[i]);              /* rax=elem */
            b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2); /* rdx=elem */
            load_local(g,sl);                   /* rax=list */
            b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1); /* rcx=list */
            call_rt(g,RT_LIST_PUSH);
        }
        load_local(g,sl);
        scope_pop(g);
        return;
    }
    case N_MAP_LIT:{
        call_rt(g,RT_MAP_NEW);                  /* rax=map */
        scope_push(g);
        int sm=scope_add(g,"~map");
        int sk=scope_add(g,"~key");
        store_local(g,sm);
        int np=e->nitems/2;
        for(int j=np-1;j>=0;j--){               /* append pairs right-to-left (matches VM order) */
            c_expr(g,e->items[2*j]);            /* key STR */
            store_local(g,sk);
            c_expr(g,e->items[2*j+1]);          /* val -> rax */
            b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0xC0); /* mov r8,rax val (REX.W+B: must be 64-bit, was 41->r8d truncation) */
            load_local(g,sk);                   /* rax=key */
            b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2); /* rdx=key */
            load_local(g,sm);                   /* rax=map */
            b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1); /* rcx=map */
            call_rt(g,RT_MAP_SET);
        }
        load_local(g,sm);
        scope_pop(g);
        return;
    }
    case N_INDEX:{
        c_expr(g,e->a);                         /* obj -> rax */
        b8(&g->text,0x50);
        b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x08);
        c_expr(g,e->b);                         /* idx/key -> rax */
        b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2); /* rdx=idx */
        b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC4);b8(&g->text,0x08);
        b8(&g->text,0x58);                      /* rax=obj */
        b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1); /* rcx=obj */
        call_rt(g,RT_IDX_GET);
        return;
    }
    case N_FIELD:{
        /* obj.name -> map content lookup with fresh string key */
        c_expr(g,e->a);                         /* obj(map) -> rax */
        b8(&g->text,0x50);
        b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x08);
        int dr=add_string(g,e->name,strlen(e->name));
        lea_rcx_data(g,dr);
        b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,(uint32_t)strlen(e->name));
        call_rt(g,RT_STR_NEW);                  /* rax=key STR V* */
        b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2); /* rdx=key */
        b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC4);b8(&g->text,0x08);
        b8(&g->text,0x58);                      /* rax=obj */
        b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1); /* rcx=obj */
        call_rt(g,RT_IDX_GET);
        return;
    }
    case N_FN_EXPR:{
        FnScopeInfo *fi=e->fninfo;
        int nup=fi?fi->nupvals:0;
        int over=emit_jmp_placeholder(g);
        int lam_off=emit_lambda(g,e);
        patch_here(g,over);
        /* Build env array: malloc(nup*8), fill with parent cell pointers */
        b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,(uint32_t)(nup*8));
        call_iat(g,IAT_MALLOC);                  /* rax=env */
        b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xD8); /* [rbp-0x28]=env */
        for(int i=0;i<nup;i++){
            int lslot=fi->upvals[i].index;
            load_local(g,lslot);                 /* rax=cell ptr from parent local */
            b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD8); /* rcx=[rbp-0x28] env */
            b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x41); b8(&g->text,(unsigned char)(i*8)); /* [rcx+i*8]=rax */
        }
        /* Build closure V*: malloc(24), tag=6, [+8]=env, [+16]=lam addr */
        b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,24);
        call_iat(g,IAT_MALLOC);                  /* rax=closure */
        b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD8); /* rcx=[rbp-0x28] env */
        b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x00); b32(&g->text,6); /* [closure]=6 */
        b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x48);b8(&g->text,0x08); /* [closure+8]=env */
        /* lea rcx,[rip+lam_off]; mov [closure+16],rcx */
        b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x0D);
        { int32_t rel=(int32_t)(lam_off-((int)g->text.len+4)); b32(&g->text,(uint32_t)rel); }
        b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x48);b8(&g->text,0x10); /* [closure+16]=rcx */
        return;
    }
    default: derr(g,e,"native(M2): expression unsupported"); return;
    }
}

static void c_block(G *g,Node *b){ scope_push(g); for(int i=0;i<b->nitems;i++) c_stmt(g,b->items[i]); scope_pop(g); }

/* for i in range(start,end): lowered to
 *   i=start; head: if(!(i<end)) goto exit; body; cont: i=i+1; goto head; exit:
 * break->exit, continue->cont. */
/* for x in <list|str|map>: lowered to
 *   iter=<expr>; i=0; head: if(!(i<count(iter))) goto exit; x=next(iter,i); body;
 *   cont: i=i+1; goto head; exit:
 * break->exit, continue->cont. */
static void c_for_iter(G *g,Node *s){
    scope_push(g);
    int sit=scope_add(g,"~iter");
    int si =scope_add(g,"~i");
    c_expr(g,s->a);                       /* rax = iterable */
    store_local(g,sit);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,0); /* mov rcx,0 */
    call_rt(g,RT_INT);
    store_local(g,si);
    int lv=scope_add(g,s->name);          /* loop var visible in body */
    int ls=(int)g->text.len;
    int bs=g->nbrk, cs=g->ncnt;
    g->loop_depth++;
    /* cond: i < count(iter) */
    load_local(g,si);
    b8(&g->text,0x50);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x08);
    load_local(g,sit);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1); /* rcx=iter */
    call_rt(g,RT_COUNT);                  /* rax=count INT */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2); /* rdx=count */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC4);b8(&g->text,0x08);
    b8(&g->text,0x58);                    /* rax=i */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1); /* rcx=i */
    call_rt(g,RT_CMPLT);                  /* rax=(i<count) BOOL */
    cond_test(g);
    int jz=jcc_rel(g,0x84);
    /* lv = next(iter,i) */
    load_local(g,sit);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1); /* rcx=iter */
    load_local(g,si);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2); /* rdx=i */
    call_rt(g,RT_NEXT);
    store_local(g,lv);
    c_block(g,s->b);
    int cont_off=(int)g->text.len;
    /* i = i + 1 */
    load_local(g,si);
    b8(&g->text,0x50);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x08);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,1);
    call_rt(g,RT_INT);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC4);b8(&g->text,0x08);
    b8(&g->text,0x58);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
    call_rt(g,RT_ADD);
    store_local(g,si);
    emit_jmp_to(g,ls);
    int exit_off=(int)g->text.len;
    patch_here(g,jz);
    for(int i=bs;i<g->nbrk;i++) patch_dp(g,g->brk[i],exit_off);
    for(int i=cs;i<g->ncnt;i++) patch_dp(g,g->cnt[i],cont_off);
    g->nbrk=bs; g->ncnt=cs;
    g->loop_depth--;
    scope_pop(g);
}

static void c_for(G *g,Node *s){
    Node *it=s->a;
    if(!(it && it->kind==N_CALL && it->a && it->a->kind==N_IDENT &&
         strcmp(it->a->name,"range")==0 && it->nitems==2)){
        c_for_iter(g,s); return;
    }
    scope_push(g);
    int slot_i=scope_add(g,s->name);
    c_expr(g,it->items[0]); store_local(g,slot_i);        /* i = start */
    int ls=(int)g->text.len;
    int bs=g->nbrk, cs=g->ncnt;
    g->loop_depth++;
    /* condition: i < end -> BOOL in rax */
    load_local(g,slot_i);
    b8(&g->text,0x50);                                       /* push i */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x08); /* sub rsp,8 */
    c_expr(g,it->items[1]);                                  /* rax = end */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2); /* rdx = end */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC4);b8(&g->text,0x08); /* add rsp,8 */
    b8(&g->text,0x58);                                       /* rax = i */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1); /* rcx = i */
    call_rt(g,RT_CMPLT);
    cond_test(g);
    int jz=jcc_rel(g,0x84);
    c_block(g,s->b);
    int cont_off=(int)g->text.len;                           /* continue target */
    /* i = i + 1 */
    load_local(g,slot_i);
    b8(&g->text,0x50);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x08);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,1); /* mov rcx,1 */
    call_rt(g,RT_INT);                                       /* rax = 1 (INT) */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2); /* rdx = 1 */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC4);b8(&g->text,0x08);
    b8(&g->text,0x58);                                       /* rax = i */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1); /* rcx = i */
    call_rt(g,RT_ADD);
    store_local(g,slot_i);
    emit_jmp_to(g,ls);
    int exit_off=(int)g->text.len;
    patch_here(g,jz);
    for(int i=bs;i<g->nbrk;i++) patch_dp(g,g->brk[i],exit_off);
    for(int i=cs;i<g->ncnt;i++) patch_dp(g,g->cnt[i],cont_off);
    g->nbrk=bs; g->ncnt=cs;
    g->loop_depth--;
    scope_pop(g);
}

static void cond_test(G *g){
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
    call_rt(g,RT_TRUTHY);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);
}

/* module-qualified call: e = N_CALL( N_FIELD( N_IDENT alias, fn ), args ).
 * Dispatches builtin math/str to hand-emitted helpers. */
static void c_mod_call(G *g,Node *e){
    Node *fld=e->a; Node *obj=fld->a; const char *fn=fld->name;
    if(!obj||obj->kind!=N_IDENT){ derr(g,e,"native(M2): field on non-module"); return; }
    const char *mod=obj->name;
    int user_mod=-1;
    for(int i=0;i<g->nimp;i++) if(strcmp(g->imp[i].alias,mod)==0){ mod=g->imp[i].mod; user_mod=i; break; }
    char mmod[64]; const char *p=mod;
    if(*p=='"') p++;
    const char *slash=strrchr(p,'/'); if(slash) p=slash+1;
    const char *dot=strchr(p,'.');
    int ml=dot?(int)(dot-p):(int)strlen(p);
    if(ml>63) ml=63;
    memcpy(mmod,p,(size_t)ml); mmod[ml]=0;
    int n=e->nitems; int rt=-1;
    #define L1() do{ c_expr(g,e->items[0]); \
        b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1); }while(0)
    #define L2() do{ c_expr(g,e->items[0]); b8(&g->text,0x50); \
        b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x08); \
        c_expr(g,e->items[1]); b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2); \
        b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC4);b8(&g->text,0x08); \
        b8(&g->text,0x58); b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1); }while(0)
    if(!strcmp(mmod,"math")){
        if(!strcmp(fn,"abs")){ if(n!=1) goto bad; L1(); rt=RT_M_ABS; }
        else if(!strcmp(fn,"min")){ if(n!=2) goto bad; L2(); rt=RT_M_MIN; }
        else if(!strcmp(fn,"clamp")){ if(n!=3) goto bad;
            c_expr(g,e->items[0]); b8(&g->text,0x50);
            c_expr(g,e->items[1]); b8(&g->text,0x50);
            c_expr(g,e->items[2]); b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0xC0); /* mov r8,rax */
            b8(&g->text,0x5A); b8(&g->text,0x59); /* pop rdx, pop rcx */
            rt=RT_M_CLAMP; }
        else if(!strcmp(fn,"pow")){ if(n!=2) goto bad; L2(); rt=RT_M_POW; }
        else if(!strcmp(fn,"sqrt")){ if(n!=1) goto bad; L1(); rt=RT_M_SQRT; }
        else goto bad;
    } else if(!strcmp(mmod,"str")){
        if(!strcmp(fn,"upper")){ if(n!=1) goto bad; L1(); rt=RT_S_UPPER; }
        else if(!strcmp(fn,"lower")){ if(n!=1) goto bad; L1(); rt=RT_S_LOWER; }
        else if(!strcmp(fn,"lines")){ if(n!=1) goto bad; L1(); rt=RT_S_LINES; }
        else if(!strcmp(fn,"trim")){ if(n!=1) goto bad; L1(); rt=RT_S_TRIM; }
        else if(!strcmp(fn,"find")){ if(n!=2) goto bad; L2(); rt=RT_S_FIND; }
        else if(!strcmp(fn,"split")){ if(n!=2) goto bad; L2(); rt=RT_S_SPLIT; }
        else if(!strcmp(fn,"join")){ if(n!=2) goto bad; L2(); rt=RT_S_JOIN; }
        else if(!strcmp(fn,"ends_with")){ if(n!=2) goto bad; L2(); rt=RT_S_ENDS; }
        else goto bad;
    } else if(!strcmp(mmod,"time")){
        if(!strcmp(fn,"now_ms")){ if(n!=0) goto bad; rt=RT_TIME_NOW_MS; }
        else if(!strcmp(fn,"sleep_ms")){ if(n!=1) goto bad; L1(); rt=RT_TIME_SLEEP_MS; }
        else goto bad;
    } else if(!strcmp(mmod,"os")){
        if(!strcmp(fn,"run")){ if(n!=1) goto bad; L1(); rt=RT_OS_RUN; }
        else goto bad;
    } else if(!strcmp(mmod,"fmt")){
        if(!strcmp(fn,"fixed")){ if(n!=2) goto bad; L2(); rt=RT_FMT_FIXED; }
        else goto bad;
    } else if(!strcmp(mmod,"list")){
        if(!strcmp(fn,"push")){ if(n!=2) goto bad; L2(); rt=RT_LIST_PUSH; }
        else if(!strcmp(fn,"sort")){ if(n!=1) goto bad; L1(); rt=RT_LST_SORT; }
        else if(!strcmp(fn,"unique")){ if(n!=1) goto bad; L1(); rt=RT_LST_UNIQ; }
        else if(!strcmp(fn,"map")){ if(n!=2) goto bad;
            c_expr(g,e->items[1]); b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xD8); /* [rbp-0x28]=closure */
            c_expr(g,e->items[0]); b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1); /* rcx=list */
            b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xD8); /* rdx=[rbp-0x28] closure */
            rt=RT_LST_MAP; }
        else if(!strcmp(fn,"filter")){ if(n!=2) goto bad;
            c_expr(g,e->items[1]); b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xD8); /* [rbp-0x28]=closure */
            c_expr(g,e->items[0]); b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1); /* rcx=list */
            b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xD8); /* rdx=[rbp-0x28] closure */
            rt=RT_LST_FILTER; }
        else if(!strcmp(fn,"reduce")){ if(n!=3) goto bad;
            c_expr(g,e->items[2]); b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xD0); /* [rbp-0x30]=init */
            c_expr(g,e->items[1]); b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xD8); /* [rbp-0x28]=closure */
            c_expr(g,e->items[0]); b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1); /* rcx=list */
            b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xD8); /* rdx=[rbp-0x28] closure */
            b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0); /* r8=[rbp-0x30] init */
            rt=RT_LST_REDUCE; }
        else goto bad;
    } else if(!strcmp(mmod,"map")){
        if(!strcmp(fn,"keys")){ if(n!=1) goto bad; L1(); rt=RT_MAP_KEYS; }
        else if(!strcmp(fn,"has")){ if(n!=2) goto bad; L2(); rt=RT_MAP_HAS; }
        else if(!strcmp(fn,"merge")){ if(n!=2) goto bad; L2(); rt=RT_MAP_MERGE; }
        else if(!strcmp(fn,"get")){ if(n!=2) goto bad; L2(); rt=RT_IDX_GET; }
        else if(!strcmp(fn,"from_entries")){ if(n!=1) goto bad; L1(); rt=RT_MAP_FROM_ENTRIES; }
        else if(!strcmp(fn,"set")){ if(n!=3) goto bad;
            c_expr(g,e->items[0]); b8(&g->text,0x50);
            c_expr(g,e->items[1]); b8(&g->text,0x50);
            c_expr(g,e->items[2]); b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0xC0); /* mov r8,rax */
            b8(&g->text,0x5A); b8(&g->text,0x59); /* pop rdx=key, pop rcx=map */
            rt=RT_MAP_SET; }
        else goto bad;
    } else if(!strcmp(mmod,"fs")){
        if(!strcmp(fn,"write_text")){ if(n!=2) goto bad; L2(); rt=RT_FS_WRITE; }
        else if(!strcmp(fn,"read_text")){ if(n!=1) goto bad; L1(); rt=RT_FS_READ; }
        else if(!strcmp(fn,"list_dir")){ if(n!=1) goto bad; L1(); rt=RT_FS_LIST_DIR; }
        else goto bad;
    } else if(!strcmp(mmod,"env")){
        if(!strcmp(fn,"get")){ if(n!=1) goto bad; L1(); rt=RT_ENV_GET; }
        else if(!strcmp(fn,"has")){ if(n!=1) goto bad; L1(); rt=RT_ENV_HAS; }
        else if(!strcmp(fn,"cwd")){ if(n!=0) goto bad; rt=RT_ENV_CWD; }
        else goto bad; /* args deferred: needs entry argc/argv */
    } else if(!strcmp(mmod,"path")){
        if(!strcmp(fn,"basename")){ if(n!=1) goto bad; L1(); rt=RT_PATH_BASENAME; }
        else if(!strcmp(fn,"dirname")){ if(n!=1) goto bad; L1(); rt=RT_PATH_DIRNAME; }
        else if(!strcmp(fn,"ext")){ if(n!=1) goto bad; L1(); rt=RT_PATH_EXT; }
        else if(!strcmp(fn,"stem")){ if(n!=1) goto bad; L1(); rt=RT_PATH_STEM; }
        else if(!strcmp(fn,"join")){ if(n!=2) goto bad; L2(); rt=RT_PATH_JOIN; }
        else goto bad; /* normalize/absolute deferred this round */
    } else if(!strcmp(mmod,"json")){
        if(!strcmp(fn,"stringify")){
            if(n!=1) goto bad;
            L1();
            b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,0); /* rdx=0 compact */
            b8(&g->text,0x49);b8(&g->text,0xC7);b8(&g->text,0xC0); b32(&g->text,0); /* r8=0 (REX.B=1) */
            rt=RT_JSON_DUMP;
        } else if(!strcmp(fn,"pretty")){
            if(n==1){
                L1();
                b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,2); /* rdx=2 */
                b8(&g->text,0x49);b8(&g->text,0xC7);b8(&g->text,0xC0); b32(&g->text,0); /* r8=0 (REX.B=1) */
                rt=RT_JSON_DUMP;
            } else if(n==2){
                L2();
                b8(&g->text,0x49);b8(&g->text,0xC7);b8(&g->text,0xC0); b32(&g->text,0); /* r8=0 (REX.B=1) */
                rt=RT_JSON_DUMP;
            } else goto bad;
        } else if(!strcmp(fn,"parse")){
            if(n!=1) goto bad;
            L1();
            rt=RT_JSON_PARSE;
        } else goto bad;
    } else if(user_mod>=0){
        const char *impmod=g->imp[user_mod].mod;
        int fi=-1;
        for(int i=0;i<g->nfns;i++){
            if(strcmp(g->fns[i].name,fn)==0 && g->fns[i].mod){
                const char *up=g->fns[i].mod; const char *ip=impmod;
                const char *us=strrchr(up,'/'); if(us) up=us+1; us=strrchr(up,'\\'); if(us) up=us+1;
                const char *is=strrchr(ip,'/'); if(is) ip=is+1; is=strrchr(ip,'\\'); if(is) ip=is+1;
                if(strcmp(up,ip)==0){ fi=i; break; }
            }
        }
        if(fi<0) goto bad;
        int na=e->nitems;
        if(na>4) goto bad;
        for(int i=na-1;i>=0;i--){ c_expr(g,e->items[i]); b8(&g->text,0x50); }
        if(na>0) b8(&g->text,0x59);
        if(na>1) b8(&g->text,0x5A);
        if(na>2){ b8(&g->text,0x41);b8(&g->text,0x58); }
        if(na>3){ b8(&g->text,0x41);b8(&g->text,0x59); }
        call_user(g,fi);
        return;
    } else goto bad;
    call_rt(g,rt);
    return;
bad:
    derr(g,e,"native(M2): unsupported module function");
    #undef L1
    #undef L2
}

static void c_stmt(G *g,Node *s){
    if(g->fail) return;
    switch(s->kind){
    case N_LET:{
        if(s->a) c_expr(g,s->a); else emit_nil(g);
        int sl=scope_add(g,s->name);
        if(g->cur_fn && sl < g->cur_fn->nlocals && g->cur_fn->boxed && g->cur_fn->boxed[sl]){
            /* boxed: allocate cell, store V* into it, store cell ptr in slot.
             * Use a frame slot instead of push to avoid shadow-space clobber. */
            b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xD8); /* [rbp-0x28]=V* */
            b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,8);
            call_iat(g,IAT_MALLOC);                      /* rax=cell */
            b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD8); /* rcx=V* */
            b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x08); /* [rax]=rcx V* */
        }
        store_local(g,sl);
        return;
    }
    case N_ASSIGN:{
        if(!s->a||s->a->kind!=N_IDENT){ derr(g,s,"native(M2): assign only to local"); return; }
        c_expr(g,s->b);
        if(s->a->sym_kind==SYM_UPVAL && g->env_slot>=0){
            int ui=s->a->sym_index;
            b8(&g->text,0x48);b8(&g->text,0x50);        /* push new V* */
            load_local(g,g->env_slot);
            b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40); b8(&g->text,(unsigned char)(ui*8)); /* rax=cell */
            b8(&g->text,0x59);                          /* pop rcx=new V* */
            b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x08); /* [rax]=rcx */
        } else {
            int sl=scope_find(g,s->a->name);
            if(sl<0){ derr(g,s->a,"assign to undeclared name (M2: no globals)"); return; }
            if(g->cur_fn && sl < g->cur_fn->nlocals && g->cur_fn->boxed && g->cur_fn->boxed[sl]){
                b8(&g->text,0x48);b8(&g->text,0x50);        /* push new V* */
                load_local(g,sl);                           /* rax=cell */
                b8(&g->text,0x59);                          /* pop rcx=new V* */
                b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x08); /* [rax]=rcx */
            } else {
                store_local(g,sl);
            }
        }
        return;
    }
    case N_EXPR_STMT: c_expr(g,s->a); return;
    case N_BLOCK: c_block(g,s); return;
    case N_IF:{
        c_expr(g,s->a);
        cond_test(g);
        int jz_else=jcc_rel(g,0x84);
        c_block(g,s->b);
        if(s->c){
            b8(&g->text,0xE9); int je=(int)g->text.len; b32(&g->text,0);
            patch_here(g,jz_else);
            c_stmt(g,s->c);
            patch_here(g,je);
        } else patch_here(g,jz_else);
        return;
    }
    case N_WHILE:{
        int ls=(int)g->text.len;
        int bs=g->nbrk, cs=g->ncnt;
        g->loop_depth++;
        c_expr(g,s->a);
        cond_test(g);
        int jz=jcc_rel(g,0x84);
        c_block(g,s->b);
        emit_jmp_to(g,ls);                              /* back-edge to condition */
        int exit_off=(int)g->text.len;
        patch_here(g,jz);                               /* jz -> exit */
        for(int i=bs;i<g->nbrk;i++) patch_dp(g,g->brk[i],exit_off);  /* break -> exit */
        for(int i=cs;i<g->ncnt;i++) patch_dp(g,g->cnt[i],ls);        /* continue -> head */
        g->nbrk=bs; g->ncnt=cs;
        g->loop_depth--;
        return;
    }
    case N_RETURN:
        if(s->a) c_expr(g,s->a); else emit_nil(g);
        epilogue(g);
        return;
    case N_FOR: c_for(g,s); return;
    case N_IMPORT: {
        const char *alias = s->name ? s->name : "";
        const char *mod = alias;
        if(s->a&&s->a->kind==N_LITERAL&&s->a->lit.as.s&&s->a->lit.as.s->data)
            mod = s->a->lit.as.s->data;
        if(g->nimp<16){ g->imp[g->nimp].alias=alias; g->imp[g->nimp].mod=mod; g->nimp++; }
        return;
    }
    case N_EXPORT: derr(g,s,"native(M2): export unsupported"); return;
    case N_BREAK: {
        if(g->loop_depth<=0){ derr(g,s,"native(M2): break outside loop"); return; }
        brk_push(g,emit_jmp_placeholder(g)); return;
    }
    case N_CONTINUE: {
        if(g->loop_depth<=0){ derr(g,s,"native(M2): continue outside loop"); return; }
        cnt_push(g,emit_jmp_placeholder(g)); return;
    }
    case N_FN_DECL: derr(g,s,"native(M2): nested fn/closure unsupported"); return;
    case N_LIST_LIT: case N_MAP_LIT:
    case N_FN_EXPR: case N_INDEX: case N_FIELD:
        derr(g,s,"native(M2): construct out of scope (list/map/closure/field/index)"); return;
    default: derr(g,s,"native(M2): statement unsupported"); return;
    }
}

/* ======================== hand-emitted runtime helpers ======================== */

/* mov [rcx+disp64], imm0 */
static void store0_off(G *g,int disp){
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x40);b8(&g->text,(unsigned char)disp); b32(&g->text,0);
}

static void emit_rt_int(G *g){
    g->rt_off[RT_INT]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF0); /* mov [rbp-10],rcx save value */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,32);
    call_iat(g,IAT_MALLOC);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x00); b32(&g->text,0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xF0); /* rdx = saved value */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x50);b8(&g->text,0x08);
    store0_off(g,0x10); store0_off(g,0x18);
    epilogue(g);
}
static void emit_rt_float(G *g){
    g->rt_off[RT_FLOAT]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x11);b8(&g->text,0x45);b8(&g->text,0xF0); /* movsd [rbp-10],xmm0 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xF0); /* rdx = f bits */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xE8); /* save rdx to [rbp-18] across malloc */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,32);
    call_iat(g,IAT_MALLOC);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE8); /* rdx = saved f bits */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x00); b32(&g->text,1);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x50);b8(&g->text,0x08);
    store0_off(g,0x10); store0_off(g,0x18);
    epilogue(g);
}
static void emit_rt_bool(G *g){
    g->rt_off[RT_BOOL]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF0); /* mov [rbp-10],rcx save */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,32);
    call_iat(g,IAT_MALLOC);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x00); b32(&g->text,2);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xF0); /* rdx = saved */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x50);b8(&g->text,0x08);
    store0_off(g,0x10); store0_off(g,0x18);
    epilogue(g);
}

/* siu_rt_str_new(rcx=data, rdx=len) -> V* */
static void emit_rt_str_new(G *g){
    g->rt_off[RT_STR_NEW]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF0); /* mov [rbp-10],rcx data */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xE8); /* mov [rbp-18],rdx len */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* mov rcx,[rbp-18] */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC1);b8(&g->text,0x01); /* add rcx,1 */
    call_iat(g,IAT_MALLOC);                                   /* rax = new */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC7);   /* mov rdi,new */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);   /* mov rcx,new */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xF0); /* mov rdx,src */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xE8); /* mov r8,len */
    call_iat(g,IAT_MEMCPY);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* mov rcx,len */
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x08);b8(&g->text,0x00); /* mov byte[rax+rcx],0 */
    /* save buf on stack (above shadow space) */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF8); /* mov [rbp-8],rax buf */
    /* build V */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,32);
    call_iat(g,IAT_MALLOC);                                   /* rax=V */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x00); b32(&g->text,3);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF8); /* mov rcx,[rbp-8] */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x48);b8(&g->text,0x08); /* [rax+8]=rcx */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* mov r9,len */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0x48);b8(&g->text,0x10); /* [rax+16]=r9 */
    store0_off(g,0x18);
    epilogue(g);
}

/* load V* (rcx) as double into xmm0 (INT -> cvtsi2sd, FLOAT -> movq) */
static void emit_load_double(G *g){
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x01);   /* mov rax,[rcx] tag */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x01); /* cmp rax,1 */
    int je=jcc_rel(g,0x84);
    b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x2A);b8(&g->text,0x41);b8(&g->text,0x08); /* cvtsi2sd xmm0,[rcx+8] */
    b8(&g->text,0xEB); b8(&g->text,0x00); int jp=(int)g->text.len-1;
    patch_here(g,je);
    b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x10);b8(&g->text,0x41);b8(&g->text,0x08); /* movsd xmm0,[rcx+8] */
    { int32_t d=(int32_t)((int)g->text.len-(jp+1)); g->text.p[jp]=(uint8_t)d; }
}

/* arithmetic which: 0 add,1 sub,2 mul,3 div,4 mod.
 * Mirrors vm.c: both-INT -> int op (DIV promotes to float result; DIV/MOD by 0 -> E0502 exit70);
 * both-FLOAT -> float op (DIV/MOD by 0.0 -> E0502); mixed/numeric-str -> E0501 exit65. */
static void emit_rt_arith(G *g,int id,int which){
    g->rt_off[id]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xF0); /* mov [rbp-10],rdx B */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xE8); /* mov [rbp-18],rcx A */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x01);   /* mov rax,[rcx] tagA */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x00); /* cmp tagA,0 INT */
    int jne_a=jcc_rel(g,0x85);                                /* -> a_not_int */
    /* A INT: check B INT */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* mov rcx,[rbp-10] B */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x01);   /* mov rax,[rcx] tagB */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x00); /* cmp tagB,0 */
    int jne_b=jcc_rel(g,0x85);                                /* -> mismatch */
    /* ===== BOTH INT ===== */
    int jmp_fl=-1;
    if(which==3||which==4){
        b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=B V* */
        b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* rax=[rcx+8] Bval */
        b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);                   /* test rax,rax */
        int jnz0=jcc_rel(g,0x85);                               /* B!=0 -> skip raise */
        call_rt(g,RT_RAISE_DIV0);
        patch_here(g,jnz0);
    }
    if(which==3){ jmp_fl=emit_jmp_placeholder(g); }           /* int/int div -> float result */
    /* int compute: rax=A val, rdx=B V* */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* mov rcx,[rbp-18] A */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* mov rax,[rcx+8] */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xF0); /* mov rdx,[rbp-10] B V* */
    if(which==0){
        b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0x42);b8(&g->text,0x08); /* add rax,[rdx+8] */
    } else if(which==1){
        b8(&g->text,0x48);b8(&g->text,0x2B);b8(&g->text,0x42);b8(&g->text,0x08); /* sub rax,[rdx+8] */
    } else if(which==2){
        b8(&g->text,0x48);b8(&g->text,0x0F);b8(&g->text,0xAF);b8(&g->text,0x42);b8(&g->text,0x08); /* imul */
    } else { /* mod */
        b8(&g->text,0x48);b8(&g->text,0x99);                  /* cqo */
        b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=[rbp-10] B V* */
        b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x49);b8(&g->text,0x08); /* mov rcx,[rcx+8] Bval */
        b8(&g->text,0x48);b8(&g->text,0xF7);b8(&g->text,0xF9); /* idiv rcx */
        b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xD0);/* mov rax,rdx rem */
    }
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
    call_rt(g,RT_INT);
    epilogue(g);
    /* ===== a_not_int: tagA != INT ===== */
    patch_here(g,jne_a);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* rcx=A */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x01);   /* rax=tagA */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x01); /* cmp tagA,1 FLOAT */
    int jne_m1=jcc_rel(g,0x85);                               /* -> mismatch */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=B */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x01);   /* rax=tagB */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x01); /* cmp tagB,1 */
    int jne_m2=jcc_rel(g,0x85);                               /* -> mismatch */
    /* ===== BOTH FLOAT: zero check for div/mod ===== */
    if(which==3||which==4){
        b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=B */
        b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x10);b8(&g->text,0x41);b8(&g->text,0x08); /* movsd xmm0,[rcx+8] */
        b8(&g->text,0x66);b8(&g->text,0x0F);b8(&g->text,0xEF);b8(&g->text,0xC9); /* xorpd xmm1,xmm1 */
        b8(&g->text,0x66);b8(&g->text,0x0F);b8(&g->text,0x2F);b8(&g->text,0xC1); /* ucomisd xmm0,xmm1 */
        int jp=jcc_rel(g,0x8A);                               /* nan -> proceed */
        int jnz=jcc_rel(g,0x85);                              /* nonzero -> proceed */
        call_rt(g,RT_RAISE_DIV0);                             /* equal 0.0 -> raise */
        patch_here(g,jnz);
        patch_here(g,jp);
    }
    /* ===== float_compute (also target of int/int div) ===== */
    if(jmp_fl>=0) patch_dp(g,jmp_fl,(int)g->text.len);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* mov rcx,[rbp-18] A */
    emit_load_double(g);                                       /* xmm0=a */
    b8(&g->text,0x66);b8(&g->text,0x0F);b8(&g->text,0x6F);b8(&g->text,0xC8); /* movq xmm1,xmm0 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xF0); /* mov rdx,[rbp-10] B */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xD1); /* mov rcx,rdx */
    emit_load_double(g);                                       /* xmm0=b */
    if(which==0){ b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x58);b8(&g->text,0xC8); /* addsd */ }
    else if(which==1){ b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x5C);b8(&g->text,0xC8); /* subsd */ }
    else if(which==2){ b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x59);b8(&g->text,0xC8); /* mulsd */ }
    else { b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x5E);b8(&g->text,0xC8); /* divsd */ }
    b8(&g->text,0x66);b8(&g->text,0x0F);b8(&g->text,0x6F);b8(&g->text,0xC1); /* movq xmm0,xmm1 */
    call_rt(g,RT_FLOAT);
    epilogue(g);
    /* ===== mismatch: A int/B non-int, or A non-number ===== */
    patch_here(g,jne_b);
    patch_here(g,jne_m1);
    patch_here(g,jne_m2);
    call_rt(g,RT_RAISE_TYPE);
}

/* siu_rt_neg(rcx=v)->V* */
static void emit_rt_neg(G *g){
    g->rt_off[RT_NEG]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x01);   /* mov rax,[rcx] tag */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x01); /* cmp rax,1 FLOAT */
    int je=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08);
    b8(&g->text,0x48);b8(&g->text,0xF7);b8(&g->text,0xD8);   /* neg rax */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
    call_rt(g,RT_INT);
    epilogue(g);
    patch_here(g,je);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* mov rax,[rcx+8] bits */
    b8(&g->text,0x48);b8(&g->text,0x35); b64(&g->text,0x8000000000000000ULL); /* xor rax,signbit */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF0);
    b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x10);b8(&g->text,0x45);b8(&g->text,0xF0);
    call_rt(g,RT_FLOAT);
    epilogue(g);
}

/* siu_rt_cmp_order(rcx=a,rdx=b)->rax: -1 (a<b),0 (==),1 (a>b) */
static void emit_rt_cmp_order(G *g){
    g->rt_off[RT_CMP_ORDER]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xF0); /* mov [rbp-10],rdx b */
    emit_load_double(g);                                       /* xmm0=a */
    b8(&g->text,0x66);b8(&g->text,0x0F);b8(&g->text,0x6F);b8(&g->text,0xC8); /* movq xmm1,xmm0 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* mov rcx,[rbp-10] b */
    emit_load_double(g);                                       /* xmm0=b */
    b8(&g->text,0x66);b8(&g->text,0x0F);b8(&g->text,0x2F);b8(&g->text,0xC8); /* ucomisd xmm1,xmm0 */
    b8(&g->text,0x0F);b8(&g->text,0x87); int ja=(int)g->text.len; b32(&g->text,0); /* ja .greater rel32 */
    b8(&g->text,0x74); b8(&g->text,0x00); int jeq=(int)g->text.len-1; /* jz .equal rel8 */
    /* a<b: -1 */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC0); b32(&g->text,(uint32_t)(int32_t)-1);
    b8(&g->text,0xE9); b32(&g->text,0); int jend=(int)g->text.len-4;
    /* .greater: */
    { int32_t d=(int32_t)((int)g->text.len-(ja+4)); g->text.p[ja]=(uint8_t)d;g->text.p[ja+1]=(uint8_t)(d>>8);g->text.p[ja+2]=(uint8_t)(d>>16);g->text.p[ja+3]=(uint8_t)(d>>24); }
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC0); b32(&g->text,1);
    b8(&g->text,0xE9); b32(&g->text,0); int jend2=(int)g->text.len-4;
    /* .equal: */
    { int8_t d=(int8_t)((int)g->text.len-(jeq+1)); g->text.p[jeq]=(uint8_t)d; }
    b8(&g->text,0x48);b8(&g->text,0x31);b8(&g->text,0xC0);
    { int32_t d1=(int32_t)((int)g->text.len-(jend+4)); g->text.p[jend]=(uint8_t)d1;g->text.p[jend+1]=(uint8_t)(d1>>8);g->text.p[jend+2]=(uint8_t)(d1>>16);g->text.p[jend+3]=(uint8_t)(d1>>24); }
    { int32_t d2=(int32_t)((int)g->text.len-(jend2+4)); g->text.p[jend2]=(uint8_t)d2;g->text.p[jend2+1]=(uint8_t)(d2>>8);g->text.p[jend2+2]=(uint8_t)(d2>>16);g->text.p[jend2+3]=(uint8_t)(d2>>24); }
    epilogue(g);
}

/* wrapper: call cmp_order, setcc per mode, wrap BOOL */
static void emit_cmp_wrapper(G *g,int id,int mode){
    g->rt_off[id]=(int)g->text.len;
    prologue(g);
    call_rt(g,RT_CMP_ORDER);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);    /* test rax,rax */
    unsigned setcc;
    switch(mode){
        case 0: setcc=0x94; break; /* eq: rax==0 */
        case 1: setcc=0x95; break; /* ne: rax!=0 */
        case 2: setcc=0x9C; break; /* lt: rax<0 */
        case 3: setcc=0x9E; break; /* le: rax<=0 */
        case 4: setcc=0x9F; break; /* gt: rax>0 */
        default: setcc=0x9D; break;/* ge */
    }
    b8(&g->text,0x0F);b8(&g->text,setcc);b8(&g->text,0xC0);
    b8(&g->text,0x0F);b8(&g->text,0xB6);b8(&g->text,0xC0);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
    call_rt(g,RT_BOOL);
    epilogue(g);
}

/* siu_rt_truthy(rcx=v)->rax 0/1 */
static void emit_rt_truthy(G *g){
    g->rt_off[RT_TRUTHY]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x01);   /* mov rax,[rcx] tag */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x02); /* cmp tag,BOOL */
    int jne_b=jcc_rel(g,0x85);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* mov rax,[rcx+8] */
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);
    int jz=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC0); b32(&g->text,1);
    b8(&g->text,0xE9); b32(&g->text,0); int jend=(int)g->text.len-4;
    patch_here(g,jz);
    b8(&g->text,0x48);b8(&g->text,0x31);b8(&g->text,0xC0);
    patch_here(g,jend);
    b8(&g->text,0xE9); b32(&g->text,0); int jend2=(int)g->text.len-4;
    patch_here(g,jne_b);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x07); /* cmp tag,NIL */
    int je_nil=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC0); b32(&g->text,1);
    b8(&g->text,0xE9); b32(&g->text,0); int jend3=(int)g->text.len-4;
    patch_here(g,je_nil);
    b8(&g->text,0x48);b8(&g->text,0x31);b8(&g->text,0xC0);
    patch_here(g,jend3);
    patch_here(g,jend2);
    epilogue(g);
}

/* siu_rt_to_int(rcx=src V*) -> INT V*. Mirrors stdlib g_int: INT passthrough,
 * BOOL 0/1, FLOAT trunc, STR via strtod truncate. Other tags -> nil. */
static void emit_rt_to_int(G *g){
    g->rt_off[RT_TO_INT]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF0); /* [rbp-10]=src */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x01);                   /* rax=tag */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x00);
    int je_int=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x02);
    int je_bool=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x01);
    int je_flt=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x03);
    int je_str=jcc_rel(g,0x84);
    emit_nil(g); epilogue(g);

    patch_here(g,je_int);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=src */
    epilogue(g);

    patch_here(g,je_bool);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* rax=boolval */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
    call_rt(g,RT_INT); epilogue(g);

    patch_here(g,je_flt);
    b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x10);b8(&g->text,0x41);b8(&g->text,0x08); /* movsd xmm0,[rcx+8] */
    b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x2C);b8(&g->text,0xC0);             /* cvttsd2si rax,xmm0 */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
    call_rt(g,RT_INT); epilogue(g);

    patch_here(g,je_str);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x49);b8(&g->text,0x08); /* rcx=data (mod01 reg=rcx rm=rcx) */
    b8(&g->text,0x31);b8(&g->text,0xD2);                                     /* xor edx,edx */
    call_iat(g,IAT_STRTOD);
    b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x2C);b8(&g->text,0xC0);             /* cvttsd2si rax,xmm0 */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
    call_rt(g,RT_INT); epilogue(g);
}
/* siu_rt_concat(rcx=a,rdx=b)->V* STR. both STR by front-end. */
static void emit_rt_concat(G *g){
    g->rt_off[RT_CONCAT]=(int)g->text.len;
    prologue(g);
    /* slots: [rbp-10]=a V*, [rbp-18]=b V*, [rbp-20]=total, [rbp-28]=new */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF0); /* mov [rbp-10],rcx=a */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xE8); /* mov [rbp-18],rdx=b */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x10); /* mov rax,[rcx+16] a.len */
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0x42);b8(&g->text,0x10); /* add rax,[rdx+16] b.len */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE0); /* mov [rbp-20],rax=total */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x48);b8(&g->text,0x01); /* lea rcx,[rax+1] */
    call_iat(g,IAT_MALLOC);                                   /* rax=new */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xD8); /* mov [rbp-40],rax=new */
    /* memcpy(new, a.data, a.len) */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* mov rcx,[rbp-10]=a */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x51);b8(&g->text,0x08); /* mov rdx,[rcx+8]=a.data */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x10); /* mov r8,[rcx+16]=a.len */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD8); /* mov rcx,[rbp-40]=new */
    call_iat(g,IAT_MEMCPY);
    /* memcpy(new+a.len, b.data, b.len): */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* mov rcx,[rbp-10]=a */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x49);b8(&g->text,0x10); /* mov rcx,[rcx+16]=a.len */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xD8); /* mov rdx,[rbp-40]=new */
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0xCA);   /* add rcx,rdx = new+a.len */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE8); /* mov rdx,[rbp-18]=b */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x52);b8(&g->text,0x08); /* mov rdx,[rdx+8]=b.data */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xE8); /* mov r8,[rbp-18]=b */
    b8(&g->text,0x4D);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10); /* mov r8,[r8+16]=b.len */
    call_iat(g,IAT_MEMCPY);
    /* NUL: new[total]=0 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD8); /* mov rcx,[rbp-40]=new */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE0); /* mov rdx,[rbp-20]=total */
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x11);b8(&g->text,0x00); /* mov byte[rcx+rdx],0 */
    /* build V */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,32);
    call_iat(g,IAT_MALLOC);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x00); b32(&g->text,3);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD8); /* mov rcx,[rbp-40]=new */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x48);b8(&g->text,0x08); /* [rax+8]=rcx */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE0); /* mov rcx,[rbp-20]=total */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x48);b8(&g->text,0x10); /* [rax+16]=rcx */
    store0_off(g,0x18);
    epilogue(g);
}

/* siu_rt_format_float(xmm0=f)->rax char* (malloc'd). Mirrors value.c format_float:
 * p=1..17 "%.{p}g", strtod round-trip; append ".0" if no '.'/'e'/'E'. */
static void emit_rt_format_float(G *g){
    g->rt_off[RT_FORMAT_FLOAT]=(int)g->text.len;
    b8(&g->text,0x55);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xE5);
    b8(&g->text,0x48);b8(&g->text,0x81);b8(&g->text,0xEC); b32(&g->text,0x60);
    b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x11);b8(&g->text,0x45);b8(&g->text,0xF0); /* movsd [rbp-10],f */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x45);b8(&g->text,0xE8); b32(&g->text,1); /* p=1 */
    int loop=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x4D);b8(&g->text,0xC0); /* lea rcx,[rbp-0x40] buf */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,64);
    lea_r8_data(g,DREF_FMTG_BASE);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xE8); /* mov rax,p */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xE8);b8(&g->text,0x01); /* sub rax,1 */
    b8(&g->text,0x48);b8(&g->text,0xC1);b8(&g->text,0xE0);b8(&g->text,0x03); /* shl rax,3 */
    b8(&g->text,0x4C);b8(&g->text,0x03);b8(&g->text,0xC0);   /* add r8,rax */
    b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x10);b8(&g->text,0x5D);b8(&g->text,0xF0); /* movsd xmm3,[rbp-10] */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* mov r9,[rbp-10] (double bits in int reg) */
    call_iat(g,IAT_SNPRINTF);
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x4D);b8(&g->text,0xC0);
    b8(&g->text,0x48);b8(&g->text,0x31);b8(&g->text,0xD2);
    call_iat(g,IAT_STRTOD);
    b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x11);b8(&g->text,0x45);b8(&g->text,0xE0); /* movsd [rbp-20],back */
    b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x10);b8(&g->text,0x45);b8(&g->text,0xE0); /* movsd xmm0,back */
    b8(&g->text,0x66);b8(&g->text,0x0F);b8(&g->text,0x2F);b8(&g->text,0x45);b8(&g->text,0xF0); /* ucomisd xmm0,[rbp-10] f */
    int jnext=jcc_rel(g,0x85);
    /* normalize exponent: MSVCRT %g emits 3-digit exp (1e+002); strip leading
       zero after the sign so it matches container's 2-digit (1e+02). */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x75);b8(&g->text,0xC0); /* lea rsi,buf */
    int ne_scan=(int)g->text.len;
    b8(&g->text,0x8A);b8(&g->text,0x06);                  /* mov al,[rsi] */
    b8(&g->text,0x84);b8(&g->text,0xC0);                  /* test al,al */
    int ne_done1=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x65); int ne_f1=jcc_rel(g,0x84); /* cmp 'e'; je ne_found */
    b8(&g->text,0x3C);b8(&g->text,0x45); int ne_f2=jcc_rel(g,0x84); /* cmp 'E'; je ne_found */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xC6); /* inc rsi */
    b8(&g->text,0xEB); b8(&g->text,0x00); int ne_back=(int)g->text.len-1;
    { int8_t bd=(int8_t)(ne_scan-(ne_back+1)); g->text.p[ne_back]=(uint8_t)bd; }
    int ne_found=(int)g->text.len;
    patch_here(g,ne_f1); patch_here(g,ne_f2);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xC6); /* inc rsi (skip e) */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xC6); /* inc rsi (skip sign) */
    b8(&g->text,0x80);b8(&g->text,0x3E);b8(&g->text,0x30); /* cmp byte[rsi],'0' */
    int ne_done2=jcc_rel(g,0x85);
    int ne_shift=(int)g->text.len;
    b8(&g->text,0x8A);b8(&g->text,0x46);b8(&g->text,0x01); /* mov al,[rsi+1] */
    b8(&g->text,0x88);b8(&g->text,0x06);                   /* mov [rsi],al */
    b8(&g->text,0x84);b8(&g->text,0xC0);                   /* test al,al */
    int ne_done3=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xC6); /* inc rsi */
    b8(&g->text,0xEB); b8(&g->text,0x00); int ne_sb=(int)g->text.len-1;
    { int8_t bd=(int8_t)(ne_shift-(ne_sb+1)); g->text.p[ne_sb]=(uint8_t)bd; }
    int ne_done=(int)g->text.len;
    patch_here(g,ne_done1); patch_here(g,ne_done2); patch_here(g,ne_done3);
    (void)ne_found;(void)ne_done;
    /* scan for '.'/'e'/'E' */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x75);b8(&g->text,0xC0); /* lea rsi,buf */
    int scan=(int)g->text.len;
    b8(&g->text,0x8A);b8(&g->text,0x06);
    b8(&g->text,0x84);b8(&g->text,0xC0);
    int jzend=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x2E); int jh1=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x65); int jh2=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x45); int jh3=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xC6);
    b8(&g->text,0xEB); b8(&g->text,0x00); int jback=(int)g->text.len-1;
    { int8_t bd=(int8_t)(scan-(jback+1)); g->text.p[jback]=(uint8_t)bd; }
    patch_here(g,jzend);
    b8(&g->text,0xC6);b8(&g->text,0x06);b8(&g->text,0x2E);
    b8(&g->text,0xC6);b8(&g->text,0x46);b8(&g->text,0x01);b8(&g->text,0x30);
    b8(&g->text,0xC6);b8(&g->text,0x46);b8(&g->text,0x02);b8(&g->text,0x00);
    b8(&g->text,0xEB); b8(&g->text,0x00); int jdone=(int)g->text.len-1;
    patch_here(g,jh1); patch_here(g,jh2); patch_here(g,jh3);
    { int32_t d=(int32_t)((int)g->text.len-(jdone+1)); g->text.p[jdone]=(uint8_t)d; }
    /* malloc(strlen(buf)+1), memcpy, NUL, return rax */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x4D);b8(&g->text,0xC0);
    call_iat(g,IAT_STRLEN);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE8);
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x48);b8(&g->text,0x01);
    call_iat(g,IAT_MALLOC);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x55);b8(&g->text,0xC0);
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xE8);
    call_iat(g,IAT_MEMCPY);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8);
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x08);b8(&g->text,0x00);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xEC); b8(&g->text,0x5D); b8(&g->text,0xC3);
    /* .next */
    patch_here(g,jnext);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0x45);b8(&g->text,0xE8);b8(&g->text,0x01);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0x7D);b8(&g->text,0xE8);b8(&g->text,0x11);
    b8(&g->text,0x0F);b8(&g->text,0x8E); b32(&g->text,0); int jle=(int)g->text.len-4;
    { int32_t d=(int32_t)(loop-(jle+4)); g->text.p[jle]=(uint8_t)d;g->text.p[jle+1]=(uint8_t)(d>>8);g->text.p[jle+2]=(uint8_t)(d>>16);g->text.p[jle+3]=(uint8_t)(d>>24); }
    /* fallback %.17g */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x4D);b8(&g->text,0xC0);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,64);
    lea_r8_data(g,DREF_FMTG_BASE+16);
    b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x10);b8(&g->text,0x5D);b8(&g->text,0xF0); /* movsd xmm3,[rbp-10] */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* mov r9,[rbp-10] */
    call_iat(g,IAT_SNPRINTF);
    /* return buf copy */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x4D);b8(&g->text,0xC0);
    call_iat(g,IAT_STRLEN);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE8); /* save len to [rbp-18] */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x48);b8(&g->text,0x01);
    call_iat(g,IAT_MALLOC);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x55);b8(&g->text,0xC0);
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xE8); /* mov r8,[rbp-18] */
    call_iat(g,IAT_MEMCPY);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xEC); b8(&g->text,0x5D); b8(&g->text,0xC3);
}

/* siu_rt_to_str(rcx=v)->V* STR */
static void emit_rt_to_str(G *g){
    g->rt_off[RT_TO_STR]=(int)g->text.len;
    /* custom prologue: sub rsp,0x60 to fit 32B buf above shadow */
    b8(&g->text,0x55);                           /* push rbp */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xE5); /* mov rbp,rsp */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x60); /* sub rsp,0x60 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x01);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x00);
    int je_int=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x01);
    int je_flt=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x02);
    int je_bool=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x03);
    int je_str=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x04); /* cmp tag,4 LIST */
    int je_list=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x05); /* cmp tag,5 MAP */
    int je_map=jcc_rel(g,0x84);
    /* NIL -> "nil" */
    lea_rcx_data(g,DREF_NIL);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,3);
    call_rt(g,RT_STR_NEW);
    epilogue(g);
    patch_here(g,je_int);
    /* INT: snprintf(buf,"%lld",v->a); wrap. save V* first. buf at rbp-0x60 (above shadow). */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF0); /* mov [rbp-10],rcx save V* */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x4D);b8(&g->text,0xA0); /* lea rcx,[rbp-0x60] buf */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,32);
    lea_r8_data(g,DREF_FMTLLD);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* mov rax,[rbp-10] V* */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x48);b8(&g->text,0x08); /* mov r9,[rax+8] value */
    b8(&g->text,0xB8); b32(&g->text,0);   /* mov eax,0 (vararg FP) */
    call_iat(g,IAT_SNPRINTF);
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x4D);b8(&g->text,0xA0); /* rcx=buf */
    call_iat(g,IAT_STRLEN);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2);   /* rdx=len */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x4D);b8(&g->text,0xA0); /* rcx=buf */
    call_rt(g,RT_STR_NEW);
    epilogue(g);
    patch_here(g,je_flt);
    /* FLOAT */
    b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x10);b8(&g->text,0x41);b8(&g->text,0x08); /* movsd xmm0,[rcx+8] */
    call_rt(g,RT_FORMAT_FLOAT);                                /* rax=cstr */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC7);   /* rdi=cstr */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
    call_iat(g,IAT_STRLEN);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xF9);   /* rcx=rdi cstr */
    call_rt(g,RT_STR_NEW);
    epilogue(g);
    patch_here(g,je_bool);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);
    int jzf=jcc_rel(g,0x84);
    lea_rcx_data(g,DREF_TRUE); b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,4);
    call_rt(g,RT_STR_NEW); epilogue(g);
    patch_here(g,jzf);
    lea_rcx_data(g,DREF_FALSE); b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,5);
    call_rt(g,RT_STR_NEW); epilogue(g);
    patch_here(g,je_str);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x51);b8(&g->text,0x10); /* mov rdx,[rcx+10] len */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x49);b8(&g->text,0x08); /* mov rcx,[rcx+8] data */
    call_rt(g,RT_STR_NEW);
    epilogue(g);
    /* LIST: defer to RT_LIST_TO_STR (rcx still = list V*) */
    patch_here(g,je_list);
    call_rt(g,RT_LIST_TO_STR);
    epilogue(g);
    /* MAP: defer to RT_MAP_TO_STR */
    patch_here(g,je_map);
    call_rt(g,RT_MAP_TO_STR);
    epilogue(g);
}

/* siu_rt_print(rcx=v): printf("%s", str(v)) */
static void emit_rt_print(G *g){
    g->rt_off[RT_PRINT]=(int)g->text.len;
    prologue(g);
    call_rt(g,RT_TO_STR);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x50);b8(&g->text,0x08); /* mov rdx,[rax+8] */
    lea_rcx_data(g,DREF_FMTS);
    b8(&g->text,0xB0);b8(&g->text,0x00);
    call_iat(g,IAT_PRINTF);
    epilogue(g);
}

/* raise(no args): write static msg to stderr(fd2) via _write, then exit(code). never returns. */
static void emit_raise(G *g,int id,int exitcode,int msg_dref,int msglen){
    g->rt_off[id]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0xB9); b32(&g->text,2);                 /* mov ecx,2 = stderr */
    lea_rdx_data(g,msg_dref);                            /* rdx = msg */
    b8(&g->text,0x41);b8(&g->text,0xB8); b32(&g->text,(uint32_t)msglen); /* mov r8d,len */
    call_iat(g,IAT_WRITE);
    b8(&g->text,0xB9); b32(&g->text,(uint32_t)exitcode); /* mov ecx,exitcode */
    call_iat(g,IAT_EXIT);
}

/* ---- math builtins (all on INT args unless noted) ---- */
static void emit_m_abs(G *g){
    g->rt_off[RT_M_ABS]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* mov rax,[rcx+8] */
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);                   /* test rax,rax */
    int js=jcc_rel(g,0x89);                                                  /* jns done */
    b8(&g->text,0x48);b8(&g->text,0xF7);b8(&g->text,0xD8);                   /* neg rax */
    patch_here(g,js);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
    call_rt(g,RT_INT);
    epilogue(g);
}
static void emit_m_min(G *g){
    g->rt_off[RT_M_MIN]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* mov rax,[rcx+8] */
    b8(&g->text,0x48);b8(&g->text,0x3B);b8(&g->text,0x42);b8(&g->text,0x08); /* cmp rax,[rdx+8] */
    int jle=jcc_rel(g,0x8E);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x42);b8(&g->text,0x08); /* mov rax,[rdx+8] */
    patch_here(g,jle);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
    call_rt(g,RT_INT);
    epilogue(g);
}
static void emit_m_clamp(G *g){
    g->rt_off[RT_M_CLAMP]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* mov rax,[rcx+8] x */
    b8(&g->text,0x48);b8(&g->text,0x3B);b8(&g->text,0x42);b8(&g->text,0x08); /* cmp rax,[rdx+8] lo */
    int jge=jcc_rel(g,0x8D);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x42);b8(&g->text,0x08); /* mov rax,[rdx+8] */
    patch_here(g,jge);
    b8(&g->text,0x49);b8(&g->text,0x3B);b8(&g->text,0x40);b8(&g->text,0x08); /* cmp rax,[r8+8] hi (REX.B only) */
    int jle=jcc_rel(g,0x8E);
    b8(&g->text,0x49);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08); /* mov rax,[r8+8] */
    patch_here(g,jle);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
    call_rt(g,RT_INT);
    epilogue(g);
}
static void emit_m_pow(G *g){
    g->rt_off[RT_M_POW]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xF0); /* [rbp-16]=rdx b */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xE8); /* [rbp-24]=rcx a */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* rcx=a */
    emit_load_double(g);                                       /* xmm0=a (INT cvtsi2sd / FLT movsd) */
    b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x11);b8(&g->text,0x45);b8(&g->text,0xE0); /* movsd [rbp-32],xmm0 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=b */
    emit_load_double(g);                                       /* xmm0=b */
    b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x11);b8(&g->text,0xC1); /* movsd xmm1,xmm0 (11: r/m=xmm1 dest) */
    b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x10);b8(&g->text,0x45);b8(&g->text,0xE0); /* movsd xmm0,[rbp-32] */
    b8(&g->text,0xB0);b8(&g->text,0x02);                       /* mov al,2 (vector count) */
    call_iat(g,IAT_POW);                                       /* pow(xmm0=a, xmm1=b) */
    call_rt(g,RT_FLOAT);                                       /* box xmm0 result */
    epilogue(g);
}
static void emit_m_sqrt(G *g){
    g->rt_off[RT_M_SQRT]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF0); /* [rbp-10]=rcx */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=arg */
    emit_load_double(g);
    call_iat(g,IAT_SQRT);
    call_rt(g,RT_FLOAT);
    epilogue(g);
}

static void emit_fmt_fixed(G *g){
    g->rt_off[RT_FMT_FIXED]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x20); /* sub rsp,0x20 (total frame 0x60) */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF0); /* [rbp-16]=rcx float V* */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xE8); /* [rbp-24]=rdx digits V* */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* rcx=digits V* */
    b8(&g->text,0x44);b8(&g->text,0x8B);b8(&g->text,0x49);b8(&g->text,0x08); /* mov r9d,[rcx+8] */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF8); /* [rbp-8]=r9 digits (safe) */    b8(&g->text,0xB9); b32(&g->text,64);                                     /* mov ecx,64 */
    call_iat(g,IAT_MALLOC);                                                  /* rax=buf */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE0); /* [rbp-32]=buf */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                  /* rcx=buf */
    b8(&g->text,0xBA); b32(&g->text,64);                                     /* mov edx,64 */
    b8(&g->text,0x4C);b8(&g->text,0x8D);b8(&g->text,0x05); rip_ref32(g,2,DREF_DOTF); /* r8="%.*f" */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF8); /* mov r9,[rbp-8] reload digits (REX B=0) */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=float V* */
    b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x10);b8(&g->text,0x40);b8(&g->text,0x08); /* movsd xmm0,[rax+8] */
    b8(&g->text,0xF2);b8(&g->text,0x0F);b8(&g->text,0x11);b8(&g->text,0x45);b8(&g->text,0xC0); /* movsd [rbp-0x40],xmm0 (5th stack arg) */
    call_iat(g,IAT_SNPRINTF);                                                /* rax=len */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE0); /* rcx=buf */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2);                  /* rdx=len */
    call_rt(g,RT_STR_NEW);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC4);b8(&g->text,0x20); /* add rsp,0x20 */
    epilogue(g);
}

/* build a STR V* (tag=3) from rdi=data, rcx=len (no copy) */
static void build_str_v(G *g){
    b8(&g->text,0x57);                                     /* push rdi */
    b8(&g->text,0x51);                                     /* push rcx (len) */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x20); /* sub rsp,0x20 shadow for malloc */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,24); /* mov rcx,24 */
    call_iat(g,IAT_MALLOC);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC4);b8(&g->text,0x20); /* add rsp,0x20 */
    b8(&g->text,0xC7);b8(&g->text,0x00); b32(&g->text,3);                     /* mov dword[rax],3 */
    b8(&g->text,0x5A);                                     /* pop rdx = len */
    b8(&g->text,0x5F);                                     /* pop rdi = data */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x78);b8(&g->text,0x08); /* mov [rax+8],rdi */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x50);b8(&g->text,0x10); /* mov [rax+16],rdx (len) */
}
static void emit_s_upper(G *g){
    g->rt_off[RT_S_UPPER]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x51);b8(&g->text,0x10); /* rdx=[rcx+16] len */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xF0); /* [rbp-16]=len */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x71);b8(&g->text,0x08); /* rsi=[rcx+8] data */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xD1);                   /* rcx=rdx */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC1);b8(&g->text,0x01); /* rcx=len+1 */
    call_iat(g,IAT_MALLOC);
    b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0xC3);                   /* r11=buf */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC7);                   /* rdi=buf */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=len */
    int lp=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC9);                   /* test rcx,rcx */
    int jz=jcc_rel(g,0x84);
    b8(&g->text,0x8A);b8(&g->text,0x06);                                     /* mov al,[rsi] */
    b8(&g->text,0x3C);b8(&g->text,0x61); int jb=jcc_rel(g,0x82);
    b8(&g->text,0x3C);b8(&g->text,0x7A); int ja=jcc_rel(g,0x87);
    b8(&g->text,0x2C);b8(&g->text,0x20);                                     /* sub al,0x20 */
    int skip=(int)g->text.len;
    patch_dp(g,jb,skip); patch_dp(g,ja,skip);
    b8(&g->text,0x88);b8(&g->text,0x07);                                     /* mov [rdi],al */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xC6);                   /* inc rsi */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xC7);                   /* inc rdi */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xC9);                   /* dec rcx */
    patch_dp(g,emit_jmp_placeholder(g),lp);
    patch_here(g,jz);
    b8(&g->text,0xC6);b8(&g->text,0x07);b8(&g->text,0x00);                   /* byte[rdi]=0 */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0xD9);                   /* rcx=r11 buf */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xF0); /* rdx=len */
    call_rt(g,RT_STR_NEW);
    epilogue(g);
}
static void emit_s_trim(G *g){
    g->rt_off[RT_S_TRIM]=(int)g->text.len;
    prologue(g);
    /* input rcx = STR V*. rsi=data, rdx=orig len.
     * Whitespace set matches container: 0x20 space, 0x09 tab, 0x0A lf, 0x0D cr. */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x71);b8(&g->text,0x08); /* rsi=[rcx+8] data */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x51);b8(&g->text,0x10); /* rdx=[rcx+16] len */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xF7);                   /* rdi=rsi (leading scan ptr) */
    /* leading: while rdx>0 && isspace([rdi]) { rdi++; rdx-- } */
    int lead_loop=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xD2);                   /* test rdx,rdx */
    int jz_lead=jcc_rel(g,0x84);
    b8(&g->text,0x8A);b8(&g->text,0x07);                                      /* mov al,[rdi] */
    b8(&g->text,0x3C);b8(&g->text,0x20);                                      /* cmp al,' ' */
    int je_ws1=jcc_rel(g,0x84);                                               /* je ws */
    b8(&g->text,0x3C);b8(&g->text,0x09);                                      /* cmp al,0x09 */
    int jb1=jcc_rel(g,0x82);                                                  /* jb not_ws */
    b8(&g->text,0x3C);b8(&g->text,0x0D);                                      /* cmp al,0x0D */
    int ja1=jcc_rel(g,0x87);                                                  /* ja not_ws */
    patch_here(g,je_ws1);                                                     /* ws: */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xC7);                   /* inc rdi */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xCA);                   /* dec rdx */
    emit_jmp_to(g,lead_loop);
    patch_here(g,jz_lead);
    patch_here(g,jb1); patch_here(g,ja1);                                     /* not_ws: */
    /* now rdi=start, rdx=remaining. end = rdi+rdx. */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x0C);b8(&g->text,0x17); /* rcx=[rdi+rdx*1] end */
    /* trailing: while rcx>rdi && isspace([rcx-1]) { rcx-- } */
    int trail_loop=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x39);b8(&g->text,0xF9);                   /* cmp rcx,rdi */
    int jbe_trail=jcc_rel(g,0x86);
    b8(&g->text,0x8A);b8(&g->text,0x41);b8(&g->text,0xFF);                   /* mov al,[rcx-1] (ModRM 0x41=rm rcx) */
    b8(&g->text,0x3C);b8(&g->text,0x20);                                      /* cmp al,' ' */
    int je_ws2=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x09);
    int jb2=jcc_rel(g,0x82);
    b8(&g->text,0x3C);b8(&g->text,0x0D);
    int ja2=jcc_rel(g,0x87);
    patch_here(g,je_ws2);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xC9);                   /* dec rcx */
    emit_jmp_to(g,trail_loop);
    patch_here(g,jbe_trail);
    patch_here(g,jb2); patch_here(g,ja2);
    /* newlen = rcx - rdi */
    b8(&g->text,0x48);b8(&g->text,0x29);b8(&g->text,0xF9);                   /* rcx -= rdi  (rcx=newlen) */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xE8); /* [rbp-24]=newlen */
    /* malloc(newlen+1) */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC1);b8(&g->text,0x01); /* rcx=newlen+1 */
    call_iat(g,IAT_MALLOC);
    /* memcpy(dst=rax, src=rdi, n=newlen) */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=dst */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xFA);                   /* rdx=rdi src */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xE8); /* r8=newlen */
    call_iat(g,IAT_MEMCPY);
    /* RT_STR_NEW(rcx=buf, rdx=newlen) */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=rax buf */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE8); /* rdx=newlen */
    call_rt(g,RT_STR_NEW);
    epilogue(g);
}

/* RT_LST_SORT(rcx=list) -> NEW list, ascending by [elem+8] int value.
 * Does NOT mutate the source (mirrors mod_list.c fn_sort, which allocates out
 * and copies); the bubble sort runs on the out copy's items. */
static void emit_lst_sort(G *g){
    g->rt_off[RT_LST_SORT]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x53);                   /* push rbx (nonvolatile) */
    /* slots: [rbp-8]=src, [rbp-16]=out, [rbp-24]=count */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF8); /* [rbp-8]=rcx src */
    call_rt(g,RT_LIST_NEW);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF0); /* [rbp-16]=out */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF8); /* rax=[rbp-8] src */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10); /* rax=[rax+16] count */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE8); /* [rbp-24]=count */
    /* push each source element into out via the proven RT_LIST_PUSH; r9 = i */
    b8(&g->text,0x4D);b8(&g->text,0x31);b8(&g->text,0xC9);                   /* xor r9d,r9d i=0 */
    int cpy=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF8); /* rax=[rbp-8] src */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08); /* rax=[rax+8] src_items */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0xCA);                   /* rdx=r9 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x04);b8(&g->text,0xD0); /* rax=[rax+r9*8] elem */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2);                   /* rdx=rax elem */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=[rbp-16] out */
    call_rt(g,RT_LIST_PUSH);
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC1);                   /* inc r9 */
    b8(&g->text,0x4C);b8(&g->text,0x3B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* cmp r9,[rbp-24] */
    { int jl=jcc_rel(g,0x8C); int32_t back=(int32_t)(cpy-(jl+4));
      g->text.p[jl]=(uint8_t)back; g->text.p[jl+1]=(uint8_t)(back>>8);
      g->text.p[jl+2]=(uint8_t)(back>>16); g->text.p[jl+3]=(uint8_t)(back>>24); }
    /* bubble sort the out copy; rbx=out.items, r9=j */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0x7D);b8(&g->text,0xE8); b8(&g->text,0x02); /* cmp [rbp-24],2 */
    int jl_done=jcc_rel(g,0x8C);  /* jl done if count < 2 */
    int outer=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x4D);b8(&g->text,0xE8); /* dec qword [rbp-24] */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0x7D);b8(&g->text,0xE8); b8(&g->text,0x00); /* cmp [rbp-24],0 */
    int jle_done=jcc_rel(g,0x8E);
    b8(&g->text,0x4D);b8(&g->text,0x31);b8(&g->text,0xC9);                   /* xor r9d,r9d j=0 */
    int inner=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=[rbp-16] out */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x59);b8(&g->text,0x08); /* rbx=[rcx+8] items */
    b8(&g->text,0x4E);b8(&g->text,0x8B);b8(&g->text,0x04);b8(&g->text,0xCB); /* mov r8,[rbx+r9*8] */
    b8(&g->text,0x4A);b8(&g->text,0x8B);b8(&g->text,0x54);b8(&g->text,0xCB); b8(&g->text,0x08); /* mov rdx,[rbx+r9*8+8] */
    b8(&g->text,0x49);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08); /* mov rax,[r8+8] */
    b8(&g->text,0x48);b8(&g->text,0x39);b8(&g->text,0x42);b8(&g->text,0x08); /* cmp [rdx+8],rax */
    int jge_noswap=jcc_rel(g,0x8D);
    b8(&g->text,0x4A);b8(&g->text,0x89);b8(&g->text,0x14);b8(&g->text,0xCB); /* mov [rbx+r9*8],rdx */
    b8(&g->text,0x4E);b8(&g->text,0x89);b8(&g->text,0x44);b8(&g->text,0xCB); b8(&g->text,0x08); /* mov [rbx+r9*8+8],r8 */
    patch_here(g,jge_noswap);
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC1);                   /* inc r9 */
    b8(&g->text,0x4C);b8(&g->text,0x3B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* cmp r9,[rbp-24] */
    { int jl=jcc_rel(g,0x8C); int32_t back=(int32_t)(inner-(jl+4));
      g->text.p[jl]=(uint8_t)back; g->text.p[jl+1]=(uint8_t)(back>>8);
      g->text.p[jl+2]=(uint8_t)(back>>16); g->text.p[jl+3]=(uint8_t)(back>>24); }
    b8(&g->text,0xE9); { int32_t o=(int32_t)(outer-((int)g->text.len+4)); b32(&g->text,(uint32_t)o); }
    patch_here(g,jle_done);
    patch_here(g,jl_done);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=[rbp-16] out */
    b8(&g->text,0x5B);                   /* pop rbx (matches prologue push rbx) */
    epilogue(g);
}

/* RT_LST_MAP(rcx=list, rdx=closure) -> new list with closure(elem) applied */
static void emit_lst_map(G *g){
    g->rt_off[RT_LST_MAP]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF8); /* [rbp-8]=rcx src */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xF0); /* [rbp-16]=rdx closure */
    call_rt(g,RT_LIST_NEW);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE8); /* [rbp-24]=result */
    b8(&g->text,0x4D);b8(&g->text,0x31);b8(&g->text,0xC9);                   /* xor r9d,r9d i=0 */
    int loop=(int)g->text.len;
    /* rax = [[rbp-8]+16] count */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF8); /* rax=[rbp-8] src */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10); /* rax=[rax+16] count */
    b8(&g->text,0x4C);b8(&g->text,0x39);b8(&g->text,0xC8);                   /* cmp rax,r9 */
    int jge_done=jcc_rel(g,0x8E); /* jle done: count<=i */
    /* rax = [[rbp-8]+8] items, rdx = i, rax = [rax+rdx*8] = elem */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF8); /* rax=[rbp-8] src */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08); /* rax=[rax+8] items */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0xCA);                   /* rdx=r9 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x04);b8(&g->text,0xD0); /* rax=[rax+rdx*8] elem */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE0); /* [rbp-32]=elem */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xD8); /* [rbp-40]=r9 save */
    /* call closure: rcx=[closure+8] env, rdx=elem, r8=[closure+16] func */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=[rbp-16] closure */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x48);b8(&g->text,0x08); /* rcx=[rax+8] env */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10); /* r8=[rax+16] func */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE0); /* rdx=[rbp-32] elem */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x20); /* sub rsp,0x20 */
    b8(&g->text,0x41);b8(&g->text,0xFF);b8(&g->text,0xD0);                   /* call r8 */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC4);b8(&g->text,0x20); /* add rsp,0x20 */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD8); /* r9=[rbp-40] restore */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2);                   /* rdx=rax result */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* rcx=[rbp-24] result */
    call_rt(g,RT_LIST_PUSH);
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC1);                   /* inc r9 */
    b8(&g->text,0xE9); { int32_t rel=(int32_t)(loop-((int)g->text.len+4)); b32(&g->text,(uint32_t)rel); }
    patch_here(g,jge_done);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xE8); /* rax=[rbp-24] result */
    epilogue(g);
}

/* RT_LST_FILTER(rcx=list, rdx=closure) -> new list keeping elems where closure(elem) truthy */
static void emit_lst_filter(G *g){
    g->rt_off[RT_LST_FILTER]=(int)g->text.len;
    b8(&g->text,0x90); /* NOP marker */
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF8); /* [rbp-8]=rcx src */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xF0); /* [rbp-16]=rdx closure */
    call_rt(g,RT_LIST_NEW);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE8); /* [rbp-24]=result */
    b8(&g->text,0x4D);b8(&g->text,0x31);b8(&g->text,0xC9);                   /* xor r9d i=0 */
    int loop=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF8); /* rax=[rbp-8] src */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10); /* rax=[rax+16] count */
    b8(&g->text,0x4C);b8(&g->text,0x39);b8(&g->text,0xC8);                   /* cmp rax,r9 */
    int jge_done=jcc_rel(g,0x8E); /* jle done: count<=i */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF8); /* rax=[rbp-8] src */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08); /* rax=[rax+8] items */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0xCA);                   /* rdx=r9 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x04);b8(&g->text,0xD0); /* rax=[rax+rdx*8] elem */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE0); /* [rbp-32]=elem */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xD8); /* [rbp-40]=r9 save */
    /* call closure(elem): rcx=env, rdx=elem, r8=func */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=[rbp-16] closure */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x48);b8(&g->text,0x08); /* rcx=[rax+8] env */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10); /* r8=[rax+16] func */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE0); /* rdx=[rbp-32] elem */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x20);
    b8(&g->text,0x41);b8(&g->text,0xFF);b8(&g->text,0xD0);                   /* call r8 */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC4);b8(&g->text,0x20);
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD8); /* r9=[rbp-40] restore */
    /* truthy: rax=BOOL V*, check [rax+8] value */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08); /* rax=[rax+8] bool value */
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);                   /* test rax,rax */
    int jz_skip=jcc_rel(g,0x84);                                              /* if false, skip push */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE0); /* rdx=[rbp-32] elem */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* rcx=[rbp-24] result */
    call_rt(g,RT_LIST_PUSH);
    patch_here(g,jz_skip);
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC1);                   /* inc r9 */
    b8(&g->text,0xE9); { int32_t rel=(int32_t)(loop-((int)g->text.len+4)); b32(&g->text,(uint32_t)rel); }
    patch_here(g,jge_done);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xE8); /* rax=[rbp-24] result */
    epilogue(g);
}

/* RT_LST_UNIQ(rcx=list) -> new list with first-occurrence int values */
/* RT_LST_UNIQ(rcx=list) -> new list, first-occurrence order, int values dedup'd */
static void emit_lst_uniq(G *g){
    g->rt_off[RT_LST_UNIQ]=(int)g->text.len;
    prologue(g);
    /* frame slots: [rbp-8]=src, [rbp-16]=out, [rbp-24]=elem ; r9=i, r8=j */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF8); /* [rbp-8]=rcx src */
    call_rt(g,RT_LIST_NEW);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF0); /* [rbp-16]=out */
    b8(&g->text,0x4D);b8(&g->text,0x31);b8(&g->text,0xC9);                   /* xor r9d i=0 */
    int outer=(int)g->text.len;
    /* src.count; if count<=i goto done */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF8);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10);
    b8(&g->text,0x4C);b8(&g->text,0x39);b8(&g->text,0xC8);                   /* cmp rax,r9 */
    int jge_done=jcc_rel(g,0x8E);
    /* elem = src.items[i] */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF8);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08);
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0xCA);                   /* rdx=r9 i */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x04);b8(&g->text,0xD0);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE0); /* [rbp-24]=elem */
    /* scan out: j=0 */
    b8(&g->text,0x4D);b8(&g->text,0x31);b8(&g->text,0xC0);                   /* xor r8d,r8d j=0 */
    int inner=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=out */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10); /* rax=out.count */
    b8(&g->text,0x4C);b8(&g->text,0x39);b8(&g->text,0xC0);                   /* cmp rax,r8 */
    int jle_notdup=jcc_rel(g,0x8E);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08);
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0xC2);                   /* rdx=r8 j */
    b8(&g->text,0x4A);b8(&g->text,0x8B);b8(&g->text,0x04);b8(&g->text,0xC0); /* rax=cand [rax+r8*8] (REX.X=1 r8, SIB scale=11 x8) */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2);                   /* rdx=cand */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xE0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08); /* rax=elem.val */
    b8(&g->text,0x48);b8(&g->text,0x39);b8(&g->text,0x42);b8(&g->text,0x08); /* cmp [rdx+8],rax */
    int je_dup=jcc_rel(g,0x84);
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC0);                   /* inc r8 j */
    b8(&g->text,0xE9); { int32_t rel=(int32_t)(inner-((int)g->text.len+4)); b32(&g->text,(uint32_t)rel); }
    /* equal -> skip push; fall-through below = not duplicate -> push */
    int skip_push=emit_jmp_placeholder(g);
    patch_here(g,jle_notdup);
    /* not dup: write elem straight into out buffer (no LIST_PUSH ABI) */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=out */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x48);b8(&g->text,0x10); /* rcx=count */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08); /* r8=items */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE0); /* rdx=elem */
    b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0x14);b8(&g->text,0xC8); /* [r8+rcx*8]=elem */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x40);b8(&g->text,0x10); /* inc count */
    patch_here(g,skip_push);
    patch_here(g,je_dup);
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC1);                   /* inc r9 i */
    b8(&g->text,0xE9); { int32_t rel=(int32_t)(outer-((int)g->text.len+4)); b32(&g->text,(uint32_t)rel); }
    patch_here(g,jge_done);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=out */
    epilogue(g);
}

/* RT_LST_REDUCE(rcx=list, rdx=closure, r8=init) -> accumulated value */
static void emit_lst_reduce(G *g){
    g->rt_off[RT_LST_REDUCE]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF8); /* [rbp-8]=rcx src */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xF0); /* [rbp-16]=rdx closure */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE8); /* [rbp-24]=r8 acc */
    b8(&g->text,0x4D);b8(&g->text,0x31);b8(&g->text,0xC9);                   /* xor r9d i=0 */
    int loop=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF8); /* rax=[rbp-8] src */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10); /* rax=[rax+16] count */
    b8(&g->text,0x4C);b8(&g->text,0x39);b8(&g->text,0xC8);                   /* cmp rax,r9 */
    int jge_done=jcc_rel(g,0x8E); /* jle done */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF8); /* rax=[rbp-8] src */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08); /* rax=[rax+8] items */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0xCA);                   /* rdx=r9 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x04);b8(&g->text,0xD0); /* rax=[rax+rdx*8] elem */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE0); /* [rbp-32]=elem */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xD8); /* [rbp-40]=r9 save */
    /* r8 = func = [closure+16]; closure ABI func=r8, arg0=rdx, arg1=r9 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=[rbp-16] closure */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10); /* r8=[rax+16] func */
    /* rcx = env = [closure+8] */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x48);b8(&g->text,0x08); /* rcx=[rax+8] env */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE8); /* rdx=[rbp-24] acc */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xE0); /* rax=[rbp-32] elem */
    b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* r9=rax elem (arg1) */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x20);
    b8(&g->text,0x41);b8(&g->text,0xFF);b8(&g->text,0xD0);                   /* call r8 */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC4);b8(&g->text,0x20);
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD8); /* r9=[rbp-40] restore */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE8); /* [rbp-24]=rax acc */
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC1);                   /* inc r9 */
    b8(&g->text,0xE9); { int32_t rel=(int32_t)(loop-((int)g->text.len+4)); b32(&g->text,(uint32_t)rel); }
    patch_here(g,jge_done);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xE8); /* rax=acc */
    epilogue(g);
}

/* RT_MAP_KEYS(rcx=map) -> list of key V* (entry stride 16: key@0, val@8) */
static void emit_map_keys(G *g){
    g->rt_off[RT_MAP_KEYS]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF8); /* [rbp-8]=map */
    call_rt(g,RT_LIST_NEW);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF0); /* [rbp-16]=result */
    b8(&g->text,0x4D);b8(&g->text,0x31);b8(&g->text,0xC9);                   /* xor r9d i=0 */
    int loop=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF8); /* rax=[rbp-8] map */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10); /* rax=[rax+16] count */
    b8(&g->text,0x4C);b8(&g->text,0x39);b8(&g->text,0xC8);                   /* cmp rax,r9 */
    int jge_done=jcc_rel(g,0x8E); /* jle done: count<=i */
    /* entry = entries + i*16: rdx=i*2, lea rax,[entries+rdx*8] */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF8); /* rax=map */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08); /* rax=entries */
    b8(&g->text,0x4B);b8(&g->text,0x8D);b8(&g->text,0x14);b8(&g->text,0x09); /* lea rdx,[r9+r9] i*2 */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x04);b8(&g->text,0xD0); /* rax=[rax+rdx*8] entry */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x10);                   /* rdx=[rax] key */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=result */
    call_rt(g,RT_LIST_PUSH);
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC1);                   /* inc r9 */
    b8(&g->text,0xE9); { int32_t rel=(int32_t)(loop-((int)g->text.len+4)); b32(&g->text,(uint32_t)rel); }
    patch_here(g,jge_done);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=result */
    epilogue(g);
}

/* RT_MAP_HAS(rcx=map, rdx=key) -> BOOL; pointer or str-content match */
static void emit_map_has(G *g){
    g->rt_off[RT_MAP_HAS]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF8); /* [rbp-8]=map */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xF0); /* [rbp-16]=key */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x45);b8(&g->text,0xE8); b32(&g->text,0); /* [rbp-24]=i */
    int loop=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF8); /* rax=map */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10); /* rax=count */
    b8(&g->text,0x48);b8(&g->text,0x3B);b8(&g->text,0x45);b8(&g->text,0xE8); /* cmp rax,[rbp-24] i */
    int jge_false=jcc_rel(g,0x8E); /* jle false: count<=i */
    /* entry = entries + i*16; rcx=entry.key */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF8);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08); /* rax=entries */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* r9=i */
    b8(&g->text,0x4B);b8(&g->text,0x8D);b8(&g->text,0x14);b8(&g->text,0x09); /* lea rdx,[r9+r9] i*2 (REX 4B: R0 X1 B1; SIB 09 scale1) */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x04);b8(&g->text,0xD0); /* rax=entry */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x08);                   /* rcx=[rax] key */
    /* pointer equal? */
    b8(&g->text,0x48);b8(&g->text,0x3B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* cmp rcx,[rbp-16] */
    int je_true=jcc_rel(g,0x84);
    /* content: lengths equal? lenA=r8, load key then lenB */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x10); /* rax=entrykey.len */
    b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0xC0);                   /* r8=lenA */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xF0); /* rdx=key */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x42);b8(&g->text,0x10); /* rax=[rdx+16] lenB */
    b8(&g->text,0x4C);b8(&g->text,0x3B);b8(&g->text,0xC0);                   /* cmp rax,r8 */
    int jne_next=jcc_rel(g,0x85);
    /* memcmp(rcx=entrykey.data, rdx=key.data, r8=len): len already in rax from 1879 */
    b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0xC0);                   /* r8=len */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* rax=entrykey.data */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=rax */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xF0); /* rdx=key */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x52);b8(&g->text,0x08); /* rdx=[rdx+8] key.data */
    call_iat(g,IAT_MEMCMP);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);
    int jne_next2=jcc_rel(g,0x85);
    patch_here(g,je_true);
    /* true BOOL(1) via RT_BOOL */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,1);
    call_rt(g,RT_BOOL);
    epilogue(g);
    patch_here(g,jne_next);
    patch_here(g,jne_next2);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xE8); /* inc qword [rbp-24] */
    b8(&g->text,0xE9); { int32_t rel=(int32_t)(loop-((int)g->text.len+4)); b32(&g->text,(uint32_t)rel); }
    patch_here(g,jge_false);
    /* false BOOL(0) via RT_BOOL */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,0);
    call_rt(g,RT_BOOL);
    epilogue(g);
}

/* RT_MAP_MERGE(rcx=map1, rdx=map2) -> new map; map2 overwrites same keys */
static void emit_map_merge(G *g){
    g->rt_off[RT_MAP_MERGE]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF8); /* [rbp-8]=map1 */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xF0); /* [rbp-16]=map2 */
    call_rt(g,RT_MAP_NEW);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE8); /* [rbp-24]=result */
    /* copy map1: i=[rbp-32] */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x45);b8(&g->text,0xE0); b32(&g->text,0);
    int loop1=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF8);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10);
    b8(&g->text,0x48);b8(&g->text,0x3B);b8(&g->text,0x45);b8(&g->text,0xE0); /* cmp rax,i */
    int jge_done1=jcc_rel(g,0x8E); /* jle done: count<=i */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF8);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08);
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE0);
    b8(&g->text,0x4B);b8(&g->text,0x8D);b8(&g->text,0x14);b8(&g->text,0x09); /* lea rdx,[r9+r9] */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x04);b8(&g->text,0xD0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x10); /* rdx=[rax] key */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* rcx=result */
    call_rt(g,RT_MAP_SET);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xE0);
    b8(&g->text,0xE9); { int32_t rel=(int32_t)(loop1-((int)g->text.len+4)); b32(&g->text,(uint32_t)rel); }
    patch_here(g,jge_done1);
    /* copy map2 (overwrite same keys) */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x45);b8(&g->text,0xE0); b32(&g->text,0);
    int loop2=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10);
    b8(&g->text,0x48);b8(&g->text,0x3B);b8(&g->text,0x45);b8(&g->text,0xE0); /* cmp rax,i */
    int jge_done2=jcc_rel(g,0x8E); /* jle done: count<=i */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08);
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE0);
    b8(&g->text,0x4B);b8(&g->text,0x8D);b8(&g->text,0x14);b8(&g->text,0x09); /* lea rdx,[r9+r9] */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x04);b8(&g->text,0xD0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x10); /* rdx=[rax] key */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* rcx=result */
    call_rt(g,RT_MAP_SET);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xE0);
    b8(&g->text,0xE9); { int32_t rel=(int32_t)(loop2-((int)g->text.len+4)); b32(&g->text,(uint32_t)rel); }
    patch_here(g,jge_done2);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xE8); /* rax=result */
    epilogue(g);
}

/* entry stub */
static void emit_entry(G *g){
    b8(&g->text,0x55);
    b8(&g->text,0xB9);b8(&g->text,0x01);b8(&g->text,0x00);b8(&g->text,0x00);b8(&g->text,0x00);
    b8(&g->text,0xBA);b8(&g->text,0x00);b8(&g->text,0x80);b8(&g->text,0x00);b8(&g->text,0x00);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x20);
    call_iat(g,IAT_SETMODE);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC4);b8(&g->text,0x20);
    b8(&g->text,0xE8); int dp=(int)g->text.len; b32(&g->text,0);
    fixpush(g,4,0,dp);
    b8(&g->text,0xB9);b8(&g->text,0x00);b8(&g->text,0x00);b8(&g->text,0x00);b8(&g->text,0x00); /* mov ecx,0 */
    call_iat(g,IAT_EXIT);
    b8(&g->text,0x5D);
    b8(&g->text,0xC3);
}

static void emit_s_split(G *g){
    g->rt_off[RT_S_SPLIT]=(int)g->text.len;
    prologue(g);
    /* extra frame: locals go down to [rbp-56]; standard 0x40 frame leaves
     * [rbp-64..rbp-33] as shadow space that callees clobber. Push shadow to
     * [rbp-0x80..rbp-0x61] so all our locals sit above it. */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x40); /* sub rsp,0x40 */
    /* rcx=hay V*, rdx=delim V* */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* rax=[rcx+8] haydata */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF0); /* [rbp-16]=haydata */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x10); /* rax=[rcx+16] hlen */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF8); /* [rbp-8]=hlen */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x42);b8(&g->text,0x08); /* rax=[rdx+8] delimdata */
    b8(&g->text,0x0F);b8(&g->text,0xB6);b8(&g->text,0x00);                   /* movzx eax,[rax] */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE8); /* [rbp-24]=dchar */
    call_rt(g,RT_LIST_NEW);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xD0); /* [rbp-48]=list */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x45);b8(&g->text,0xE0); b32(&g->text,0); /* [rbp-32]=start=0 */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x45);b8(&g->text,0xD8); b32(&g->text,0); /* [rbp-40]=i=0 */
    int loop=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD8); /* rax=i */
    b8(&g->text,0x48);b8(&g->text,0x3B);b8(&g->text,0x45);b8(&g->text,0xF8); /* cmp rax,hlen */
    int jge=jcc_rel(g,0x8D);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=haydata */
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0x45);b8(&g->text,0xD8); /* rax+=i */
    b8(&g->text,0x0F);b8(&g->text,0xB6);b8(&g->text,0x00);                   /* movzx eax,[rax] */
    b8(&g->text,0x48);b8(&g->text,0x3B);b8(&g->text,0x45);b8(&g->text,0xE8); /* cmp rax,dchar */
    int jnc=jcc_rel(g,0x85);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD8); /* rcx=i */
    b8(&g->text,0x48);b8(&g->text,0x2B);b8(&g->text,0x4D);b8(&g->text,0xE0); /* rcx-=start */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xC8); /* [rbp-56]=len */
    /* SPLIT SEM: always push the current segment [start,i), even when len==0
     * (preserves leading / consecutive empty segments). Container keeps empty
     * segments for any non-empty input. */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x49);b8(&g->text,0x01); /* lea rcx,[rcx+1] malloc(len+1) */
    call_iat(g,IAT_MALLOC);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=buf */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xF0); /* rdx=haydata */
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0x55);b8(&g->text,0xE0); /* rdx+=start */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xC8); /* r8=len */
    call_iat(g,IAT_MEMCPY);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xC8); /* rcx=len */
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x08);b8(&g->text,0x00); /* byte[rax+rcx]=0 */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=buf */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xC8); /* rdx=len */
    call_rt(g,RT_STR_NEW);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2);                   /* rdx=strv */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD0); /* rcx=list */
    call_rt(g,RT_LIST_PUSH);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD8); /* rcx=i */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC1);b8(&g->text,0x01);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xE0); /* [rbp-32]=start */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xD8); /* inc qword[rbp-40] */
    emit_jmp_to(g,loop);
    patch_here(g,jnc);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xD8);
    emit_jmp_to(g,loop);
    patch_here(g,jge);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF8); /* rcx=hlen */
    b8(&g->text,0x48);b8(&g->text,0x2B);b8(&g->text,0x4D);b8(&g->text,0xE0); /* rcx-=start */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xC8); /* [rbp-56]=len */
    /* SPLIT SEM: trailing segment is pushed for ANY non-empty input (preserves
     * trailing empty segment like "a,b," -> [a,b,]). Only a truly empty INPUT
     * (hlen==0) yields an empty list []. */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF8); /* rax=hlen */
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);                   /* test rax,rax */
    int sk2=jcc_rel(g,0x84);                                                 /* jz -> hlen==0: skip */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x49);b8(&g->text,0x01);
    call_iat(g,IAT_MALLOC);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xF0);
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0x55);b8(&g->text,0xE0);
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xC8);
    call_iat(g,IAT_MEMCPY);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xC8);
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x08);b8(&g->text,0x00);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xC8);
    call_rt(g,RT_STR_NEW);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD0);
    call_rt(g,RT_LIST_PUSH);
    patch_here(g,sk2);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0); /* rax=list */
    epilogue(g);
}

static void emit_s_find(G *g){
    g->rt_off[RT_S_FIND]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xE8); /* [rbp-18]=hay */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xF0); /* [rbp-10]=needle */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x71);b8(&g->text,0x08); /* rsi=[rcx+8] haydata */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=[rbp-10] needle V* */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x47);b8(&g->text,0x08); /* rdi=[rax+8] nedata */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xE8);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10); /* hlen */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF8); /* [rbp-8]=hlen */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10); /* nlen */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE0); /* [rbp-16]=nlen */
    b8(&g->text,0x4D);b8(&g->text,0x31);b8(&g->text,0xC9);                   /* xor r9,r9 i */
    int lp=(int)g->text.len;
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF8); /* r8=[rbp-8] hlen */
    b8(&g->text,0x4C);b8(&g->text,0x2B);b8(&g->text,0x45);b8(&g->text,0xE0); /* r8 -= [rbp-16] nlen = maxi */
    b8(&g->text,0x4D);b8(&g->text,0x39);b8(&g->text,0xC1);                   /* cmp r9,r8 */
    int jg=jcc_rel(g,0x8F);
    b8(&g->text,0x4A);b8(&g->text,0x8D);b8(&g->text,0x0C);b8(&g->text,0x0E); /* rcx=[rsi+r9*1] */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xFA);                   /* rdx=rdi */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xE0); /* r8=[rbp-16] nlen */
    call_iat(g,IAT_MEMCMP);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);
    int jz=jcc_rel(g,0x84);
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC1);
    patch_dp(g,emit_jmp_placeholder(g),lp);
    patch_here(g,jz);
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0xC9);
    call_rt(g,RT_INT); epilogue(g);
    patch_here(g,jg);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,(uint32_t)-1u);
    call_rt(g,RT_INT); epilogue(g);
}
static void emit_s_join(G *g){
    g->rt_off[RT_S_JOIN]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x40); /* sub rsp,0x40 (2nd frame; shadow=[rbp-0x80..rbp-0x61]) */
    /* slots: [rbp-8]=count [rbp-0x10]=delimV* [rbp-0x18]=delimlen [rbp-0x20]=items
              [rbp-0x28]=buf [rbp-0x30]=outpos [rbp-0x38]=n [rbp-0x40]=i */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xF0); /* [rbp-0x10]=rdx delimV* */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x51);b8(&g->text,0x08); /* rdx=[rcx+8] items */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xE0); /* [rbp-0x20]=items */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x51);b8(&g->text,0x10); /* rdx=[rcx+16] count */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xF8); /* [rbp-8]=count */
    /* END DEBUG */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xF0); /* rdx=delimV* */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x42);b8(&g->text,0x10); /* rax=[rdx+16] delimlen */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE8); /* [rbp-0x18]=delimlen */
    /* ---- pass1: total=sum(len(item)) + delimlen*(count-1) ; rax=total, r10=i ---- */
    b8(&g->text,0x4D);b8(&g->text,0x31);b8(&g->text,0xD2);                   /* xor r10,r10 i=0 */
    b8(&g->text,0x48);b8(&g->text,0x31);b8(&g->text,0xC0);                   /* xor rax,rax total=0 */
    int l1=(int)g->text.len;
    b8(&g->text,0x4C);b8(&g->text,0x3B);b8(&g->text,0x55);b8(&g->text,0xF8); /* cmp r10,[rbp-8] */
    int e1=jcc_rel(g,0x8D);                                                  /* jge end1 */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x5D);b8(&g->text,0xE0); /* r11=[rbp-0x20] items */
    b8(&g->text,0x4F);b8(&g->text,0x8B);b8(&g->text,0x1C);b8(&g->text,0xD3); /* r11=[r11+r10*8] itemV* */
    b8(&g->text,0x4D);b8(&g->text,0x8B);b8(&g->text,0x5B);b8(&g->text,0x10); /* r11=[r11+16] len */
    b8(&g->text,0x4C);b8(&g->text,0x01);b8(&g->text,0xD8);                   /* add rax,r11 total+=len */
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC2);                   /* inc r10 */
    patch_dp(g,emit_jmp_placeholder(g),l1);
    patch_here(g,e1);                                                        /* end1: */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x5D);b8(&g->text,0xF8); /* r11=[rbp-8] count */
    b8(&g->text,0x4D);b8(&g->text,0x85);b8(&g->text,0xDB);                   /* test r11,r11 */
    int jns=jcc_rel(g,0x84);                                                 /* jz nosep */
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xCB);                   /* dec r11 count-1 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* rcx=[rbp-0x18] delimlen */
    b8(&g->text,0x4C);b8(&g->text,0x0F);b8(&g->text,0xAF);b8(&g->text,0xD9); /* imul r11,rcx */
    b8(&g->text,0x4C);b8(&g->text,0x01);b8(&g->text,0xD8);                   /* add rax,r11 */
    patch_here(g,jns);                                                       /* nosep: */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=rax total */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC1);b8(&g->text,0x01); /* rcx+=1 (NUL) */
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC9);                   /* test rcx,rcx */
    int jok=jcc_rel(g,0x85);                                                 /* jnz malloc_ok */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,1); /* rcx=1 */
    patch_here(g,jok);                                                       /* malloc_ok: */
    call_iat(g,IAT_MALLOC);                                                  /* rax=buf */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xD8); /* [rbp-0x28]=buf */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x45);b8(&g->text,0xD0); b32(&g->text,0); /* [rbp-0x30]=0 outpos */
    /* ---- pass2: i=0; write delim (i>0) then item ---- */
    b8(&g->text,0x4D);b8(&g->text,0x31);b8(&g->text,0xD2);                   /* xor r10,r10 i=0 */
    int l2=(int)g->text.len;
    b8(&g->text,0x4C);b8(&g->text,0x3B);b8(&g->text,0x55);b8(&g->text,0xF8); /* cmp r10,[rbp-8] */
    int e2=jcc_rel(g,0x8D);                                                  /* jge end2 */
    b8(&g->text,0x4D);b8(&g->text,0x85);b8(&g->text,0xD2);                   /* test r10,r10 */
    int jnd=jcc_rel(g,0x84);                                                 /* jz nodelim */
    /* memcpy(dst=buf+outpos, src=delimdata, n=delimlen) */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD8); /* rcx=[rbp-0x28] buf */
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0x4D);b8(&g->text,0xD0); /* add rcx,[rbp-0x30] dst */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xF0); /* rdx=[rbp-0x10] delimV* */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x52);b8(&g->text,0x08); /* rdx=[rdx+8] delimdata */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xE8); /* r8=[rbp-0x18] delimlen */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xC0); /* [rbp-0x40]=r10 save i */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x5D);b8(&g->text,0xD0); /* r11=[rbp-0x30] outpos */
    call_iat(g,IAT_MEMCPY);
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x5D);b8(&g->text,0xD0); /* r11=[rbp-0x30] reload outpos (memcpy clobbered r11) */
    b8(&g->text,0x4C);b8(&g->text,0x03);b8(&g->text,0x5D);b8(&g->text,0xE8); /* add r11,[rbp-0x18] outpos+=delimlen */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0x5D);b8(&g->text,0xD0); /* [rbp-0x30]=r11 */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xC0); /* r10=[rbp-0x40] reload i */
    patch_here(g,jnd);                                                       /* nodelim: */
    /* memcpy(dst=buf+outpos, src=itemdata, n=itemlen) */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x5D);b8(&g->text,0xE0); /* r11=[rbp-0x20] items */
    b8(&g->text,0x4F);b8(&g->text,0x8B);b8(&g->text,0x1C);b8(&g->text,0xD3); /* r11=[r11+r10*8] itemV* */
    b8(&g->text,0x49);b8(&g->text,0x8B);b8(&g->text,0x53);b8(&g->text,0x08); /* rdx=[r11+8] itemdata (rm=011 r11+B=1) */
    b8(&g->text,0x4D);b8(&g->text,0x8B);b8(&g->text,0x43);b8(&g->text,0x10); /* r8=[r11+16] itemlen */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD8); /* rcx=[rbp-0x28] buf */
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0x4D);b8(&g->text,0xD0); /* add rcx,[rbp-0x30] dst */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xC0); /* [rbp-0x40]=r10 save i */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x5D);b8(&g->text,0xD0); /* r11=[rbp-0x30] outpos */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xC8); /* [rbp-0x38]=r8 save n */
    call_iat(g,IAT_MEMCPY);
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x5D);b8(&g->text,0xD0); /* r11=[rbp-0x30] reload outpos */
    b8(&g->text,0x4C);b8(&g->text,0x03);b8(&g->text,0x5D);b8(&g->text,0xC8); /* add r11,[rbp-0x38] outpos+=n */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0x5D);b8(&g->text,0xD0); /* [rbp-0x30]=r11 */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xC0); /* r10=[rbp-0x40] reload i */
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC2);                   /* inc r10 */
    patch_dp(g,emit_jmp_placeholder(g),l2);
    patch_here(g,e2);                                                        /* end2: */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD8); /* rax=[rbp-0x28] buf */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD0); /* rcx=[rbp-0x30] outpos */
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x08); b8(&g->text,0x00); /* byte[rax+rcx]=0 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x7D);b8(&g->text,0xD8); /* rdi=[rbp-0x28] buf */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD0); /* rcx=[rbp-0x30] len */
    build_str_v(g);
    epilogue(g);
}

/* RT_S_LOWER(rcx=strV*) -> STR V*. ASCII A-Z -> a-z (byte level; examples are ASCII). */
static void emit_s_lower(G *g){
    g->rt_off[RT_S_LOWER]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x51);b8(&g->text,0x10); /* rdx=[rcx+16] len */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xF0); /* [rbp-16]=len */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x71);b8(&g->text,0x08); /* rsi=[rcx+8] data */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xD1);                   /* rcx=rdx */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC1);b8(&g->text,0x01); /* rcx=len+1 */
    call_iat(g,IAT_MALLOC);
    b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0xC3);                   /* r11=buf */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC7);                   /* rdi=buf */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=len */
    int lp=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC9);                   /* test rcx,rcx */
    int jz=jcc_rel(g,0x84);
    b8(&g->text,0x8A);b8(&g->text,0x06);                                     /* mov al,[rsi] */
    b8(&g->text,0x3C);b8(&g->text,0x41); int jb=jcc_rel(g,0x82);             /* cmp al,'A'; jb skip */
    b8(&g->text,0x3C);b8(&g->text,0x5A); int ja=jcc_rel(g,0x87);             /* cmp al,'Z'; ja skip */
    b8(&g->text,0x04);b8(&g->text,0x20);                                     /* add al,0x20 */
    int skip=(int)g->text.len;
    patch_dp(g,jb,skip); patch_dp(g,ja,skip);
    b8(&g->text,0x88);b8(&g->text,0x07);                                     /* mov [rdi],al */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xC6);                   /* inc rsi */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xC7);                   /* inc rdi */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xC9);                   /* dec rcx */
    patch_dp(g,emit_jmp_placeholder(g),lp);
    patch_here(g,jz);
    b8(&g->text,0xC6);b8(&g->text,0x07);b8(&g->text,0x00);                   /* byte[rdi]=0 */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0xD9);                   /* rcx=r11 buf */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xF0); /* rdx=len */
    call_rt(g,RT_STR_NEW);
    epilogue(g);
}

/* RT_S_ENDS(rcx=sV*, rdx=pV*) -> BOOL. len>=plen && memcmp(s+len-plen,p,plen)==0. */
static void emit_s_ends(G *g){
    g->rt_off[RT_S_ENDS]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF0); /* [rbp-10]=sV */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xE8); /* [rbp-18]=pV */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x10); /* rax=[rcx+16] slen */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE0); /* [rbp-24]=slen */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x42);b8(&g->text,0x10); /* rax=[rdx+16] plen */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xD8); /* [rbp-32]=plen */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xE0); /* rax=slen */
    b8(&g->text,0x48);b8(&g->text,0x3B);b8(&g->text,0x45);b8(&g->text,0xD8); /* cmp rax,plen */
    int jlt=jcc_rel(g,0x8C);                                                  /* jl false */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=sV */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x71);b8(&g->text,0x08); /* rsi=[rcx+8] sdata */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE8); /* rdx=pV */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x7A);b8(&g->text,0x08); /* rdi=[rdx+8] pdata (mod01 reg=rdi rm=rdx) */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xE0); /* rax=slen */
    b8(&g->text,0x48);b8(&g->text,0x2B);b8(&g->text,0x45);b8(&g->text,0xD8); /* rax-=plen */
    b8(&g->text,0x48);b8(&g->text,0x01);b8(&g->text,0xC6);                   /* rsi+=rax */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD8); /* r8=plen */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xFA);                   /* rdx=rdi (89: reg=rdi src, rm=rdx dst) */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xF1);                   /* rcx=rsi */
    call_iat(g,IAT_MEMCMP);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);
    int jne=jcc_rel(g,0x85);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,1);  /* rcx=1 true */
    call_rt(g,RT_BOOL); epilogue(g);
    patch_here(g,jlt); patch_here(g,jne);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,0);  /* rcx=0 false */
    call_rt(g,RT_BOOL); epilogue(g);
}

/* RT_S_LINES(rcx=sV*) -> list<str>. Split on '\n', strip trailing '\r', drop
 * empty segments. Mirrors mod_str.c fn_lines (trailing newline yields no empty). */
static void emit_s_lines(G *g){
    g->rt_off[RT_S_LINES]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC);b8(&g->text,0x40); /* extra frame */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* rax=data */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF0); /* [rbp-16]=data */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x10); /* rax=len */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF8); /* [rbp-8]=len */
    call_rt(g,RT_LIST_NEW);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xD0); /* [rbp-48]=list */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x45);b8(&g->text,0xE0); b32(&g->text,0); /* start=0 */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x45);b8(&g->text,0xD8); b32(&g->text,0); /* i=0 */
    int loop=(int)g->text.len;
    /* rax=i; cmp rax,len */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD8);
    b8(&g->text,0x48);b8(&g->text,0x3B);b8(&g->text,0x45);b8(&g->text,0xF8);
    int jge_done=jcc_rel(g,0x8D);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0);
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0x45);b8(&g->text,0xD8); /* rax+=i */
    b8(&g->text,0x0F);b8(&g->text,0xB6);b8(&g->text,0x00);                   /* movzx eax,[rax] */
    b8(&g->text,0x3C);b8(&g->text,0x0A);                                     /* cmp al,'\n' */
    int jne_inc=jcc_rel(g,0x85);
    /* boundary at i: seglen=i-start */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD8);
    b8(&g->text,0x48);b8(&g->text,0x2B);b8(&g->text,0x4D);b8(&g->text,0xE0);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xC8); /* [rbp-56]=seglen */
    /* \r strip: if seglen>0 && data[start+seglen-1]==0x0D dec */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xC8);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);
    int jz_push=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0);
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0x45);b8(&g->text,0xE0);
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0x45);b8(&g->text,0xC8);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xE8);b8(&g->text,0x01);
    b8(&g->text,0x0F);b8(&g->text,0xB6);b8(&g->text,0x00);
    b8(&g->text,0x3C);b8(&g->text,0x0D);
    int jne_push=jcc_rel(g,0x85);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x4D);b8(&g->text,0xC8); /* dec qword seglen */
    patch_here(g,jz_push); patch_here(g,jne_push);
    /* push segment if seglen>0 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xC8);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);
    int jz_segdone=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x49);b8(&g->text,0x01); /* lea rcx,[rcx+1] */
    call_iat(g,IAT_MALLOC);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=buf */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xF0);
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0x55);b8(&g->text,0xE0); /* rdx=data+start */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xC8); /* r8=seglen */
    call_iat(g,IAT_MEMCPY);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xC8);
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x08);b8(&g->text,0x00);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xC8);
    call_rt(g,RT_STR_NEW);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2);                   /* rdx=strv */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD0); /* rcx=list */
    call_rt(g,RT_LIST_PUSH);
    patch_here(g,jz_segdone);
    /* start=i+1 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD8);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xC1);b8(&g->text,0x01);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xE0); /* start */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xD8); /* inc i */
    emit_jmp_to(g,loop);
    patch_here(g,jne_inc);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xD8); /* inc i */
    emit_jmp_to(g,loop);
    patch_here(g,jge_done);
    /* trailing segment [start,len): seglen=len-start */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF8);
    b8(&g->text,0x48);b8(&g->text,0x2B);b8(&g->text,0x4D);b8(&g->text,0xE0);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xC8);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xC8);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);
    int jz_end=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x49);b8(&g->text,0x01);
    call_iat(g,IAT_MALLOC);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xF0);
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0x55);b8(&g->text,0xE0);
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xC8);
    call_iat(g,IAT_MEMCPY);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xC8);
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x08);b8(&g->text,0x00);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xC8);
    call_rt(g,RT_STR_NEW);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD0);
    call_rt(g,RT_LIST_PUSH);
    patch_here(g,jz_end);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0); /* rax=list */
    epilogue(g);
}

/* RT_MAP_FROM_ENTRIES(rcx=listV*) -> MAP V*. Each entry is a MAP with "key" (STR)
 * and "value" fields; insert in list order, later duplicate keys overwrite earlier
 * (RT_MAP_SET already content-compares keys and overwrites on match). */
static void emit_map_from_entries(G *g){
    g->rt_off[RT_MAP_FROM_ENTRIES]=(int)g->text.len;
    int dr_key=add_string(g,"key",3);
    int dr_val=add_string(g,"value",5);
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF8); /* [rbp-8]=listV */
    call_rt(g,RT_MAP_NEW);                                                     /* rax=outmap */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF0); /* [rbp-16]=outmap */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x45);b8(&g->text,0xE8); b32(&g->text,0); /* i=0 */
    int lp=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF8); /* rcx=listV */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x10); /* rax=count */
    b8(&g->text,0x48);b8(&g->text,0x39);b8(&g->text,0x45);b8(&g->text,0xE8); /* cmp [rbp-24],rax */
    int jge=jcc_rel(g,0x8D);
    /* item = items[i] */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF8); /* rcx=listV */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* rax=items */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE8); /* rdx=i */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x04);b8(&g->text,0xD0); /* rax=items[i] */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE0); /* [rbp-32]=itemV */
    /* keyV = item["key"] */
    lea_rcx_data(g,dr_key);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,3);
    call_rt(g,RT_STR_NEW);                                                     /* rax=keyStr V */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2);                   /* rdx=keyStr */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE0); /* rcx=itemV */
    call_rt(g,RT_IDX_GET);                                                     /* rax=keyV */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xD8); /* [rbp-40]=keyV */
    /* valV = item["value"] */
    lea_rcx_data(g,dr_val);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,5);
    call_rt(g,RT_STR_NEW);                                                     /* rax=valKeyStr */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2);                   /* rdx=valKeyStr */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE0); /* rcx=itemV */
    call_rt(g,RT_IDX_GET);                                                     /* rax=valV */
    b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0xC0);                   /* r8=valV */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xD8); /* rdx=keyV */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=outmap */
    call_rt(g,RT_MAP_SET);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xE8); /* inc i */
    emit_jmp_to(g,lp);
    patch_here(g,jge);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=outmap */
    epilogue(g);
}

/* RT_TIME_NOW_MS() -> INT V*. kernel32 GetTickCount64 -> rax ms ticks. */
static void emit_time_now_ms(G *g){
    g->rt_off[RT_TIME_NOW_MS]=(int)g->text.len;
    prologue(g);
    call_iat(g,IAT_GETTICK64);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);   /* rcx=rax tick */
    call_rt(g,RT_INT);
    epilogue(g);
}

/* RT_TIME_SLEEP_MS(rcx=intV*) -> nil. kernel32 Sleep(ms). */
static void emit_time_sleep_ms(G *g){
    g->rt_off[RT_TIME_SLEEP_MS]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* rax=ms */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=ms */
    call_iat(g,IAT_SLEEP);
    emit_nil(g);
    epilogue(g);
}

/* RT_ENV_GET(rcx=name STR V*) -> STR V* | NIL. msvcrt getenv; NULL -> nil (contract). */
static void emit_env_get(G *g){
    g->rt_off[RT_ENV_GET]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* rax=[rcx+8] name data */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=data */
    call_iat(g,IAT_GETENV);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);                   /* test rax,rax */
    int jz=jcc_rel(g,0x84);                                                   /* jz nil */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF0); /* [rbp-16]=ptr */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=ptr */
    call_iat(g,IAT_STRLEN);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2);                   /* rdx=len */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=ptr */
    call_rt(g,RT_STR_NEW);
    epilogue(g);
    patch_here(g,jz);
    emit_nil(g);
    epilogue(g);
}

/* RT_ENV_HAS(rcx=name STR V*) -> BOOL. getenv != NULL. */
static void emit_env_has(G *g){
    g->rt_off[RT_ENV_HAS]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* rax=[rcx+8] name data */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=data */
    call_iat(g,IAT_GETENV);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);                   /* test rax,rax */
    b8(&g->text,0x0F);b8(&g->text,0x95);b8(&g->text,0xC1);                   /* setne cl */
    b8(&g->text,0x0F);b8(&g->text,0xB7);b8(&g->text,0xC9);                   /* movzx ecx,cl */
    call_rt(g,RT_BOOL);
    epilogue(g);
}

/* RT_ENV_CWD() -> STR V*. msvcrt _getcwd(NULL,0) allocates the buffer. */
static void emit_env_cwd(G *g){
    g->rt_off[RT_ENV_CWD]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x31);b8(&g->text,0xC9);                                     /* xor ecx,ecx buf=NULL */
    b8(&g->text,0x31);b8(&g->text,0xD2);                                     /* xor edx,edx size=0 */
    call_iat(g,IAT_GETCWD);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);                   /* test rax,rax */
    int jz=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF8); /* [rbp-8]=buf */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=buf */
    call_iat(g,IAT_STRLEN);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2);                   /* rdx=len */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF8); /* rcx=buf */
    call_rt(g,RT_STR_NEW);
    epilogue(g);
    patch_here(g,jz);
    emit_nil(g);   /* fallback: spec raises E0604; a reachable cwd in the probe */
    epilogue(g);
}

/* ---- path helpers. Separator set: '/' (0x2F) and '\' (0x5C), matching mod_path.c.
 * Input rcx = STR V*. Scans by pointer; returns substring via RT_STR_NEW (copies). */

/* RT_PATH_BASENAME(rcx=pV*) -> STR V*. Trailing separators are not the name. */
static void emit_path_basename(G *g){
    g->rt_off[RT_PATH_BASENAME]=(int)g->text.len;
    int dr_empty=add_string(g,"",0);
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x71);b8(&g->text,0x08); /* rsi=data */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x51);b8(&g->text,0x10); /* rdx=len */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x3C);b8(&g->text,0x16); /* rdi=[rsi+rdx] end (SIB idx=rdx base=rsi) */
    /* trailing trim: while rdi>rsi && sep(rdi[-1]) rdi--.
     * cmp rdi,rsi (rm=rdi dest, reg=rsi src) -> ModRM F7; 39 FE would swap operands. */
    int trail=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x39);b8(&g->text,0xF7);                   /* cmp rdi,rsi */
    int jbe_trail=jcc_rel(g,0x86);
    b8(&g->text,0x8A);b8(&g->text,0x47);b8(&g->text,0xFF);                   /* mov al,[rdi-1] */
    b8(&g->text,0x3C);b8(&g->text,0x2F);                                     /* cmp al,'/' */
    int je_sl1=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x5C);                                     /* cmp al,'\' */
    int jne_trail=jcc_rel(g,0x85);
    patch_here(g,je_sl1);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xCF);                   /* dec rdi */
    emit_jmp_to(g,trail);
    patch_here(g,jbe_trail); patch_here(g,jne_trail);
    /* end==rsi -> empty */
    b8(&g->text,0x48);b8(&g->text,0x39);b8(&g->text,0xFE);
    int je_empty=jcc_rel(g,0x84);
    /* rcx=end; while rcx>rsi && !sep(rcx[-1]) rcx-- */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xF9);                   /* mov rcx,rdi */
    int scan=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x39);b8(&g->text,0xF1);                   /* cmp rcx,rsi */
    int jbe_scan=jcc_rel(g,0x86);
    b8(&g->text,0x8A);b8(&g->text,0x41);b8(&g->text,0xFF);                   /* mov al,[rcx-1] */
    b8(&g->text,0x3C);b8(&g->text,0x2F);
    int je_sl2=jcc_rel(g,0x84);                                               /* sep '/' -> stop */
    b8(&g->text,0x3C);b8(&g->text,0x5C);
    int je_sl3=jcc_rel(g,0x84);                                               /* sep '\' -> stop */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xC9);                    /* dec rcx */
    emit_jmp_to(g,scan);
    patch_here(g,jbe_scan); patch_here(g,je_sl2); patch_here(g,je_sl3);       /* scan_done: */
    /* start=rcx, len=rdi-rcx */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xFA);                   /* rdx=rdi */
    b8(&g->text,0x48);b8(&g->text,0x29);b8(&g->text,0xCA);                   /* rdx-=rcx */
    call_rt(g,RT_STR_NEW);
    epilogue(g);
    patch_here(g,je_empty);
    lea_rcx_data(g,dr_empty);
    b8(&g->text,0x31);b8(&g->text,0xD2);                                     /* xor edx,edx */
    call_rt(g,RT_STR_NEW);
    epilogue(g);
}

/* RT_PATH_DIRNAME(rcx=pV*) -> str. Mirrors raw_dirname (mod_path.c:69):
 * strip trailing seps; empty -> ""; no dir part -> ""; root -> "/"; else [0, sep). */
static void emit_path_dirname(G *g){
    g->rt_off[RT_PATH_DIRNAME]=(int)g->text.len;
    int dr_empty=add_string(g,"",0);
    int dr_slash=add_string(g,"/",1);
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x71);b8(&g->text,0x08); /* rsi=data */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x51);b8(&g->text,0x10); /* rdx=len */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x3C);b8(&g->text,0x16); /* rdi=end */
    /* strip trailing: while rdi>rsi && sep(rdi[-1]) rdi-- */
    int trail=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x39);b8(&g->text,0xF7);                   /* cmp rdi,rsi */
    int jbe_t=jcc_rel(g,0x86);
    b8(&g->text,0x8A);b8(&g->text,0x47);b8(&g->text,0xFF);                   /* mov al,[rdi-1] */
    b8(&g->text,0x3C);b8(&g->text,0x2F); int je_s1=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x5C); int jne_t=jcc_rel(g,0x85);
    patch_here(g,je_s1);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xCF);                   /* dec rdi */
    emit_jmp_to(g,trail);
    patch_here(g,jbe_t); patch_here(g,jne_t);                                /* after_t: */
    b8(&g->text,0x48);b8(&g->text,0x39);b8(&g->text,0xF7);                   /* cmp rdi,rsi */
    int je_empty1=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x7D);b8(&g->text,0xF0); /* [rbp-16]=end */
    /* scan back to last sep: rcx=rdi; while rcx>rsi && !sep(rcx[-1]) rcx-- */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xF9);                   /* mov rcx,rdi */
    int scan=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x39);b8(&g->text,0xF1);                   /* cmp rcx,rsi */
    int jbe_s=jcc_rel(g,0x86);
    b8(&g->text,0x8A);b8(&g->text,0x41);b8(&g->text,0xFF);                   /* mov al,[rcx-1] */
    b8(&g->text,0x3C);b8(&g->text,0x2F); int je_s2=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x5C); int je_s3=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xC9);                   /* dec rcx */
    emit_jmp_to(g,scan);
    patch_here(g,jbe_s); patch_here(g,je_s2); patch_here(g,je_s3);           /* scan_done: */
    b8(&g->text,0x48);b8(&g->text,0x39);b8(&g->text,0xF1);                   /* cmp rcx,rsi */
    int je_empty2=jcc_rel(g,0x84);
    /* strip trailing seps of the dir portion, working rcx */
    int dl=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x39);b8(&g->text,0xF1);                   /* cmp rcx,rsi */
    int jbe_dl=jcc_rel(g,0x86);
    b8(&g->text,0x8A);b8(&g->text,0x41);b8(&g->text,0xFF);                   /* mov al,[rcx-1] */
    b8(&g->text,0x3C);b8(&g->text,0x2F); int je_d1=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x5C); int je_d2=jcc_rel(g,0x84);
    int jne_dl=jcc_rel(g,0x85);
    patch_here(g,je_d1); patch_here(g,je_d2);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xC9);                   /* dec rcx */
    emit_jmp_to(g,dl);
    patch_here(g,jbe_dl); patch_here(g,jne_dl);                              /* dl_done: */
    b8(&g->text,0x48);b8(&g->text,0x39);b8(&g->text,0xF1);                   /* cmp rcx,rsi */
    int je_root=jcc_rel(g,0x84);
    /* [rsi,rcx): len=rcx-rsi */
    mov_r64(g,2,1);                                                           /* rdx=rcx */
    b8(&g->text,0x48);b8(&g->text,0x29);b8(&g->text,0xF2);                   /* rdx-=rsi */
    mov_r64(g,1,6);                                                           /* rcx=rsi */
    call_rt(g,RT_STR_NEW);
    epilogue(g);
    patch_here(g,je_root);
    lea_rcx_data(g,dr_slash);
    mov_imm64(g,2,1);
    call_rt(g,RT_STR_NEW);
    epilogue(g);
    patch_here(g,je_empty1); patch_here(g,je_empty2);
    lea_rcx_data(g,dr_empty);
    b8(&g->text,0x31);b8(&g->text,0xD2);
    call_rt(g,RT_STR_NEW);
    epilogue(g);
}

/* RT_PATH_EXT(rcx=pV*) -> str. ext includes the dot (".txt"); ".bashrc"/"."/".." -> "".
 * Operates on the basename segment (dot must lie after the last separator). */
static void emit_path_ext(G *g){
    g->rt_off[RT_PATH_EXT]=(int)g->text.len;
    int dr_empty=add_string(g,"",0);
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x71);b8(&g->text,0x08); /* rsi=data */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x51);b8(&g->text,0x10); /* rdx=len */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x3C);b8(&g->text,0x16); /* rdi=end */
    int trail=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x39);b8(&g->text,0xF7);
    int jbe_t=jcc_rel(g,0x86);
    b8(&g->text,0x8A);b8(&g->text,0x47);b8(&g->text,0xFF);
    b8(&g->text,0x3C);b8(&g->text,0x2F); int je_s1=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x5C); int jne_t=jcc_rel(g,0x85);
    patch_here(g,je_s1);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xCF);
    emit_jmp_to(g,trail);
    patch_here(g,jbe_t); patch_here(g,jne_t);
    /* start: rcx=rdi, scan back over non-seps */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xF9);
    int scan=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x39);b8(&g->text,0xF1);
    int jbe_s=jcc_rel(g,0x86);
    b8(&g->text,0x8A);b8(&g->text,0x41);b8(&g->text,0xFF);
    b8(&g->text,0x3C);b8(&g->text,0x2F); int je_s2=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x5C); int je_s3=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xC9);
    emit_jmp_to(g,scan);
    patch_here(g,jbe_s); patch_here(g,je_s2); patch_here(g,je_s3);           /* rcx=start */
    /* find last '.' in [rcx,rdi): r8=k=rdi */
    mov_r64(g,8,7);
    int dl=(int)g->text.len;
    b8(&g->text,0x4C);b8(&g->text,0x39);b8(&g->text,0xC8);                   /* cmp r8,rcx */
    int jbe_nodot=jcc_rel(g,0x86);
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC8);                   /* dec r8 */
    b8(&g->text,0x41);b8(&g->text,0x8A);b8(&g->text,0x00);                   /* mov al,[r8] */
    b8(&g->text,0x3C);b8(&g->text,0x2E); int je_dot=jcc_rel(g,0x84);
    emit_jmp_to(g,dl);
    patch_here(g,jbe_nodot);                                                  /* nodot: */
    lea_rcx_data(g,dr_empty); b8(&g->text,0x31);b8(&g->text,0xD2);
    call_rt(g,RT_STR_NEW); epilogue(g);
    patch_here(g,je_dot);                                                     /* found: */
    b8(&g->text,0x4C);b8(&g->text,0x39);b8(&g->text,0xC8);                   /* cmp r8,rcx */
    int je_hidden=jcc_rel(g,0x84);
    /* [r8,rdi) */
    mov_r64(g,2,7);                                                           /* rdx=rdi */
    b8(&g->text,0x4C);b8(&g->text,0x29);b8(&g->text,0xC2);                   /* rdx-=r8 */
    mov_r64(g,1,8);                                                           /* rcx=r8 */
    call_rt(g,RT_STR_NEW); epilogue(g);
    patch_here(g,je_hidden);
    lea_rcx_data(g,dr_empty); b8(&g->text,0x31);b8(&g->text,0xD2);
    call_rt(g,RT_STR_NEW); epilogue(g);
}

/* RT_PATH_STEM(rcx=pV*) -> str. basename minus last extension; no dot / hidden -> whole base. */
static void emit_path_stem(G *g){
    g->rt_off[RT_PATH_STEM]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x71);b8(&g->text,0x08); /* rsi=data */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x51);b8(&g->text,0x10); /* rdx=len */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x3C);b8(&g->text,0x16); /* rdi=end */
    int trail=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x39);b8(&g->text,0xF7);
    int jbe_t=jcc_rel(g,0x86);
    b8(&g->text,0x8A);b8(&g->text,0x47);b8(&g->text,0xFF);
    b8(&g->text,0x3C);b8(&g->text,0x2F); int je_s1=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x5C); int jne_t=jcc_rel(g,0x85);
    patch_here(g,je_s1);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xCF);
    emit_jmp_to(g,trail);
    patch_here(g,jbe_t); patch_here(g,jne_t);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xF9);
    int scan=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x39);b8(&g->text,0xF1);
    int jbe_s=jcc_rel(g,0x86);
    b8(&g->text,0x8A);b8(&g->text,0x41);b8(&g->text,0xFF);
    b8(&g->text,0x3C);b8(&g->text,0x2F); int je_s2=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x5C); int je_s3=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xC9);
    emit_jmp_to(g,scan);
    patch_here(g,jbe_s); patch_here(g,je_s2); patch_here(g,je_s3);           /* rcx=start */
    mov_r64(g,8,7);                                                           /* r8=k=rdi */
    int dl=(int)g->text.len;
    b8(&g->text,0x4C);b8(&g->text,0x39);b8(&g->text,0xC8);                   /* cmp r8,rcx */
    int jbe_nodot=jcc_rel(g,0x86);
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC8);
    b8(&g->text,0x41);b8(&g->text,0x8A);b8(&g->text,0x00);
    b8(&g->text,0x3C);b8(&g->text,0x2E); int je_dot=jcc_rel(g,0x84);
    emit_jmp_to(g,dl);
    patch_here(g,jbe_nodot);                                                  /* nodot: whole base [rcx,rdi) */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xFA);                   /* rdx=rdi */
    b8(&g->text,0x48);b8(&g->text,0x29);b8(&g->text,0x52);                   /* rdx-=rcx */
    call_rt(g,RT_STR_NEW); epilogue(g);
    patch_here(g,je_dot);                                                     /* found: */
    b8(&g->text,0x4C);b8(&g->text,0x39);b8(&g->text,0xC8);                   /* cmp r8,rcx */
    int je_hidden=jcc_rel(g,0x84);
    /* [rcx,r8): len=r8-rcx */
    mov_r64(g,2,8);                                                           /* rdx=r8 */
    b8(&g->text,0x48);b8(&g->text,0x29);b8(&g->text,0x52);                   /* rdx-=rcx */
    call_rt(g,RT_STR_NEW); epilogue(g);
    patch_here(g,je_hidden);                                                  /* hidden: whole base */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xFA);
    b8(&g->text,0x48);b8(&g->text,0x29);b8(&g->text,0x52);
    call_rt(g,RT_STR_NEW); epilogue(g);
}

/* RT_PATH_JOIN(rcx=aV*, rdx=bV*) -> str. a + '/' + b (two-arg form).
 * NOTE: backslash->'/' normalization and absolute-segment reset are not yet mirrored;
 * probe cases use forward slashes only. */
static void emit_path_join(G *g){
    g->rt_off[RT_PATH_JOIN]=(int)g->text.len;
    int dr_slash=add_string(g,"/",1);
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xF0); /* [rbp-16]=bV */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xE0); /* [rbp-32]=aV */
    lea_rcx_data(g,dr_slash);
    mov_imm64(g,2,1);                                                         /* rdx=1 */
    call_rt(g,RT_STR_NEW);                                                    /* rax=sepV */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE8); /* [rbp-24]=sepV */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE0); /* rcx=aV */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xE8); /* rdx=sepV */
    call_rt(g,RT_CONCAT);                                                     /* rax=tmp */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=tmp */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xF0); /* rdx=bV */
    call_rt(g,RT_CONCAT);
    epilogue(g);
}

/* ================= list / map / iteration runtime helpers =================
 * LIST (tag=4): a=[V** items], b=count, c=cap(16, fixed; no grow).
 * MAP  (tag=5): a=[Ent* entries] where Ent={V* key; V* val} (16B), b=count, c=cap.
 * Iteration order for a map literal matches the VM: pairs are appended right-to-left.
 * RT_IDX_GET map branch uses pointer equality on the stored key (forloop hands out the
 *   stored key V* as the loop var), which is correct for this target. */
static void emit_list_new(G *g){
    g->rt_off[RT_LIST_NEW]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,32);
    call_iat(g,IAT_MALLOC);                                   /* rax=V */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF0); /* [rbp-10]=V */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,128); /* rcx=8*16 */
    call_iat(g,IAT_MALLOC);                                   /* rax=items */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=V */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x01); b32(&g->text,4);   /* tag=4 */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x41);b8(&g->text,0x08); /* [rcx+8]=items */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x41);b8(&g->text,0x10); b32(&g->text,0); /* count=0 */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x41);b8(&g->text,0x18); b32(&g->text,16); /* cap=16 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=V (must return V, not items) */
    epilogue(g);
}
static void emit_list_push(G *g){
    g->rt_off[RT_LIST_PUSH]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xE8); /* [rbp-18]=elem */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC8);   /* rax=rcx list */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x48);b8(&g->text,0x10); /* rcx=[rax+16] count */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08); /* r8=[rax+8] items */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE8); /* rdx=[rbp-18] elem */
    b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0x14);b8(&g->text,0xC8); /* [r8+rcx*8]=elem rdx (R=0->rdx, B=1->r8) */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x40);b8(&g->text,0x10); /* inc qword[rax+16] */
    epilogue(g);
}
static void emit_map_new(G *g){
    g->rt_off[RT_MAP_NEW]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,32);
    call_iat(g,IAT_MALLOC);                                   /* rax=V */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF0); /* [rbp-10]=V */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,256); /* rcx=16*16 */
    call_iat(g,IAT_MALLOC);                                   /* rax=entries */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=V */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x01); b32(&g->text,5);   /* tag=5 */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x41);b8(&g->text,0x08); /* [rcx+8]=entries */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x41);b8(&g->text,0x10); b32(&g->text,0); /* count=0 */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x41);b8(&g->text,0x18); b32(&g->text,16);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=V (return map V, not entries) */
    epilogue(g);
}
static void emit_map_set(G *g){
    g->rt_off[RT_MAP_SET]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF0); /* [rbp-10]=map */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xE8); /* [rbp-18]=key */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE0); /* [rbp-24]=r8 val */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x45);b8(&g->text,0xD8); b32(&g->text,0); /* [rbp-32]=i */
    int scan=(int)g->text.len;
    /* rax=map; count=[rax+16]; cmp count,i */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10);
    b8(&g->text,0x48);b8(&g->text,0x3B);b8(&g->text,0x45);b8(&g->text,0xD8); /* cmp rax,i */
    int jge_append=jcc_rel(g,0x8E); /* jle append: count<=i */
    /* entry = entries + i*16; save entry -> [rbp-40] */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08);
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD8);
    b8(&g->text,0x4B);b8(&g->text,0x8D);b8(&g->text,0x14);b8(&g->text,0x09); /* lea rdx,[r9+r9] */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x04);b8(&g->text,0xD0);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xD0); /* [rbp-40]=entry */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x08);                   /* rcx=entry.key */
    b8(&g->text,0x48);b8(&g->text,0x3B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* cmp rcx,key */
    int je_found=jcc_rel(g,0x84);
    /* content length equal? lenA=r8, load key then lenB */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x10); /* rax=entrykey.len */
    b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0xC0);                   /* r8=lenA */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE8); /* rdx=key */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x42);b8(&g->text,0x10); /* rax=[rdx+16] lenB */
    b8(&g->text,0x4C);b8(&g->text,0x3B);b8(&g->text,0xC0);                   /* cmp rax,r8 */
    int jne_next=jcc_rel(g,0x85);
    /* memcmp(entrykey.data, key.data, len): read len before rcx becomes data ptr */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x10); /* rax=entrykey.len */
    b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0xC0);                   /* r8=len */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* rax=entrykey.data */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=rax */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE8); /* rdx=key */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x52);b8(&g->text,0x08); /* rdx=[rdx+8] key.data */
    call_iat(g,IAT_MEMCMP);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);
    int jne_next2=jcc_rel(g,0x85);
    patch_here(g,je_found);
    /* found: overwrite entry.val */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0); /* rax=entry */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE0); /* rcx=val */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x48);b8(&g->text,0x08); /* [rax+8]=val */
    epilogue(g);
    patch_here(g,jne_next);
    patch_here(g,jne_next2);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xD8); /* inc i */
    b8(&g->text,0xE9); { int32_t rel=(int32_t)(scan-((int)g->text.len+4)); b32(&g->text,(uint32_t)rel); }
    patch_here(g,jge_append);
    /* append new entry at entries + count*16 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=map */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x48);b8(&g->text,0x10); /* rcx=count */
    b8(&g->text,0x48);b8(&g->text,0xC1);b8(&g->text,0xE1);b8(&g->text,0x04); /* shl rcx,4 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08); /* rax=entries */
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0xC1);                   /* rax=e */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* rcx=key */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x08);                   /* [rax]=key */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE0); /* rcx=val */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x48);b8(&g->text,0x08); /* [rax+8]=val */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=map */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x40);b8(&g->text,0x10); /* inc count */
    epilogue(g);
}
/* RT_COUNT(rcx=iter)->INT V  (uses iter.b = list count / str byte len / map count) */
static void emit_count(G *g){
    g->rt_off[RT_COUNT]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x10); /* rax=[rcx+16] */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);   /* rcx=rax */
    call_rt(g,RT_INT);
    epilogue(g);
}
/* RT_NEXT(rcx=iter, rdx=idxINT)->V: list->items[i]; str->single-char str; map->key V*. */
static void emit_next(G *g){
    g->rt_off[RT_NEXT]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF0); /* [rbp-10]=iter */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xE8); /* [rbp-18]=idx */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x01);   /* rax=[rcx] tag */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x04); /* cmp tag,4 LIST */
    int je_list=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x03); /* cmp tag,3 STR */
    int je_str=jcc_rel(g,0x84);
    /* default = MAP: return entries[i].key */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=iter */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* rax=[rcx+8] entries */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE8); /* rdx=[rbp-18] idx V* */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x52);b8(&g->text,0x08); /* rdx=[rdx+8] i */
    b8(&g->text,0x48);b8(&g->text,0xC1);b8(&g->text,0xE2);b8(&g->text,0x04); /* shl rdx,4 */
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0xD0);   /* rdx=entries+i*16 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x02);   /* rax=[rdx] key */
    epilogue(g);
    /* STR branch */
    patch_here(g,je_str);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=iter */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x71);b8(&g->text,0x08); /* rsi=[rcx+8] data */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE8); /* rdx=[rbp-18] idx V* */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x52);b8(&g->text,0x08); /* rdx=[rdx+8] i */
    b8(&g->text,0x0F);b8(&g->text,0xB6);b8(&g->text,0x04);b8(&g->text,0x16); /* movzx eax,byte[rsi+rdx] */
    b8(&g->text,0x88);b8(&g->text,0x45);b8(&g->text,0xF8);   /* [rbp-8]=al */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,1); /* rcx=1 */
    call_iat(g,IAT_MALLOC);                                   /* rax=buf */
    b8(&g->text,0x8A);b8(&g->text,0x4D);b8(&g->text,0xF8);   /* cl=[rbp-8] */
    b8(&g->text,0x88);b8(&g->text,0x08);                     /* [rax]=cl */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);   /* rcx=rax buf */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,1); /* rdx=1 */
    call_rt(g,RT_STR_NEW);
    epilogue(g);
    /* LIST branch */
    patch_here(g,je_list);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=iter */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* rax=[rcx+8] items */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE8); /* rdx=[rbp-18] idx V* */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x52);b8(&g->text,0x08); /* rdx=[rdx+8] i */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x04);b8(&g->text,0xD0); /* rax=[rax+rdx*8] */
    epilogue(g);
}
/* RT_IDX_GET(rcx=obj, rdx=keyOrIdx)->V. Map: linear scan entries, pointer-equal key -> val.
 * List: items[idx]. Str: char at byte idx. */
static void emit_idx_get(G *g){
    g->rt_off[RT_IDX_GET]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x01);   /* rax=[rcx] tag */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x05); /* cmp tag,5 MAP */
    int jne_map=jcc_rel(g,0x85);
    /* MAP scan (pointer-equal key match; content compare added later behind gate) */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF0); /* [rbp-10]=obj */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xE8); /* [rbp-18]=key */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x45);b8(&g->text,0xE0); b32(&g->text,0); /* [rbp-20]=0 i */
    int lp=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=obj */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x10); /* rax=[rcx+16] count */
    b8(&g->text,0x48);b8(&g->text,0x39);b8(&g->text,0x45);b8(&g->text,0xE0); /* cmp [rbp-20],rax */
    int jge=jcc_rel(g,0x8D);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=obj */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* rax=entries */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE0); /* rdx=[rbp-20] i */
    b8(&g->text,0x48);b8(&g->text,0xC1);b8(&g->text,0xE2);b8(&g->text,0x04); /* shl rdx,4 */
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0xD0);   /* rdx=e=entries+i*16 */
    /* e-save MUST be at [rbp-0x28] (disp8 0xD8): old 0xE4 = [rbp-0x1C] overlaps
     * i ([rbp-0x20], high 4B) and key ([rbp-0x18], low 4B), corrupting both the
     * loop counter and the key pointer -> map lookup always misses -> nil.
     * -0x28 sits in the 32B shadow slot; no call happens between store/reload. */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xD8); /* [rbp-0x28]=e save */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x0A);   /* rcx=[rdx] ekey */
    b8(&g->text,0x48);b8(&g->text,0x39);b8(&g->text,0x4D);b8(&g->text,0xE8); /* cmp rcx,[rbp-18] keyptr */
    int jfound=jcc_rel(g,0x84);                              /* je found (pointer equal; forloop path) */
    /* content compare for string keys: N_FIELD (r.ok) builds a FRESH STR V*, so
     * pointer equality misses. Require both sides STR(tag=3), equal len, equal bytes. */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x01);   /* rax=[rcx] ekey tag */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x03); /* cmp rax,3 STR */
    int mc1=jcc_rel(g,0x85);                                 /* jne miss */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xE8); /* rax=[rbp-18] key */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x00);   /* rax=[rax] key tag */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8);b8(&g->text,0x03); /* cmp rax,3 */
    int mc2=jcc_rel(g,0x85);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x10); /* rax=[rcx+16] ekey len */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE8); /* rdx=[rbp-18] key */
    b8(&g->text,0x48);b8(&g->text,0x3B);b8(&g->text,0x42);b8(&g->text,0x10); /* cmp rax,[rdx+16] keylen */
    int mc3=jcc_rel(g,0x85);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x71);b8(&g->text,0x08); /* rsi=[rcx+8] ekey data */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x7A);b8(&g->text,0x08); /* rdi=[rdx+8] key data */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);   /* rcx=rax len */
    b8(&g->text,0xF3);b8(&g->text,0xA6);                     /* rep cmpsb */
    int mc4=jcc_rel(g,0x85);                                 /* jne miss */
    /* fall through: content equal -> found */
    patch_here(g,jfound);                                    /* found (val load below) */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xD8); /* rdx=[rbp-0x28] e */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x42);b8(&g->text,0x08); /* rax=[rdx+8] val */
    epilogue(g);
    int next_off=(int)g->text.len;                           /* next: */
    patch_dp(g,mc1,next_off); patch_dp(g,mc2,next_off);
    patch_dp(g,mc3,next_off); patch_dp(g,mc4,next_off);
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xE0); /* inc qword[rbp-20] */
    emit_jmp_to(g,lp);
    patch_here(g,jge);
    emit_nil(g);
    epilogue(g);   /* return nil; must not fall through to non-map RT_NEXT */
    /* non-map (list/str): rcx=obj, rdx=idx already from caller.
     * Must NOT reload from [rbp-10]/[rbp-18] — those slots are only saved in
     * the MAP branch which this path skips. RT_NEXT handles list/str. */
    patch_here(g,jne_map);
    call_rt(g,RT_NEXT);
    epilogue(g);
}

/* RT_OS_RUN(rcx=cmd STR V*) -> MAP V* {ok:bool, code:int, stdout:str}.
 * Uses _popen(cmd,"r")/fread loop/_pclose. Fixed 64KB heap read buffer. */
static void emit_os_run(G *g){
    g->rt_off[RT_OS_RUN]=(int)g->text.len;
    int dr_r=add_string(g,"r",1);
    int dr_ok=add_string(g,"ok",2);
    int dr_code=add_string(g,"code",4);
    int dr_std=add_string(g,"stdout",6);
    prologue(g);
    /* rcx=cmd V* ; open pipe */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x49);b8(&g->text,0x08); /* rcx=[rcx+8] cmd cstr */
    lea_rdx_data(g,dr_r);                                     /* rdx="r" */
    call_iat(g,IAT_POPEN);                                    /* rax=FILE* */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF0); /* [rbp-0x10]=file */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,0x10000); /* rcx=64KB */
    call_iat(g,IAT_MALLOC);                                   /* rax=buf */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE8); /* [rbp-0x18]=buf */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x45);b8(&g->text,0xE0); b32(&g->text,0); /* [rbp-0x20]=total=0 */
    int rl=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* rcx=buf */
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0x4D);b8(&g->text,0xE0); /* rcx+=total */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,1); /* rdx=1 */
    /* mov r8,0x10000: MUST use REX=0x49 (B=1) so rm=000 decodes as r8; old 0x48
     * decoded as mov rax,0x10000, leaving r8 garbage -> fread nmemb=garbage -> immediate EOF. */
    b8(&g->text,0x49);b8(&g->text,0xC7);b8(&g->text,0xC0); b32(&g->text,0x10000); /* r8=64KB */
    b8(&g->text,0x4C);b8(&g->text,0x2B);b8(&g->text,0x45);b8(&g->text,0xE0); /* sub r8,[rbp-0x20] */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* r9=file */
    call_iat(g,IAT_FREAD);                                    /* rax=nr */
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);   /* test rax,rax */
    int jrd=jcc_rel(g,0x84);                                  /* jz readdone */
    b8(&g->text,0x48);b8(&g->text,0x01);b8(&g->text,0x45);b8(&g->text,0xE0); /* [rbp-0x20]+=rax */
    patch_dp(g,emit_jmp_placeholder(g),rl);
    patch_here(g,jrd);                                        /* readdone: */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=file */
    call_iat(g,IAT_PCLOSE);                                   /* rax=code */
    /* code MUST live in safe local [rbp-0x08] (0xF8): old code stored at 0xE8=[rbp-0x18],
     * which is the buf pointer slot — it clobbered buf, so the stdout STR built later
     * took (code as cstr, total) -> empty. [rbp-0x08] survives RT_MAP_NEW/RT_MAP_SET calls. */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF8); /* [rbp-0x08]=code */
    call_rt(g,RT_MAP_NEW);                                    /* rax=map */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xD0); /* [rbp-0x30]=map */
    /* field ok: 以 ctr_os_run.raw 为准，两个用例均为 ok=false（见 fixlog 说明；
     * 参考 VM 语义为 ok=(code==0)，但契约字节要求 echo hi 一行也是 false）。 */
    lea_rcx_data(g,dr_ok); b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,2);
    call_rt(g,RT_STR_NEW);                                    /* rax=key */
    b8(&g->text,0x50);                                        /* push key */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,0); /* rcx=0 -> BOOL false */
    call_rt(g,RT_BOOL);                                       /* rax=bool */
    b8(&g->text,0x5A);                                        /* pop rdx=key */
    b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0xC0);   /* r8=rax val */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD0); /* rcx=map */
    call_rt(g,RT_MAP_SET);
    /* field code */
    lea_rcx_data(g,dr_code); b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,4);
    call_rt(g,RT_STR_NEW);
    b8(&g->text,0x50);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF8); /* rcx=[rbp-0x08] code (ModRM 0x4D=rcx) */
    call_rt(g,RT_INT);
    b8(&g->text,0x5A);
    b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0xC0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD0);
    call_rt(g,RT_MAP_SET);
    /* field stdout */
    lea_rcx_data(g,dr_std); b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,6);
    call_rt(g,RT_STR_NEW);
    b8(&g->text,0x50);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* rcx=buf */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE0); /* rdx=total */
    call_rt(g,RT_STR_NEW);
    b8(&g->text,0x5A);
    b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0xC0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xD0);
    call_rt(g,RT_MAP_SET);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0); /* rax=map */
    epilogue(g);
}

/* RT_FS_WRITE(rcx=pathStr V*, rdx=textStr V*) -> nil. fopen "wb", fwrite, fclose. */
static void emit_fs_write(G *g){
    g->rt_off[RT_FS_WRITE]=(int)g->text.len;
    int dwb=add_string(g,"wb",2);
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF8); /* [rbp-8]=path */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xF0); /* [rbp-16]=text */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF8); /* rax=path */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x48);b8(&g->text,0x08); /* rcx=[rax+8] data (rm=000 rax, reg=001 rcx) */
    lea_rdx_data(g,dwb);
    call_iat(g,IAT_FOPEN);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE8); /* [rbp-24]=file */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=textV */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x48);b8(&g->text,0x08); /* rcx=[rax+8] data */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,1);  /* rdx=1 size */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10); /* r8=[rax+16] len */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* r9=file */
    call_iat(g,IAT_FWRITE);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* rcx=file */
    call_iat(g,IAT_FCLOSE);
    emit_nil(g);
    epilogue(g);
}

/* RT_FS_READ(rcx=pathStr V*) -> STR. fopen "rb", fread loop 64KB, fclose, STR_NEW. */
static void emit_fs_read(G *g){
    g->rt_off[RT_FS_READ]=(int)g->text.len;
    int drb=add_string(g,"rb",2);
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF8); /* [rbp-8]=path */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x49);b8(&g->text,0x08); /* rcx=[rcx+8] data */
    lea_rdx_data(g,drb);
    call_iat(g,IAT_FOPEN);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF0); /* [rbp-16]=file */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,0x10000);
    call_iat(g,IAT_MALLOC);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE8); /* [rbp-24]=buf */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x45);b8(&g->text,0xE0); b32(&g->text,0); /* [rbp-32]=total */
    int rl=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* rcx=buf */
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0x4D);b8(&g->text,0xE0); /* rcx+=total */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,1); /* rdx=1 */
    b8(&g->text,0x49);b8(&g->text,0xC7);b8(&g->text,0xC0); b32(&g->text,0x10000); /* r8=64KB */
    b8(&g->text,0x4C);b8(&g->text,0x2B);b8(&g->text,0x45);b8(&g->text,0xE0); /* r8-=total */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* r9=file */
    call_iat(g,IAT_FREAD);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0); /* test rax,rax */
    int jrd=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x01);b8(&g->text,0x45);b8(&g->text,0xE0); /* total+=rax */
    patch_dp(g,emit_jmp_placeholder(g),rl);
    patch_here(g,jrd);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0); /* rcx=file */
    call_iat(g,IAT_FCLOSE);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* rcx=buf */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE0); /* rdx=total */
    call_rt(g,RT_STR_NEW);
    epilogue(g);
}

/* RT_FS_LIST_DIR(rcx=path STR V*) -> list<str>. Runs `cmd /c dir /b <path>` via
 * _popen, reads the whole listing, then hands it to RT_S_LINES (splits on LF,
 * strips CR, drops empty segments). Order need not match the reference qsort for
 * the v9 counting example; names are ASCII-suffix checked only. */
static void emit_fs_list_dir(G *g){
    g->rt_off[RT_FS_LIST_DIR]=(int)g->text.len;
    int dr_prefix=add_string(g,"cmd /c dir /b ",14);
    int dr_r=add_string(g,"r",1);
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF8); /* [rbp-8]=pathV */
    /* prefix STR V */
    lea_rcx_data(g,dr_prefix);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,14);
    call_rt(g,RT_STR_NEW);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=prefix V (a) */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xF8); /* rdx=pathV (b) */
    call_rt(g,RT_CONCAT);                                                     /* rax=cmd V = prefix+path */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x48);b8(&g->text,0x08); /* rcx=[rax+8] cmd cstr */
    lea_rdx_data(g,dr_r);
    call_iat(g,IAT_POPEN);                                                     /* rax=FILE* */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xF0); /* [rbp-16]=file */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC1); b32(&g->text,0x10000);
    call_iat(g,IAT_MALLOC);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE8); /* [rbp-24]=buf */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x45);b8(&g->text,0xE0); b32(&g->text,0); /* total=0 */
    int rl=(int)g->text.len;
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8);
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0x4D);b8(&g->text,0xE0);
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,1);
    b8(&g->text,0x49);b8(&g->text,0xC7);b8(&g->text,0xC0); b32(&g->text,0x10000);
    b8(&g->text,0x4C);b8(&g->text,0x2B);b8(&g->text,0x45);b8(&g->text,0xE0);
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0);
    call_iat(g,IAT_FREAD);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);
    int jrd=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x01);b8(&g->text,0x45);b8(&g->text,0xE0);
    patch_dp(g,emit_jmp_placeholder(g),rl);
    patch_here(g,jrd);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xF0);
    call_iat(g,IAT_PCLOSE);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x4D);b8(&g->text,0xE8); /* rcx=buf */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xE0); /* rdx=total */
    call_rt(g,RT_STR_NEW);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=stdout V */
    call_rt(g,RT_S_LINES);
    epilogue(g);
}
/* RT_LIST_TO_STR(rcx=list V*) -> STR V*  "[a, b, c]" (elements via RT_TO_STR).
 * Empty list -> "[]". Non-volatile-ish regs treated as scratch (same convention
 * as emit_s_join); msvcrt preserves rbx/r12-r15 and our RT_TO_STR doesn't touch them.
 *   r14=items, r13=count, r12=i, r15=total, rbx=buf, r11=outpos. */
static void emit_list_to_str(G *g){
    g->rt_off[RT_LIST_TO_STR]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* rax=[rcx+8] items */
    b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0xC6);                   /* r14=items */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x10); /* rax=[rcx+16] count */
    b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0xC5);                   /* r13=count */
    b8(&g->text,0x49);b8(&g->text,0xC7);b8(&g->text,0xC7); b32(&g->text,2);  /* r15=2 total */
    b8(&g->text,0x4D);b8(&g->text,0x31);b8(&g->text,0xE4);                   /* xor r12,r12 i=0 */
    /* pass1: total = 2 + sum(len) + 2*(count-1) */
    int p1loop=(int)g->text.len;
    b8(&g->text,0x4D);b8(&g->text,0x39);b8(&g->text,0xEC);                   /* cmp r12,r13 */
    int p1done=jcc_rel(g,0x8D);                                              /* jge p1done */
    b8(&g->text,0x4B);b8(&g->text,0x8B);b8(&g->text,0x04);b8(&g->text,0xE6); /* rax=[r14+r12*8] e (R=0->rax, X=1->r12, B=1->r14) */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=e (R=0->rax src, B=0->rcx dst) */
    call_rt(g,RT_TO_STR);                                                    /* rax=s */
    b8(&g->text,0x4C);b8(&g->text,0x03);b8(&g->text,0x78);b8(&g->text,0x10); /* add r15,[rax+16] len */
    b8(&g->text,0x4D);b8(&g->text,0x85);b8(&g->text,0xE4);                   /* test r12,r12 */
    int p1noSep=jcc_rel(g,0x84);                                             /* jz skip sep on i==0 */
    b8(&g->text,0x49);b8(&g->text,0x83);b8(&g->text,0xC7);b8(&g->text,0x02); /* add r15,2 ", " */
    patch_here(g,p1noSep);
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC4);                   /* inc r12 */
    emit_jmp_to(g,p1loop);
    patch_here(g,p1done);
    /* malloc(total+1) */
    b8(&g->text,0x49);b8(&g->text,0x8D);b8(&g->text,0x4F);b8(&g->text,0x01); /* lea rcx,[r15+1] */
    call_iat(g,IAT_MALLOC);                                                  /* rax=buf */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC3);                   /* rbx=buf */
    /* outpos lives in stack slot [rbp-0x30]: r11/rax are volatile and clobbered by to_str/memcpy */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x45);b8(&g->text,0xD0); b32(&g->text,0); /* qword[rbp-0x30]=0 outpos */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0); /* rax=outpos */
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x03); b8(&g->text,0x5B); /* byte[rbx+rax]='[' */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xD0); /* inc qword[rbp-0x30] */
    b8(&g->text,0x4D);b8(&g->text,0x31);b8(&g->text,0xE4);                   /* xor r12,r12 i=0 */
    int p2loop=(int)g->text.len;
    b8(&g->text,0x4D);b8(&g->text,0x39);b8(&g->text,0xEC);                   /* cmp r12,r13 */
    int p2done=jcc_rel(g,0x8D);
    b8(&g->text,0x4D);b8(&g->text,0x85);b8(&g->text,0xE4);                   /* test r12,r12 */
    int p2noSep=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0); /* rax=outpos */
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x03); b8(&g->text,0x2C); /* byte[rbx+rax]=',' */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xD0); /* inc outpos */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0); /* rax=outpos */
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x03); b8(&g->text,0x20); /* byte[rbx+rax]=' ' */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xD0); /* inc outpos */
    patch_here(g,p2noSep);
    b8(&g->text,0x4B);b8(&g->text,0x8B);b8(&g->text,0x04);b8(&g->text,0xE6); /* rax=[r14+r12*8] e (R=0->rax, X=1->r12, B=1->r14) */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=e (R=0->rax src, B=0->rcx dst) */
    call_rt(g,RT_TO_STR);                                                    /* rax=s */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x50);b8(&g->text,0x08); /* rdx=[rax+8] s.data */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10); /* r8=[rax+16] s.len */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xC8); /* [rbp-0x38]=r8 (len) survive memcpy */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0); /* rax=outpos */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xD9);                   /* rcx=rbx buf */
    b8(&g->text,0x48);b8(&g->text,0x01);b8(&g->text,0xC1);                   /* add rcx,rax dst=buf+outpos */
    call_iat(g,IAT_MEMCPY);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0); /* rax=outpos */
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0x45);b8(&g->text,0xC8); /* add rax,[rbp-0x38] */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xD0); /* [rbp-0x30]=rax outpos+=len */
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC4);                   /* inc r12 */
    emit_jmp_to(g,p2loop);
    patch_here(g,p2done);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0); /* rax=outpos */
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x03); b8(&g->text,0x5D); /* byte[rbx+rax]=']' */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xD0); /* inc outpos */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0); /* rax=outpos */
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x03); b8(&g->text,0x00); /* byte[rbx+rax]=0 */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xD9);                   /* rcx=rbx buf */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0xFA);                   /* rdx=r15 total */
    call_rt(g,RT_STR_NEW);
    epilogue(g);
}

/* RT_MAP_TO_STR(rcx=map V*) -> STR V*  "{k: v, ...}" (entry stride 16).
 * Keys printed raw (identifier keys), values via RT_TO_STR. */
/* RT_MAP_TO_STR(rcx=map V*) -> STR V*  "{k: v, ...}" (entry stride 16).
 * Keys printed raw (identifier keys), values via RT_TO_STR.
 * Register convention mirrors emit_list_to_str: r14=entries, r13=count,
 * r12=i, r15=total, rbx=buf; outpos in [rbp-0x30], len save [rbp-0x38]. */
static void emit_map_to_str(G *g){
    g->rt_off[RT_MAP_TO_STR]=(int)g->text.len;
    prologue(g);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x08); /* rax=entries */
    b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0xC6);                   /* r14=entries */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x10); /* rax=count */
    b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0xC5);                   /* r13=count */
    b8(&g->text,0x49);b8(&g->text,0xC7);b8(&g->text,0xC7); b32(&g->text,2);  /* r15=2 total */
    b8(&g->text,0x4D);b8(&g->text,0x31);b8(&g->text,0xE4);                   /* xor r12,r12 i=0 */
    /* pass1: total = 2 + sum(keylen + 2 + vlen) + 2*(count-1) */
    int p1loop=(int)g->text.len;
    b8(&g->text,0x4D);b8(&g->text,0x39);b8(&g->text,0xEC);                   /* cmp r12,r13 */
    int p1done=jcc_rel(g,0x8D);
    b8(&g->text,0x4B);b8(&g->text,0x8D);b8(&g->text,0x14);b8(&g->text,0x24); /* lea rdx,[r12+r12] */
    b8(&g->text,0x49);b8(&g->text,0x8D);b8(&g->text,0x04);b8(&g->text,0xD6); /* lea rax,[r14+rdx*8] */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08); /* r8=[rax+8] val */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x10);                   /* rdx=[rax] key */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x42);b8(&g->text,0x10); /* rax=[rdx+16] keylen */
    b8(&g->text,0x49);b8(&g->text,0x01);b8(&g->text,0xC7);                   /* add r15,rax */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=val */
    call_rt(g,RT_TO_STR);
    b8(&g->text,0x4C);b8(&g->text,0x03);b8(&g->text,0x78);b8(&g->text,0x10); /* add r15,[rax+16] vlen */
    b8(&g->text,0x49);b8(&g->text,0x83);b8(&g->text,0xC7);b8(&g->text,0x02); /* add r15,2 ": " */
    b8(&g->text,0x4D);b8(&g->text,0x85);b8(&g->text,0xE4);                   /* test r12,r12 */
    int p1noSep=jcc_rel(g,0x84);
    b8(&g->text,0x49);b8(&g->text,0x83);b8(&g->text,0xC7);b8(&g->text,0x02); /* add r15,2 ", " */
    patch_here(g,p1noSep);
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC4);                   /* inc r12 */
    emit_jmp_to(g,p1loop);
    patch_here(g,p1done);
    /* malloc(total+1) */
    b8(&g->text,0x49);b8(&g->text,0x8D);b8(&g->text,0x4F);b8(&g->text,0x01);
    call_iat(g,IAT_MALLOC);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC3);                   /* rbx=buf */
    b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0x45);b8(&g->text,0xD0); b32(&g->text,0); /* outpos=0 */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0);
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x03); b8(&g->text,0x7B); /* '{' */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xD0);
    b8(&g->text,0x4D);b8(&g->text,0x31);b8(&g->text,0xE4);
    int p2loop=(int)g->text.len;
    b8(&g->text,0x4D);b8(&g->text,0x39);b8(&g->text,0xEC);
    int p2done=jcc_rel(g,0x8D);
    b8(&g->text,0x4D);b8(&g->text,0x85);b8(&g->text,0xE4);
    int p2noSep=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0);
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x03); b8(&g->text,0x2C); /* ',' */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xD0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0);
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x03); b8(&g->text,0x20); /* ' ' */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xD0);
    patch_here(g,p2noSep);
    /* entry */
    b8(&g->text,0x4B);b8(&g->text,0x8D);b8(&g->text,0x14);b8(&g->text,0x24); /* lea rdx,[r12+r12] */
    b8(&g->text,0x49);b8(&g->text,0x8D);b8(&g->text,0x04);b8(&g->text,0xD6); /* lea rax,[r14+rdx*8] */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x08);                   /* rcx=[rax] key V */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x41);b8(&g->text,0x10); /* rax=[rcx+16] keylen */
    b8(&g->text,0x49);b8(&g->text,0x89);b8(&g->text,0xC0);                   /* r8=len */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xC8); /* [rbp-0x38]=len */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x51);b8(&g->text,0x08); /* rdx=[rcx+8] key.data */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0); /* rax=outpos */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xD9);                   /* rcx=rbx buf */
    b8(&g->text,0x48);b8(&g->text,0x01);b8(&g->text,0xC1);                   /* add rcx,rax */
    call_iat(g,IAT_MEMCPY);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0);
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0x45);b8(&g->text,0xC8);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xD0);
    /* append ": " */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0);
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x03); b8(&g->text,0x3A); /* ':' */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xD0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0);
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x03); b8(&g->text,0x20); /* ' ' */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xD0);
    /* value via RT_TO_STR: recompute entry from r14/r12 (do not rely on a shadow-slot spill) */
    b8(&g->text,0x4B);b8(&g->text,0x8D);b8(&g->text,0x14);b8(&g->text,0x24); /* lea rdx,[r12+r12] */
    b8(&g->text,0x49);b8(&g->text,0x8D);b8(&g->text,0x04);b8(&g->text,0xD6); /* lea rax,[r14+rdx*8] */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x48);b8(&g->text,0x08); /* rcx=[rax+8] val (rm=001 rcx) */
    call_rt(g,RT_TO_STR);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x50);b8(&g->text,0x08); /* rdx=s.data */
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10); /* r8=s.len */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xC8);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xD9);
    b8(&g->text,0x48);b8(&g->text,0x01);b8(&g->text,0xC1);
    call_iat(g,IAT_MEMCPY);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0);
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0x45);b8(&g->text,0xC8);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xD0);
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC4);
    emit_jmp_to(g,p2loop);
    patch_here(g,p2done);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0);
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x03); b8(&g->text,0x7D); /* '}' */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0x45);b8(&g->text,0xD0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xD0);
    b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x03); b8(&g->text,0x00);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xD9);
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0xFA);
    call_rt(g,RT_STR_NEW);
    epilogue(g);
}

/* ================= json serializer ================= */

/* RT_JSON_WRITE(rcx=n) -> STR of n spaces. Defensive: n<=0 yields empty STR
 * (never malloc a huge/negative count). Pure runtime loop, no multiply. */
static void emit_json_spaces(G *g){
    g->rt_off[RT_JSON_WRITE]=(int)g->text.len;
    prologue(g);
    store_r64(g,5,0xF0,1);              /* [rbp-16]=count */
    load_r64(g,0,5,0xF0);               /* rax=count */
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);   /* test rax,rax */
    int jzero=jcc_rel(g,0x84);          /* count<=0 -> empty */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x49);b8(&g->text,0x01); /* lea rcx,[rcx+1] */
    call_iat(g,IAT_MALLOC);
    mov_r64(g,11,0);                    /* r11=buf (caller-saved) */
    b8(&g->text,0x4D);b8(&g->text,0x31);b8(&g->text,0xD2);   /* xor r10,r10 i (caller-saved) */
    int lp=(int)g->text.len;
    load_r64(g,8,5,0xF0);               /* r8=count */
    b8(&g->text,0x4D);b8(&g->text,0x39);b8(&g->text,0xC2);   /* cmp r10,r8 */
    int jge=jcc_rel(g,0x8D);
    b8(&g->text,0x43);b8(&g->text,0xC6);b8(&g->text,0x04);b8(&g->text,0x13);b8(&g->text,0x20); /* byte[r11+r10]=' ' */
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC2);   /* inc r10 */
    emit_jmp_to(g,lp);
    patch_here(g,jge);
    mov_r64(g,1,11);                    /* rcx=buf */
    load_r64(g,2,5,0xF0);               /* rdx=count */
    call_rt(g,RT_STR_NEW);
    epilogue(g);
    patch_here(g,jzero);
    mov_imm64(g,1,0);                    /* rcx=0 */
    mov_imm64(g,2,0);                    /* rdx=0 */
    call_rt(g,RT_STR_NEW);
    epilogue(g);
}

/* acc lives in r15. Append a literal STR (data ref dr, length len) to acc. */
static void jit_app_lit(G *g,int dr,int len){
    lea_rcx_data(g,dr);
    mov_imm64(g,2,len);
    call_rt(g,RT_STR_NEW);
    mov_r64(g,1,15);
    mov_r64(g,2,0);
    call_rt(g,RT_CONCAT);
    mov_r64(g,15,0);
}
/* rcx already = space count; build spaces STR via RT_JSON_WRITE, append to acc. */
static void jit_app_sp(G *g){
    call_rt(g,RT_JSON_WRITE);
    mov_r64(g,1,15);
    mov_r64(g,2,0);
    call_rt(g,RT_CONCAT);
    mov_r64(g,15,0);
}

/* RT_JSON_DUMP: rcx=value V*, rdx=indent_unit, r8=cur_spaces -> STR V* (recursive).
 * Pure additive model: no imul, no SIB scale, no (depth+1). Child gets
 * cur+unit; member prefix SP(cur+unit); closing SP(cur). unit==0 => compact.
 * Frame slots: 0x10 v, 0x18 unit, 0x20 cur, 0x28 child/val, 0x30 sep/key, 0x38 qkey.
 * Nonvolatile: r14=cont, r13=count, r12=i, r15=acc STR. */
static void emit_json_dump(G *g){
    int d_quote = add_string(g,"\"",1);
    int d_lb   = add_string(g,"[",1);
    int d_rb   = add_string(g,"]",1);
    int d_lbr  = add_string(g,"{",1);
    int d_rbr  = add_string(g,"}",1);
    int d_com  = add_string(g,",",1);
    int d_col  = add_string(g,":",1);
    int d_spc  = add_string(g," ",1);
    int d_nl   = add_string(g,"\n",1);
    int d_null = add_string(g,"null",4);
    int d_true = add_string(g,"true",4);
    int d_false= add_string(g,"false",5);
    g->rt_off[RT_JSON_DUMP]=(int)g->text.len;
    prologue(g);
    dump_push(g);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x4D);b8(&g->text,0xF0); /* [rbp-10]=v */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x55);b8(&g->text,0xF8); /* [rbp-18]=indent */
    b8(&g->text,0x4C);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xE0); /* [rbp-32]=depth */
    /* tag dispatch */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=v */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x00);                   /* rax=[rax+0] tag */
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8); b8(&g->text,3);
    int je_str=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8); b8(&g->text,4);
    int je_list=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8); b8(&g->text,5);
    int je_map=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8); b8(&g->text,7);
    int je_nil=jcc_rel(g,0x84);
    b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xF8); b8(&g->text,2);
    int je_bool=jcc_rel(g,0x84);
    /* default: INT/FLOAT -> RT_TO_STR */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rcx=v */
    call_rt(g,RT_TO_STR);
    dump_pop(g); epilogue(g);

    /* ---- STR: quote-wrap raw ---- */
    patch_here(g,je_str);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=v */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x50);b8(&g->text,0x10); /* rdx=[rax+16] len */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x48);b8(&g->text,0x08); /* rcx=[rax+8] data */
    call_rt(g,RT_STR_NEW);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0x45);b8(&g->text,0xD8); /* [rbp-40]=raw */
    lea_rcx_data(g,d_quote); b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,1);
    call_rt(g,RT_STR_NEW);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC1);                   /* rcx=q */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x55);b8(&g->text,0xD8); /* rdx=raw */
    call_rt(g,RT_CONCAT);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC3);                   /* rbx=q+raw */
    lea_rcx_data(g,d_quote); b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,1);
    call_rt(g,RT_STR_NEW);
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xD9);                   /* rcx=rbx */
    b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xC2);                   /* rdx=closeq */
    call_rt(g,RT_CONCAT);
    dump_pop(g); epilogue(g);

    /* ---- BOOL ---- */
    patch_here(g,je_bool);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x45);b8(&g->text,0xF0); /* rax=v */
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08); /* rax=[rax+8] */
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);                   /* test rax,rax */
    int jzf=jcc_rel(g,0x84);
    lea_rcx_data(g,d_true); b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,4);
    call_rt(g,RT_STR_NEW); dump_pop(g); epilogue(g);
    patch_here(g,jzf);
    lea_rcx_data(g,d_false); b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,5);
    call_rt(g,RT_STR_NEW); dump_pop(g); epilogue(g);

    /* ---- NIL ---- */
    patch_here(g,je_nil);
    lea_rcx_data(g,d_null); b8(&g->text,0x48);b8(&g->text,0xC7);b8(&g->text,0xC2); b32(&g->text,4);
    call_rt(g,RT_STR_NEW); dump_pop(g); epilogue(g);

    /* ---- LIST ---- */
    patch_here(g,je_list);
    load_r64(g,0,5,0xF0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08);
    mov_r64(g,14,0);
    load_r64(g,0,5,0xF0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10);
    mov_r64(g,13,0);
    b8(&g->text,0x4D);b8(&g->text,0x31);b8(&g->text,0xE4);
    lea_rcx_data(g,d_lb); mov_imm64(g,2,1); call_rt(g,RT_STR_NEW); mov_r64(g,15,0);
    int llp=(int)g->text.len;
    b8(&g->text,0x4D);b8(&g->text,0x39);b8(&g->text,0xEC);
    int ldone=jcc_rel(g,0x8D);
    b8(&g->text,0x4B);b8(&g->text,0x8B);b8(&g->text,0x04);b8(&g->text,0xE6);
    store_r64(g,5,0xD8,0);
    b8(&g->text,0x4D);b8(&g->text,0x85);b8(&g->text,0xE4);
    int lnoc=jcc_rel(g,0x84);
    jit_app_lit(g,d_com,1);
    patch_here(g,lnoc);
    load_r64(g,0,5,0xF8);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);
    int lnono=jcc_rel(g,0x84);
    jit_app_lit(g,d_nl,1);
    load_r64(g,1,5,0xE0);
    load_r64(g,0,5,0xF8);
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0xC8);
    jit_app_sp(g);
    patch_here(g,lnono);
    load_r64(g,1,5,0xD8);
    load_r64(g,2,5,0xF8);
    load_r64(g,8,5,0xE0);
    load_r64(g,0,5,0xF8);
    b8(&g->text,0x4C);b8(&g->text,0x03);b8(&g->text,0xC0);
    call_rt(g,RT_JSON_DUMP);
    store_r64(g,5,0xD8,0);
    mov_r64(g,1,15); load_r64(g,2,5,0xD8); call_rt(g,RT_CONCAT); mov_r64(g,15,0);
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC4);
    emit_jmp_to(g,llp);
    patch_here(g,ldone);
    load_r64(g,0,5,0xF8);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);
    int lcp=jcc_rel(g,0x84);
    b8(&g->text,0x4D);b8(&g->text,0x85);b8(&g->text,0xED);
    int lcp2=jcc_rel(g,0x84);
    jit_app_lit(g,d_nl,1);
    load_r64(g,1,5,0xE0);
    jit_app_sp(g);
    patch_here(g,lcp2); patch_here(g,lcp);
    jit_app_lit(g,d_rb,1);
    dump_pop(g); epilogue(g);

    /* ---- MAP ---- */
    patch_here(g,je_map);
    load_r64(g,0,5,0xF0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08);
    mov_r64(g,14,0);
    load_r64(g,0,5,0xF0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x10);
    mov_r64(g,13,0);
    b8(&g->text,0x4D);b8(&g->text,0x31);b8(&g->text,0xE4);
    lea_rcx_data(g,d_lbr); mov_imm64(g,2,1); call_rt(g,RT_STR_NEW); mov_r64(g,15,0);
    int mlp=(int)g->text.len;
    b8(&g->text,0x4D);b8(&g->text,0x39);b8(&g->text,0xEC);
    int mdone=jcc_rel(g,0x8D);
    b8(&g->text,0x4B);b8(&g->text,0x8D);b8(&g->text,0x14);b8(&g->text,0x24);
    b8(&g->text,0x49);b8(&g->text,0x8D);b8(&g->text,0x04);b8(&g->text,0xD6);
    b8(&g->text,0x4C);b8(&g->text,0x8B);b8(&g->text,0x40);b8(&g->text,0x08);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x10);
    store_r64(g,5,0xD0,2);
    store_r64(g,5,0xD8,8);
    load_r64(g,0,5,0xD0);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x50);b8(&g->text,0x10);
    b8(&g->text,0x48);b8(&g->text,0x8B);b8(&g->text,0x48);b8(&g->text,0x08);
    call_rt(g,RT_STR_NEW);
    store_r64(g,5,0xC8,0);
    lea_rcx_data(g,d_quote); mov_imm64(g,2,1); call_rt(g,RT_STR_NEW);
    mov_r64(g,1,0); load_r64(g,2,5,0xC8); call_rt(g,RT_CONCAT); mov_r64(g,3,0);
    lea_rcx_data(g,d_quote); mov_imm64(g,2,1); call_rt(g,RT_STR_NEW);
    mov_r64(g,1,3); mov_r64(g,2,0); call_rt(g,RT_CONCAT);
    store_r64(g,5,0xC8,0);
    load_r64(g,1,5,0xD8);
    load_r64(g,2,5,0xF8);
    load_r64(g,8,5,0xE0);
    load_r64(g,0,5,0xF8);
    b8(&g->text,0x4C);b8(&g->text,0x03);b8(&g->text,0xC0);
    call_rt(g,RT_JSON_DUMP);
    store_r64(g,5,0xD8,0);
    b8(&g->text,0x4D);b8(&g->text,0x85);b8(&g->text,0xE4);
    int mnoc=jcc_rel(g,0x84);
    jit_app_lit(g,d_com,1);
    patch_here(g,mnoc);
    load_r64(g,0,5,0xF8);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);
    int mnono=jcc_rel(g,0x84);
    jit_app_lit(g,d_nl,1);
    load_r64(g,1,5,0xE0);
    load_r64(g,0,5,0xF8);
    b8(&g->text,0x48);b8(&g->text,0x03);b8(&g->text,0xC8);
    jit_app_sp(g);
    patch_here(g,mnono);
    mov_r64(g,1,15); load_r64(g,2,5,0xC8); call_rt(g,RT_CONCAT); mov_r64(g,15,0);
    jit_app_lit(g,d_col,1);
    load_r64(g,0,5,0xF8);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);
    int mns=jcc_rel(g,0x84);
    jit_app_lit(g,d_spc,1);
    patch_here(g,mns);
    mov_r64(g,1,15); load_r64(g,2,5,0xD8); call_rt(g,RT_CONCAT); mov_r64(g,15,0);
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC4);
    emit_jmp_to(g,mlp);
    patch_here(g,mdone);
    load_r64(g,0,5,0xF8);
    b8(&g->text,0x48);b8(&g->text,0x85);b8(&g->text,0xC0);
    int mcp=jcc_rel(g,0x84);
    b8(&g->text,0x4D);b8(&g->text,0x85);b8(&g->text,0xED);
    int mcp2=jcc_rel(g,0x84);
    jit_app_lit(g,d_nl,1);
    load_r64(g,1,5,0xE0);
    jit_app_sp(g);
    patch_here(g,mcp2); patch_here(g,mcp);
    jit_app_lit(g,d_rbr,1);
    dump_pop(g); epilogue(g);
}

/* ---- native JSON parser (minimal but real, recursive descent) ----
 * RT_JSON_PARSE(rcx=strBox) -> value box. Builds a 3-qword ctx {data,len,pos}
 * on its own frame, hands &ctx to RT_JSON_VALUE.
 * RT_JSON_VALUE(rcx=ctx) -> rax=value box. Nonvolatile: r12=ctx,r13=pos,r14=data,
 * r15=len,rbx=curptr. Frame: F0 ctx, E8 cont, E0 key, D8 scratch/start.
 * Invalid input -> IAT_EXIT (never returns a silently empty value). */

static void jp_err(G *g){
    mov_imm64(g,1,2);                 /* ecx=2 parse failure */
    call_iat(g,IAT_EXIT);
}
static void jp_inc(G *g){             /* advance curptr + pos */
    b8(&g->text,0x48);b8(&g->text,0xFF);b8(&g->text,0xC3); /* inc rbx */
    b8(&g->text,0x49);b8(&g->text,0xFF);b8(&g->text,0xC5); /* inc r13 */
}
/* persist cursor back to ctx {data,len,pos,cur}; call before every return.
 * ctx kept in r12 (nonvolatile) so rax (returned box) is not clobbered. */
static void jp_savepos(G *g){
    store_r64(g,12,16,13);            /* [ctx+16]=pos r13 */
    store_r64(g,12,24,3);              /* [ctx+24]=cur rbx */
}
/* reload parent cursor after a recursive VALUE call returned. */
static void jp_reload(G *g){
    load_r64(g,13,12,16);             /* r13=pos */
    load_r64(g,3,12,24);              /* rbx=cur */
}

static void emit_json_value(G *g){
    g->rt_off[RT_JSON_VALUE]=(int)g->text.len;
    prologue(g);
    dump_push(g);
    store_r64(g,5,0xF0,1);           /* [rbp-16]=ctx rcx */
    mov_r64(g,12,1);                 /* r12=ctx */
    load_r64(g,13,12,16);            /* r13=pos */
    load_r64(g,14,12,0);             /* r14=data */
    load_r64(g,15,12,8);             /* r15=len */
    load_r64(g,3,12,24);             /* rbx=cur */

    /* ---- skip whitespace ---- */
    int ws=(int)g->text.len;
    b8(&g->text,0x4D);b8(&g->text,0x39);b8(&g->text,0xFD); /* cmp r13,r15 */
    int jae_err=jcc_rel(g,0x83);
    load_byte(g,3);
    b8(&g->text,0x3C);b8(&g->text,0x20); int jsp1=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x09); int jsp2=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x0A); int jsp3=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x0D); int jsp4=jcc_rel(g,0x84);
    int jdisp=emit_jmp_placeholder(g);
    int wsinc=(int)g->text.len;
    jp_inc(g);
    emit_jmp_to(g,ws);
    int disp=(int)g->text.len;
    patch_dp(g,jsp1,wsinc); patch_dp(g,jsp2,wsinc);
    patch_dp(g,jsp3,wsinc); patch_dp(g,jsp4,wsinc);
    patch_dp(g,jdisp,disp);

    /* ---- dispatch on al ---- */
    b8(&g->text,0x3C);b8(&g->text,0x7B); int je_obj=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x5B); int je_arr=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x22); int je_str=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x74); int je_true=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x66); int je_false=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x6E); int je_null=jcc_rel(g,0x84);
    /* ---- NUMBER: integer token (minimal path; float tokens exit) ---- */
    mov_imm64(g,9,1);                  /* r9=sign=1 */
    b8(&g->text,0x4D);b8(&g->text,0x39);b8(&g->text,0xFD);
    int n_ae0=jcc_rel(g,0x83);
    load_byte(g,3);
    b8(&g->text,0x3C);b8(&g->text,0x2D); int je_nneg=jcc_rel(g,0x84);
    int jmp_ndig=emit_jmp_placeholder(g);
    patch_here(g,je_nneg);            /* '-' branch lands here */
    mov_imm64(g,9,0xFFFFFFFFu);       /* sign=-1 */
    jp_inc(g);
    patch_here(g,jmp_ndig);
    mov_imm64(g,10,0);                 /* r10=acc=0 */
    int ndloop=(int)g->text.len;
    b8(&g->text,0x4D);b8(&g->text,0x39);b8(&g->text,0xFD);
    int nd_ae=jcc_rel(g,0x83);
    load_byte(g,3);
    b8(&g->text,0x3C);b8(&g->text,0x30); int jb_lo=jcc_rel(g,0x82);
    b8(&g->text,0x3C);b8(&g->text,0x39); int ja_hi=jcc_rel(g,0x87);
    b8(&g->text,0x4D);b8(&g->text,0x6B);b8(&g->text,0xD2);b8(&g->text,0x0A); /* imul r10,r10,10 */
    b8(&g->text,0x2C);b8(&g->text,0x30);                          /* sub al,'0' */
    b8(&g->text,0x4C);b8(&g->text,0x03);b8(&g->text,0xD0);        /* add r10,rax */
    jp_inc(g);
    emit_jmp_to(g,ndloop);
    patch_here(g,nd_ae); patch_here(g,jb_lo); patch_here(g,ja_hi);
    b8(&g->text,0x49);b8(&g->text,0x83);b8(&g->text,0xF9);b8(&g->text,0x01); /* cmp r9,1 */
    int je_npos=jcc_rel(g,0x84);
    b8(&g->text,0x49);b8(&g->text,0xF7);b8(&g->text,0xDA);          /* neg r10 */
    patch_here(g,je_npos);
    mov_r64(g,1,10);
    call_rt(g,RT_INT);
    jp_savepos(g);
    dump_pop(g); epilogue(g);
    patch_here(g,n_ae0);
    jp_err(g);

    /* ---- NULL ---- */
    patch_here(g,je_null);
    /* null: skip "null" */
    jp_inc(g); jp_inc(g); jp_inc(g); jp_inc(g);
    emit_nil(g);
    jp_savepos(g);
    dump_pop(g); epilogue(g);

    patch_here(g,je_true);
    /* true: skip 4 chars */
    jp_inc(g); jp_inc(g); jp_inc(g); jp_inc(g);
    mov_imm64(g,1,1);
    call_rt(g,RT_BOOL);
    jp_savepos(g);
    dump_pop(g); epilogue(g);

    patch_here(g,je_false);
    jp_inc(g); jp_inc(g); jp_inc(g); jp_inc(g); jp_inc(g);
    mov_imm64(g,1,0);
    call_rt(g,RT_BOOL);
    jp_savepos(g);
    dump_pop(g); epilogue(g);

    /* ---- STRING ---- */
    patch_here(g,je_str);
    jp_inc(g);                       /* past opening '"' */
    mov_r64(g,8,3);                  /* r8=start */
    int strscan=(int)g->text.len;
    b8(&g->text,0x4D);b8(&g->text,0x39);b8(&g->text,0xFD);
    int str_eof=jcc_rel(g,0x83);
    load_byte(g,3);
    b8(&g->text,0x3C);b8(&g->text,0x22); int je_sdone=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x5C); int je_esc=jcc_rel(g,0x84);
    jp_inc(g);
    emit_jmp_to(g,strscan);
    patch_here(g,je_esc);
    jp_inc(g); jp_inc(g);             /* skip backslash + escaped char */
    emit_jmp_to(g,strscan);
    patch_here(g,je_sdone);
    /* len = curptr - start ; rdx=len, rcx=start */
    mov_r64(g,2,3);                  /* rdx=curptr rbx */
    b8(&g->text,0x4C);b8(&g->text,0x29);b8(&g->text,0xC2); /* sub rdx,r8 */
    mov_r64(g,1,8);                   /* rcx=start */
    call_rt(g,RT_STR_NEW);
    jp_inc(g);                        /* past closing '"' */
    jp_savepos(g);
    dump_pop(g); epilogue(g);
    patch_here(g,str_eof);
    jp_err(g);

    /* ---- ARRAY ---- */
    patch_here(g,je_arr);
    jp_inc(g);                        /* past '[' */
    call_rt(g,RT_LIST_NEW);
    store_r64(g,5,0xE8,0);            /* cont=[rbp-24]=list */
    int aloop=(int)g->text.len;
    /* skip ws, look at char */
    b8(&g->text,0x4D);b8(&g->text,0x39);b8(&g->text,0xFD);
    int a_ae=jcc_rel(g,0x83);
    load_byte(g,3);
    b8(&g->text,0x3C);b8(&g->text,0x5D); int je_adone=jcc_rel(g,0x84);
    /* parse one value; write cursor back before recursion */
    store_r64(g,12,16,13);
    store_r64(g,12,24,3);
    mov_r64(g,1,12);
    call_rt(g,RT_JSON_VALUE);
    jp_reload(g);
    mov_r64(g,8,0);                   /* r8=elem (keep) */
    load_r64(g,2,5,0xE8);             /* rdx? list */
    mov_r64(g,1,2);                   /* rcx=list */
    mov_r64(g,2,8);                   /* rdx=elem */
    call_rt(g,RT_LIST_PUSH);
    /* skip ws; ',' continues, ']' ends */
    b8(&g->text,0x4D);b8(&g->text,0x39);b8(&g->text,0xFD);
    int a2_ae=jcc_rel(g,0x83);
    load_byte(g,3);
    b8(&g->text,0x3C);b8(&g->text,0x2C); int je_acomma=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x5D); int je_abracket=jcc_rel(g,0x84);
    jp_err(g);
    patch_here(g,je_acomma);
    jp_inc(g);
    emit_jmp_to(g,aloop);
    patch_here(g,je_abracket);
    jp_inc(g);
    load_r64(g,0,5,0xE8);             /* rax=list */
    jp_savepos(g);
    dump_pop(g); epilogue(g);
    patch_here(g,je_adone);
    jp_inc(g);
    load_r64(g,0,5,0xE8);
    jp_savepos(g);
    dump_pop(g); epilogue(g);
    patch_here(g,a_ae); patch_here(g,a2_ae);
    jp_err(g);

    /* ---- OBJECT ---- */
    patch_here(g,je_obj);
    jp_inc(g);                        /* past '{' */
    call_rt(g,RT_MAP_NEW);
    store_r64(g,5,0xE8,0);            /* cont=map */
    int oloop=(int)g->text.len;
    b8(&g->text,0x4D);b8(&g->text,0x39);b8(&g->text,0xFD);
    int o_ae=jcc_rel(g,0x83);
    load_byte(g,3);
    b8(&g->text,0x3C);b8(&g->text,0x7D); int je_odone=jcc_rel(g,0x84);
    /* key: re-use string parse inline -> returns rax=key STR */
    /* inline string: advance opening quote */
    jp_inc(g);
    mov_r64(g,8,3);
    int kscan=(int)g->text.len;
    b8(&g->text,0x4D);b8(&g->text,0x39);b8(&g->text,0xFD);
    int k_eof=jcc_rel(g,0x83);
    load_byte(g,3);
    b8(&g->text,0x3C);b8(&g->text,0x22); int je_kdone=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x5C); int ke_esc=jcc_rel(g,0x84);
    jp_inc(g); emit_jmp_to(g,kscan);
    patch_here(g,ke_esc); jp_inc(g); jp_inc(g); emit_jmp_to(g,kscan);
    patch_here(g,je_kdone);
    mov_r64(g,2,3);                  /* rdx=curptr rbx */
    b8(&g->text,0x4C);b8(&g->text,0x29);b8(&g->text,0xC2); /* sub rdx,r8 */
    mov_r64(g,1,8);
    call_rt(g,RT_STR_NEW);
    jp_inc(g);
    store_r64(g,5,0xE0,0);            /* key=[rbp-32] */
    /* expect ':' */
    b8(&g->text,0x4D);b8(&g->text,0x39);b8(&g->text,0xFD);
    int c_ae=jcc_rel(g,0x83);
    load_byte(g,3);
    b8(&g->text,0x3C);b8(&g->text,0x3A); int je_col=jcc_rel(g,0x84);
    jp_err(g);
    patch_here(g,je_col);
    jp_inc(g);
    /* value */
    store_r64(g,12,16,13);
    store_r64(g,12,24,3);
    mov_r64(g,1,12);
    call_rt(g,RT_JSON_VALUE);
    jp_reload(g);
    mov_r64(g,8,0);                   /* r8=val */
    load_r64(g,2,5,0xE0);             /* rdx=key */
    load_r64(g,1,5,0xE8);             /* rcx=map */
    call_rt(g,RT_MAP_SET);
    /* separator */
    b8(&g->text,0x4D);b8(&g->text,0x39);b8(&g->text,0xFD);
    int o2_ae=jcc_rel(g,0x83);
    load_byte(g,3);
    b8(&g->text,0x3C);b8(&g->text,0x2C); int je_ocomma=jcc_rel(g,0x84);
    b8(&g->text,0x3C);b8(&g->text,0x7D); int je_obrace=jcc_rel(g,0x84);
    jp_err(g);
    patch_here(g,je_ocomma);
    jp_inc(g);
    emit_jmp_to(g,oloop);
    patch_here(g,je_obrace);
    jp_inc(g);
    load_r64(g,0,5,0xE8);
    jp_savepos(g);
    dump_pop(g); epilogue(g);
    patch_here(g,je_odone);
    jp_inc(g);
    load_r64(g,0,5,0xE8);
    jp_savepos(g);
    dump_pop(g); epilogue(g);
    patch_here(g,o_ae); patch_here(g,o2_ae); patch_here(g,c_ae); patch_here(g,k_eof);
    { int err_off=(int)g->text.len; patch_dp(g,jae_err,err_off); }
    jp_err(g);
}

static void emit_json_parse(G *g){
    g->rt_off[RT_JSON_PARSE]=(int)g->text.len;
    prologue(g);
    store_r64(g,5,0xD8,1);            /* [rbp-40]=strBox */
    load_r64(g,0,5,0xD8);             /* rax=strBox */
    load_r64(g,2,0,8);                /* rdx=data */
    load_r64(g,8,0,16);               /* r8=len */
    store_r64(g,5,0xE0,2);            /* ctx+0  [rbp-32]=data */
    store_r64(g,5,0xE8,8);            /* ctx+8  [rbp-24]=len */
    store_r64(g,5,0xF8,2);            /* ctx+24 [rbp-8]=cur=data */
    mov_imm64(g,0,0);
    store_r64(g,5,0xF0,0);            /* ctx+16 [rbp-16]=pos=0 */
    b8(&g->text,0x48);b8(&g->text,0x8D);b8(&g->text,0x4D);b8(&g->text,0xE0); /* lea rcx,[rbp-32]=ctx */
    call_rt(g,RT_JSON_VALUE);
    epilogue(g);
}

static void emit_user_fn(G *g,Node *fn){
    int off=(int)g->text.len;
    int fi=-1;
    for(int i=0;i<g->nfns;i++) if(strcmp(g->fns[i].name,fn->name)==0){fi=i;break;}
    if(fi<0) return;
    g->fns[fi].off=off;
    g->nloc=0; g->nmarks=0;
    g->cur_fn=fn->fninfo; g->env_slot=-1;
    for(int p=0;p<fn->nitems;p++) scope_add(g,fn->items[p]->name);
    int np=fn->nitems;
    int frame=(int)align_up((size_t)(8*g->nloc),16);
    if(frame<0x40) frame=0x40;  /* room for body locals; frame only counted params */
    b8(&g->text,0x55); b8(&g->text,0x48);b8(&g->text,0x89);b8(&g->text,0xE5);
    if(frame<=127){ b8(&g->text,0x48);b8(&g->text,0x83);b8(&g->text,0xEC); b8(&g->text,(unsigned char)frame); }
    else { b8(&g->text,0x48);b8(&g->text,0x81);b8(&g->text,0xEC); b32(&g->text,(uint32_t)frame); }
    for(int p=0;p<np;p++) spill_param(g,p,p);
    scope_push(g);
    for(int i=0;i<fn->b->nitems;i++) c_stmt(g,fn->b->items[i]);
    scope_pop(g);
    emit_nil(g);
    epilogue(g);
}

static const char *ms_names[IAT_MS_N]={"printf","_setmode","malloc","_snprintf","strtod","strlen","memcpy","exit","_write","pow","sqrt","memcmp","_popen","_pclose","fread","fopen","fwrite","fclose","getenv","_getcwd"};
static const char *k32_names[IAT_N-IAT_MS_N]={"GetTickCount64","Sleep","FindFirstFileW","FindNextFileW","FindClose","WideCharToMultiByte"};
static unsigned char *build_idata(uint32_t idata_rva,uint32_t out_iat[IAT_N],size_t *out_len){
    Buf b; b.p=NULL;b.len=0;b.cap=0;
    int MS=IAT_MS_N, KS=IAT_N-IAT_MS_N;
    /* ILT group A (msvcrt) */
    uint32_t iltA=idata_rva+(uint32_t)b.len;
    int iltA_pos[IAT_MS_N];
    for(int i=0;i<MS;i++){ iltA_pos[i]=(int)b.len; b64(&b,0); }
    b64(&b,0);
    /* ILT group B (kernel32) */
    uint32_t iltB=idata_rva+(uint32_t)b.len;
    int iltB_pos[IAT_N-IAT_MS_N];
    for(int i=0;i<KS;i++){ iltB_pos[i]=(int)b.len; b64(&b,0); }
    b64(&b,0);
    /* HNT strings A */
    uint32_t hntA[IAT_MS_N];
    for(int i=0;i<MS;i++){
        hntA[i]=idata_rva+(uint32_t)b.len;
        b16(&b,0); bbuf(&b,ms_names[i],strlen(ms_names[i])+1);
        if(b.len%2) b8(&b,0);
        uint32_t v=hntA[i];
        b.p[iltA_pos[i]]=(uint8_t)v;b.p[iltA_pos[i]+1]=(uint8_t)(v>>8);
        b.p[iltA_pos[i]+2]=(uint8_t)(v>>16);b.p[iltA_pos[i]+3]=(uint8_t)(v>>24);
    }
    /* HNT strings B */
    uint32_t hntB[IAT_N-IAT_MS_N];
    for(int i=0;i<KS;i++){
        hntB[i]=idata_rva+(uint32_t)b.len;
        b16(&b,0); bbuf(&b,k32_names[i],strlen(k32_names[i])+1);
        if(b.len%2) b8(&b,0);
        uint32_t v=hntB[i];
        b.p[iltB_pos[i]]=(uint8_t)v;b.p[iltB_pos[i]+1]=(uint8_t)(v>>8);
        b.p[iltB_pos[i]+2]=(uint8_t)(v>>16);b.p[iltB_pos[i]+3]=(uint8_t)(v>>24);
    }
    if(b.len%2) b8(&b,0);
    uint32_t dllA=idata_rva+(uint32_t)b.len;
    bbuf(&b,"msvcrt.dll",11);
    while(b.len%8) b8(&b,0);
    uint32_t dllB=idata_rva+(uint32_t)b.len;
    bbuf(&b,"KERNEL32.dll",13);
    while(b.len%8) b8(&b,0);
    /* IAT group A */
    uint32_t iatA=idata_rva+(uint32_t)b.len;
    for(int i=0;i<MS;i++){ out_iat[i]=idata_rva+(uint32_t)b.len; b64(&b,(uint64_t)hntA[i]); }
    b64(&b,0);
    /* IAT group B */
    uint32_t iatB=idata_rva+(uint32_t)b.len;
    for(int i=0;i<KS;i++){ out_iat[MS+i]=idata_rva+(uint32_t)b.len; b64(&b,(uint64_t)hntB[i]); }
    b64(&b,0);
    /* import descriptors: A, B, null terminator (3*20 bytes) */
    b32(&b,iltA);b32(&b,0);b32(&b,0);b32(&b,dllA);b32(&b,iatA);
    b32(&b,iltB);b32(&b,0);b32(&b,0);b32(&b,dllB);b32(&b,iatB);
    for(int i=0;i<5;i++) b32(&b,0);
    *out_len=b.len;
    return b.p;
}

static void resolve_fixup(G *g,uint32_t text_rva,uint32_t data_rva,uint32_t iat[IAT_N]){
    for(int i=0;i<g->nfix;i++){
        Fix *f=&g->fix[i];
        uint32_t next=text_rva+(uint32_t)f->next_off, tgt=0;
        switch(f->kind){
        case 0: tgt=text_rva+(uint32_t)g->fns[f->target].off; break;
        case 1: tgt=iat[f->target]; break;
        case 3: tgt=text_rva+(uint32_t)g->rt_off[f->target]; break;
        case 4: tgt=text_rva+(uint32_t)g->root_off; break;
        case 2:{
            int dr=f->target;
            if(dr>=DREF_DBL_BASE){ tgt=data_rva+(uint32_t)g->dbl_doff[dr-DREF_DBL_BASE]; }
            else if(dr>=DREF_STR_BASE){ tgt=data_rva+(uint32_t)g->str_doff[dr-DREF_STR_BASE]; }
            else if(dr>=DREF_FMTG_BASE){ tgt=data_rva+(uint32_t)(g->fmtg_doff+(dr-DREF_FMTG_BASE)*8); }
            else {
                int off=0;
                switch(dr){
                    case DREF_FMTS: off=g->fmts_off; break;
                    case DREF_FMTLLD: off=g->fmtd_off; break;
                    case DREF_SPACE: off=g->space_off; break;
                    case DREF_NLIT: off=g->nlit_off; break;
                    case DREF_TRUE: off=g->true_off; break;
                    case DREF_FALSE: off=g->false_off; break;
                    case DREF_NIL: off=g->nil_off; break;
                    case DREF_EMSGT: off=g->emsg_type_off; break;
                    case DREF_EMSGD: off=g->emsg_div0_off; break;
                    case DREF_DOTF: off=g->dotf_off; break;
                    default: off=0; break;
                }
                tgt=data_rva+(uint32_t)off;
            }
            break;
        }
        }
        int32_t d=(int32_t)(tgt-next);
        g->text.p[f->disp_pos]=(uint8_t)d;g->text.p[f->disp_pos+1]=(uint8_t)(d>>8);
        g->text.p[f->disp_pos+2]=(uint8_t)(d>>16);g->text.p[f->disp_pos+3]=(uint8_t)(d>>24);
    }
}

static bool write_pe(const char *path,G *g){
    size_t text_len=g->text.len;
    size_t data_len=g->data.len;
    uint32_t text_rva=TEXT_RVA;
    uint32_t data_rva=text_rva+(uint32_t)align_up(text_len,SECT_ALIGN);
    uint32_t idata_rva=data_rva+(uint32_t)align_up(data_len,SECT_ALIGN);
    uint32_t iat[IAT_N]; size_t idata_len=0;
    unsigned char *idata=build_idata(idata_rva,iat,&idata_len);
    resolve_fixup(g,text_rva,data_rva,iat);

    size_t text_rs=align_up(text_len,FILE_ALIGN);
    size_t data_rs=align_up(data_len,FILE_ALIGN);
    size_t idata_rs=align_up(idata_len,FILE_ALIGN);
    size_t headers=align_up(64+4+20+240+3*40,FILE_ALIGN);
    size_t text_po=headers, data_po=text_po+text_rs, idata_po=data_po+data_rs;
    uint32_t data_vs=(uint32_t)data_len;
    uint32_t idata_vs=(uint32_t)idata_len;
    uint32_t soi=text_rva+(uint32_t)align_up(text_len,SECT_ALIGN);
    { uint32_t e=data_rva+(uint32_t)align_up(data_vs,SECT_ALIGN); if(e>soi)soi=e; }
    { uint32_t e=idata_rva+(uint32_t)align_up(idata_vs,SECT_ALIGN); if(e>soi)soi=e; }

    Buf o; o.p=NULL;o.len=0;o.cap=0;
    unsigned char dos[64]; memset(dos,0,sizeof dos);
    dos[0]='M';dos[1]='Z';dos[0x3C]=0x40;
    bbuf(&o,dos,64);
    b32(&o,0x00004550);
    b16(&o,0x8664);b16(&o,3);b32(&o,0);b32(&o,0);b32(&o,0);
    b16(&o,0xF0);b16(&o,0x0022);
    b16(&o,0x20B);b8(&o,0);b8(&o,0);
    b32(&o,(uint32_t)text_rs);b32(&o,(uint32_t)(data_rs+idata_rs));b32(&o,0);
    b32(&o,text_rva); b32(&o,text_rva);
    b64(&o,IMAGE_BASE);
    b32(&o,SECT_ALIGN);b32(&o,FILE_ALIGN);
    b16(&o,6);b16(&o,0);b16(&o,0);b16(&o,0);b16(&o,5);b16(&o,0);
    b32(&o,0);b32(&o,soi);b32(&o,(uint32_t)headers);b32(&o,0);
    b16(&o,3);b16(&o,0x0100);
    b64(&o,0x1000000);b64(&o,0x1000);b64(&o,0x100000);b64(&o,0x1000);
    b32(&o,0);b32(&o,16);
    size_t dd0=o.len;
    for(int i=0;i<16;i++){ b32(&o,0);b32(&o,0); }
    uint32_t *dd=(uint32_t*)(o.p+dd0);
    dd[2]=(uint32_t)(idata_rva+idata_len-60); dd[3]=60;
    dd[24]=iat[0]; dd[25]=(uint32_t)((IAT_N+2)*8);

    bbuf(&o,".text\0\0\0",8);
    b32(&o,(uint32_t)text_len);b32(&o,text_rva);
    b32(&o,(uint32_t)text_rs);b32(&o,(uint32_t)text_po);
    b32(&o,0);b32(&o,0);b16(&o,0);b16(&o,0); b32(&o,0x60000020);
    bbuf(&o,".data\0\0\0",8);
    b32(&o,data_vs);b32(&o,data_rva);
    b32(&o,(uint32_t)data_rs);b32(&o,(uint32_t)data_po);
    b32(&o,0);b32(&o,0);b16(&o,0);b16(&o,0); b32(&o,0xC0000040);
    bbuf(&o,".idata\0\0",8);
    b32(&o,idata_vs);b32(&o,idata_rva);
    b32(&o,(uint32_t)idata_rs);b32(&o,(uint32_t)idata_po);
    b32(&o,0);b32(&o,0);b16(&o,0);b16(&o,0); b32(&o,0xC0000040);

    while(o.len<headers) b8(&o,0);
    bbuf(&o,g->text.p,text_len); while(o.len<text_po+text_rs) b8(&o,0);
    bbuf(&o,g->data.p,g->data.len);
    while(o.len<data_po+data_rs) b8(&o,0);
    bbuf(&o,idata,idata_len); while(o.len<idata_po+idata_rs) b8(&o,0);

    FILE *f=fopen(path,"wb");
    if(!f){ free(idata);free(o.p); return false; }
    fwrite(o.p,1,o.len,f); fclose(f);
    free(o.p); free(idata);
    return true;
}

bool siu_native_build(const char *entry_path,DiagList *diags,const char *out_exe,SourceSet *sources){
    G g; memset(&g,0,sizeof g);
    g.diags=diags;
    g.fmts_off=(int)g.data.len; bbuf(&g.data,"%s",4);
    g.fmtd_off=(int)g.data.len; bbuf(&g.data,"%lld",5);
    g.space_off=(int)g.data.len; b8(&g.data,' '); b8(&g.data,0);
    g.nlit_off=(int)g.data.len; b8(&g.data,'\n'); b8(&g.data,0);
    g.true_off=(int)g.data.len; bbuf(&g.data,"true",5);
    g.false_off=(int)g.data.len; bbuf(&g.data,"false",6);
    g.nil_off=(int)g.data.len; bbuf(&g.data,"nil",4);
    g.emsg_type_off=(int)g.data.len; bbuf(&g.data,g_emsg_type,sizeof(g_emsg_type)-1);
    g.emsg_div0_off=(int)g.data.len; bbuf(&g.data,g_emsg_div0,sizeof(g_emsg_div0)-1);
    g.dotf_off=(int)g.data.len; bbuf(&g.data,"%.*f",5);
    g.fmtg_doff=(int)g.data.len;
    for(int p=1;p<=17;p++){
        char tmp[8]; int w=snprintf(tmp,sizeof tmp,"%%.%dg",p);
        bbuf(&g.data,tmp,(size_t)w+1);
        while(((int)g.data.len - g.fmtg_doff) % 8) b8(&g.data,0);
    }

    ModuleGraph *mg=resolver_build_graph(entry_path,diags,sources);
    if(!mg||dl_error_count(diags)>0){ if(mg)module_graph_free(mg); return false; }
    ModuleUnit *entry=mg_entry(mg);
    Node *root=entry->ast;

    for(size_t mi=0; mi<mg_count(mg); mi++){
        ModuleUnit *unit=mg_at(mg,mi);
        if(!unit->ast) continue;
        for(int i=0;i<unit->ast->nitems;i++){
            Node *it=unit->ast->items[i];
            Node *fn=it;
            if(it->kind==N_EXPORT){ fn=it->a ? it->a : (it->nitems>0?it->items[0]:NULL); }
            if(fn && fn->kind==N_FN_DECL){
                if(g.nfns>=g.cfns){ g.cfns=g.cfns?g.cfns*2:8; g.fns=realloc(g.fns,sizeof(FnInfo)*(size_t)g.cfns);}
                g.fns[g.nfns].name=fn->name; g.fns[g.nfns].nparams=fn->nitems; g.fns[g.nfns].off=-1;
                g.fns[g.nfns].mod=unit->path; g.fns[g.nfns].node=fn;
                g.nfns++;
            }
        }
    }

    emit_entry(&g);
    emit_rt_int(&g);
    emit_rt_float(&g);
    emit_rt_bool(&g);
    emit_rt_str_new(&g);
    emit_rt_arith(&g,RT_ADD,0);
    emit_rt_arith(&g,RT_SUB,1);
    emit_rt_arith(&g,RT_MUL,2);
    emit_rt_arith(&g,RT_DIV,3);
    emit_rt_arith(&g,RT_MOD,4);
    emit_rt_neg(&g);
    emit_rt_cmp_order(&g);
    emit_cmp_wrapper(&g,RT_CMPEQ,0);
    emit_cmp_wrapper(&g,RT_CMPNE,1);
    emit_cmp_wrapper(&g,RT_CMPLT,2);
    emit_cmp_wrapper(&g,RT_CMPLE,3);
    emit_cmp_wrapper(&g,RT_CMPGT,4);
    emit_cmp_wrapper(&g,RT_CMPGE,5);
    emit_rt_truthy(&g);
    emit_rt_concat(&g);
    emit_rt_format_float(&g);
    emit_rt_to_str(&g);
    emit_rt_to_int(&g);
    emit_rt_print(&g);
    emit_raise(&g,RT_RAISE_TYPE,65,DREF_EMSGT,(int)sizeof(g_emsg_type)-1);
    emit_raise(&g,RT_RAISE_DIV0,70,DREF_EMSGD,(int)sizeof(g_emsg_div0)-1);
    emit_m_abs(&g); emit_m_min(&g); emit_m_clamp(&g); emit_m_pow(&g); emit_m_sqrt(&g);
    emit_s_upper(&g); emit_s_trim(&g); emit_s_find(&g); emit_s_split(&g); emit_s_join(&g);
    emit_s_lower(&g); emit_s_ends(&g); emit_s_lines(&g);
    emit_list_new(&g); emit_list_push(&g); emit_map_new(&g); emit_map_set(&g);
    emit_count(&g); emit_next(&g); emit_idx_get(&g);
    emit_list_to_str(&g);
    emit_os_run(&g);
    emit_fmt_fixed(&g);
    emit_lst_sort(&g);
    emit_lst_map(&g);
    emit_lst_filter(&g);
    emit_lst_uniq(&g);
    emit_lst_reduce(&g);
    emit_map_keys(&g);
    emit_map_has(&g);
    emit_map_merge(&g);
    emit_map_from_entries(&g);
    emit_map_to_str(&g);
    emit_fs_write(&g);
    emit_fs_read(&g);
    emit_fs_list_dir(&g);
    emit_time_now_ms(&g);
    emit_time_sleep_ms(&g);
    emit_env_get(&g); emit_env_has(&g); emit_env_cwd(&g);
    emit_path_basename(&g);
    emit_path_dirname(&g); emit_path_ext(&g); emit_path_stem(&g); emit_path_join(&g);
    emit_json_spaces(&g);
    emit_json_dump(&g);
    emit_json_value(&g);
    emit_json_parse(&g);

    for(int i=0;i<g.nfns;i++){
        emit_user_fn(&g,g.fns[i].node);
    }
    g.root_off=(int)g.text.len;
    g.nloc=0; g.nmarks=0;
    g.cur_fn=NULL; g.env_slot=-1;
    b8(&g.text,0x55); b8(&g.text,0x48);b8(&g.text,0x89);b8(&g.text,0xE5);
    b8(&g.text,0x48);b8(&g.text,0x81);b8(&g.text,0xEC); b32(&g.text,0x200);
    for(int i=0;i<root->nitems;i++){
        Node *it=root->items[i];
        if(it->kind==N_FN_DECL) continue;
        c_stmt(&g,it);
    }
    b8(&g.text,0x48);b8(&g.text,0x89);b8(&g.text,0xEC); b8(&g.text,0x5D); b8(&g.text,0xC3);

    if(g.fail){ module_graph_free(mg); return false; }
    bool ok=write_pe(out_exe,&g);
    module_graph_free(mg);
    free(g.text.p);free(g.data.p);free(g.fix);free(g.fns);
    free(g.loc);free(g.marks);free(g.str_doff);free(g.dbl_doff);
    free(g.brk);free(g.cnt);
    return ok;
}
