/*
 * ashyc — Ashy Compiler
 * Compiles .ashy source → .abf (Ashy Binary Format)
 *
 * This is the first Ashy compiler. Written in C now.
 * Goal: rewrite ashyc in Ashy itself (self-hosting).
 *
 * Build: gcc -Os -o ashyc ashyc.c
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "abf.h"

/* ── Limits ───────────────────────────────────────────────────── */
#define MAX_LINES    4096
#define MAX_LINE_LEN  512
#define MAX_ARGS       32
#define MAX_ST        8192
#define MAX_CODE     65536
#define MAX_PATCH     256   /* pending jump patches */

/* ── Source lines ─────────────────────────────────────────────── */
static char g_lines[MAX_LINES][MAX_LINE_LEN];
static int  g_nlines;

static void load_source(const char *src) {
    g_nlines = 0;
    const char *p = src;
    while (*p && g_nlines < MAX_LINES) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol-p) : strlen(p);
        if (len >= MAX_LINE_LEN) len = MAX_LINE_LEN-1;
        memcpy(g_lines[g_nlines], p, len);
        g_lines[g_nlines][len] = '\0';
        g_nlines++;
        if (!eol) break;
        p = eol+1;
    }
}

/* ── String table ─────────────────────────────────────────────── */
static char  g_st[MAX_ST];
static int   g_st_len;

/* Intern a string; return offset */
static uint16_t st_intern(const char *s) {
    /* check existing */
    int i = 0;
    while (i < g_st_len) {
        if (!strcmp(g_st+i, s)) return (uint16_t)i;
        i += (int)strlen(g_st+i) + 1;
    }
    /* add new */
    size_t len = strlen(s);
    if (g_st_len + (int)len + 1 >= MAX_ST) {
        fprintf(stderr, "string table overflow\n"); exit(1);
    }
    uint16_t off = (uint16_t)g_st_len;
    memcpy(g_st + g_st_len, s, len+1);
    g_st_len += (int)len + 1;
    return off;
}

/* Pre-intern magic constants */
static void st_init_magic(void) {
    st_intern("SPACE");
    st_intern("EMPTY");
    st_intern("PIPE");
    st_intern("COLON");
    st_intern("NEWLINE");
    st_intern("TAB");
    st_intern("COMMA");
    st_intern("UNIT");
}

/* ── Code buffer ──────────────────────────────────────────────── */
static uint8_t g_code[MAX_CODE];
static int     g_cp;   /* code pointer */

static void emit1(uint8_t b)                { g_code[g_cp++] = b; }
static void emit2(uint8_t a, uint8_t b)    { g_code[g_cp++]=a; g_code[g_cp++]=b; }
static void emit16(uint16_t v)              { abf_put16(g_code+g_cp, v); g_cp+=2; }
static void emit16s(int16_t v)             { abf_put16(g_code+g_cp, (uint16_t)v); g_cp+=2; }

/* Emit OP_PUSH_S */
static void emit_push_s(const char *s) {
    emit1(OP_PUSH_S); emit16(st_intern(s));
}
/* Emit OP_PUSH_V */
static void emit_push_v(const char *s) {
    emit1(OP_PUSH_V); emit16(st_intern(s));
}
/* Emit OP_STORE */
static void emit_store(const char *name) {
    emit1(OP_STORE); emit16(st_intern(name));
}
/* Emit OP_CALL */
static void emit_call(uint8_t bid, uint8_t argc) {
    emit1(OP_CALL); emit1(bid); emit1(argc);
}
/* Emit OP_CAP */
static void emit_cap(const char *name) {
    emit1(OP_CAP); emit16(st_intern(name));
}

/* ── Builtin lookup ───────────────────────────────────────────── */
typedef struct { const char *name; uint8_t id; } BEntry;
static const BEntry BUILTINS[] = {
    {"print",          B_PRINT},
    {"set",            B_SET},
    {"concat",         B_CONCAT},
    {"split",          B_SPLIT},
    {"get_item",       B_GET_ITEM},
    {"length",         B_LENGTH},
    {"count",          B_COUNT},
    {"eq",             B_EQ},
    {"neq",            B_NEQ},
    {"gt",             B_GT},
    {"lt",             B_LT},
    {"gte",            B_GTE},
    {"lte",            B_LTE},
    {"not",            B_NOT},
    {"and",            B_AND},
    {"or",             B_OR},
    {"is_set",         B_IS_SET},
    {"add",            B_ADD},
    {"sub",            B_SUB},
    {"mul",            B_MUL},
    {"div",            B_DIV},
    {"mod",            B_MOD},
    {"contains",       B_CONTAINS},
    {"trim",           B_TRIM},
    {"upper",          B_UPPER},
    {"lower",          B_LOWER},
    {"substr",         B_SUBSTR},
    {"replace",        B_REPLACE},
    {"index_of",       B_INDEX_OF},
    {"starts_with",    B_STARTS},
    {"ends_with",      B_ENDS},
    {"append",         B_APPEND},
    {"join",           B_JOIN},
    {"read_file",      B_READ_FILE},
    {"write_file",     B_WRITE_FILE},
    {"search_brains",  B_SRCH_BRAINS},
    {"list_dir",       B_LIST_DIR},
    {"search_atf",     B_SEARCH_ATF},
    {"write_atf",      B_WRITE_ATF},
    {"call_cap",       B_CALL_CAP},
    {NULL, 0}
};

static int builtin_id(const char *name, uint8_t *id_out) {
    for (int i = 0; BUILTINS[i].name; i++) {
        if (!strcmp(BUILTINS[i].name, name)) { *id_out = BUILTINS[i].id; return 1; }
    }
    return 0;
}

/* ── Tokenizer ────────────────────────────────────────────────── */
static char g_toks[MAX_ARGS][MAX_LINE_LEN];
static int  g_ntoks;

static int tokenize(const char *line) {
    g_ntoks = 0;
    const char *p = line;
    while (*p==' '||*p=='\t') p++;
    while (*p && *p!='#' && g_ntoks < MAX_ARGS) {
        if (*p=='"') {
            p++;
            char *d = g_toks[g_ntoks++];
            int n = 0;
            while (*p && *p!='"' && n < MAX_LINE_LEN-1) *d++ = *p++, n++;
            *d = '\0';
            if (*p=='"') p++;
        } else {
            char *d = g_toks[g_ntoks++];
            int n = 0;
            while (*p && *p!=' ' && *p!='\t' && n < MAX_LINE_LEN-1) *d++ = *p++, n++;
            *d = '\0';
        }
        while (*p==' '||*p=='\t') p++;
    }
    return g_ntoks;
}

/* ── Jump patch table ─────────────────────────────────────────── */
typedef struct { int patch_at; int target; } Patch;
static Patch g_patches[MAX_PATCH];
static int   g_npatches;

static void patch_add(int at, int target) {
    g_patches[g_npatches++] = (Patch){at, target};
}
static void patches_apply(void) {
    for (int i = 0; i < g_npatches; i++) {
        int16_t off = (int16_t)(g_patches[i].target - (g_patches[i].patch_at + 2));
        abf_put16(g_code + g_patches[i].patch_at, (uint16_t)off);
    }
    g_npatches = 0;
}

/* ── Block stack (for if/each nesting) ───────────────────────── */
#define BLKTYPE_IF   1
#define BLKTYPE_EACH 2
typedef struct {
    uint8_t type;
    int jz_patch;    /* for IF: position of JZ operand to patch */
    int loop_back;   /* for EACH: pc to loop back to */
    int echd_patch;  /* for EACH: position of ECHD operand to patch */
    uint16_t list_str;
    uint16_t var_str;
} Block;
static Block g_blk[64];
static int   g_nblk;

/* ── Compile a procedure body ─────────────────────────────────── */
static void compile_proc(int start_line, int end_line) {
    for (int li = start_line; li < end_line; li++) {
        const char *L = g_lines[li];
        /* strip indent */
        const char *p = L;
        while (*p==' '||*p=='\t') p++;
        if (!*p || *p=='#') continue;

        /* call <cmd> [args...] [=>dst] */
        if (!strncmp(p, "call ", 5)) {
            tokenize(p+5);
            if (g_ntoks == 0) continue;

            /* find =>dst */
            const char *dst = NULL;
            int arg_end = g_ntoks;
            for (int t = 0; t < g_ntoks; t++) {
                if (g_toks[t][0]=='=' && g_toks[t][1]=='>') {
                    dst = g_toks[t]+2;
                    arg_end = t;
                    break;
                }
            }
            const char *cmd = g_toks[0];
            int real_argc = arg_end - 1; /* exclude cmd */

            /* special: call_cap → OP_CALLC */
            if (!strcmp(cmd, "call_cap")) {
                if (real_argc >= 1) {
                    emit1(OP_CALLC); emit16(st_intern(g_toks[1]));
                }
                continue;
            }

            /* push args in order */
            for (int t = 1; t <= real_argc; t++) {
                /* resolve: if it's an env variable reference, use PUSH_V */
                /* heuristic: if it looks like a variable (lowercase, underscore) use PUSH_V */
                /* Actually for correctness: set stores literals, concat/others resolve */
                /* For compiler: we push all as string literals — VM resolves via env in builtins */
                emit_push_s(g_toks[t]);
            }

            uint8_t bid = 0;
            if (builtin_id(cmd, &bid)) {
                emit_call(bid, (uint8_t)real_argc);
            } else {
                /* unknown: try as capability call */
                emit1(OP_CALLC); emit16(st_intern(cmd));
                continue; /* no result to store */
            }

            if (dst) {
                emit_store(dst);
            } else {
                emit1(OP_POP); /* discard return value */
            }
            continue;
        }

        /* each <listvar> do <itemvar> */
        if (!strncmp(p, "each ", 5)) {
            tokenize(p+5);
            const char *list_var = (g_ntoks > 0) ? g_toks[0] : "";
            const char *item_var = "";
            for (int t = 1; t < g_ntoks; t++) {
                if (!strcmp(g_toks[t],"do") && t+1 < g_ntoks) {
                    item_var = g_toks[t+1]; break;
                }
            }
            int loop_pc = g_cp;
            emit1(OP_EACH);
            emit16(st_intern(list_var));
            emit16(st_intern(item_var));
            /* push block */
            g_blk[g_nblk++] = (Block){
                .type = BLKTYPE_EACH,
                .loop_back = loop_pc,
                .echd_patch = -1,
            };
            continue;
        }

        /* if <cond> / if not <cond> */
        if (!strncmp(p, "if ", 3)) {
            const char *cond = p+3;
            while (*cond==' '||*cond=='\t') cond++;
            int negate = 0;
            if (!strncmp(cond,"not ",4)) { negate=1; cond+=4; }
            /* strip trailing whitespace */
            char cvar[MAX_LINE_LEN];
            strncpy(cvar, cond, MAX_LINE_LEN-1); cvar[MAX_LINE_LEN-1]='\0';
            char *e = cvar+strlen(cvar)-1;
            while (e>cvar&&(*e==' '||*e=='\t'||*e=='\n')) *e--='\0';
            /* push condition */
            emit_push_s(cvar);
            /* emit conditional jump */
            int jz_at;
            if (negate) {
                emit1(OP_JNZ); jz_at = g_cp; emit16(0);
            } else {
                emit1(OP_JZ); jz_at = g_cp; emit16(0);
            }
            g_blk[g_nblk++] = (Block){ .type=BLKTYPE_IF, .jz_patch=jz_at };
            continue;
        }

        /* end */
        if (!strcmp(p, "end")) {
            if (g_nblk == 0) continue;
            Block blk = g_blk[--g_nblk];
            if (blk.type == BLKTYPE_IF) {
                /* patch the JZ to here */
                int16_t off = (int16_t)(g_cp - (blk.jz_patch + 2));
                abf_put16(g_code + blk.jz_patch, (uint16_t)off);
            } else if (blk.type == BLKTYPE_EACH) {
                /* emit ECHD with jump back */
                emit1(OP_ECHD);
                int16_t off = (int16_t)(blk.loop_back - (g_cp + 2));
                emit16s(off);
            }
            continue;
        }

        /* skip other structural lines */
    }
}

/* ── Compile entire source ────────────────────────────────────── */
static void compile(void) {
    for (int li = 0; li < g_nlines; li++) {
        const char *L = g_lines[li];
        const char *p = L;
        while (*p==' '||*p=='\t') p++;

        if (!strncmp(p, "capability ", 11)) {
            const char *name = p+11;
            while (*name==' ') name++;
            /* strip trailing whitespace */
            char cname[MAX_LINE_LEN];
            strncpy(cname, name, MAX_LINE_LEN-1); cname[MAX_LINE_LEN-1]='\0';
            char *e = cname+strlen(cname)-1;
            while (e>cname&&(*e==' '||*e=='\t'||*e=='\n')) *e--='\0';

            emit_cap(cname);

            /* find procedure line */
            int proc_line = li+1;
            while (proc_line < g_nlines) {
                const char *PL = g_lines[proc_line];
                const char *pp = PL; while (*pp==' '||*pp=='\t') pp++;
                if (!strncmp(pp,"procedure",9)) break;
                proc_line++;
            }

            /* find end of this capability */
            int cap_end = proc_line+1;
            while (cap_end < g_nlines) {
                const char *CL = g_lines[cap_end];
                const char *pp = CL; while (*pp==' '||*pp=='\t') pp++;
                if (!strncmp(pp,"capability ",11)) break;
                if (!strncmp(pp,"brain ",6)) break;
                cap_end++;
            }

            compile_proc(proc_line+1, cap_end);
            emit1(OP_RET);
            li = cap_end-1; /* outer loop will increment */
        }
    }
    emit1(OP_HALT);
}

/* ── Write ABF file ───────────────────────────────────────────── */
static int write_abf(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); return -1; }
    /* header */
    uint8_t hdr[ABF_HEADER_SIZE];
    hdr[0]=ABF_MAGIC0; hdr[1]=ABF_MAGIC1; hdr[2]=ABF_MAGIC2; hdr[3]=ABF_VERSION;
    abf_put16(hdr+4, (uint16_t)g_st_len);
    abf_put16(hdr+6, (uint16_t)g_cp);
    fwrite(hdr, 1, ABF_HEADER_SIZE, f);
    fwrite(g_st, 1, (size_t)g_st_len, f);
    fwrite(g_code, 1, (size_t)g_cp, f);
    fclose(f);
    return 0;
}

/* ── Read entire file ─────────────────────────────────────────── */
static char g_src[1024*1024];
static char *read_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    size_t n = fread(g_src, 1, sizeof g_src - 1, f);
    fclose(f);
    g_src[n] = '\0';
    return g_src;
}

/* ── main ─────────────────────────────────────────────────────── */
int main(int argc, char **argv) {
    if (argc < 2) {
        fputs("usage: ashyc <input.ashy> [output.abf]\n", stderr);
        return 1;
    }

    const char *in_path = argv[1];
    char out_path[512];
    if (argc >= 3) {
        strncpy(out_path, argv[2], sizeof out_path-1);
    } else {
        /* replace .ashy with .abf */
        strncpy(out_path, in_path, sizeof out_path-1);
        size_t len = strlen(out_path);
        if (len > 5 && !strcmp(out_path+len-5, ".ashy"))
            strcpy(out_path+len-5, ".abf");
        else
            strcat(out_path, ".abf");
    }

    char *src = read_file(in_path);
    if (!src) { fprintf(stderr, "cannot read: %s\n", in_path); return 1; }

    st_init_magic();
    load_source(src);
    compile();

    if (write_abf(out_path) < 0) return 1;

    printf("compiled %s → %s (%d bytes)\n", in_path, out_path, ABF_HEADER_SIZE + g_st_len + g_cp);
    return 0;
}
