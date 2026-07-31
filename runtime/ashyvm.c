/*
 * ashyvm — Ashy Binary Format VM
 * Executes .abf files compiled from .ashy source.
 *
 * Target: binary smaller than C hello world.
 * Strategy: minimal VM, no heap, static arrays, direct syscalls.
 *
 * Build: gcc -Os -o ashyvm ashyvm.c
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include "abf.h"

/* ── VM Limits ───────────────────────────────────────────────── */
#define VM_STACK    256
#define VM_ENV      256
#define VM_KEY       64
#define VM_VAL     4096
#define VM_FILE  131072
#define VM_LIST   65536
#define VM_CALLS     32   /* call stack depth */
#define VM_EACH      16   /* nested each loops */
#define VM_CAPS      64   /* capability table */
#define VM_CODE   65536   /* max code section */
#define VM_ST      8192   /* max string table */

static const char SEP = '\x1f';

/* ── Environment ─────────────────────────────────────────────── */
typedef struct { char k[VM_KEY]; char v[VM_VAL]; } Env;
static Env  g_env[VM_ENV];
static int  g_nenv;

static const char *env_get(const char *k) {
    for (int i = 0; i < g_nenv; i++)
        if (!strcmp(g_env[i].k, k)) return g_env[i].v;
    return NULL;
}
static void env_set(const char *k, const char *v) {
    for (int i = 0; i < g_nenv; i++)
        if (!strcmp(g_env[i].k, k)) { strncpy(g_env[i].v, v, VM_VAL-1); return; }
    if (g_nenv < VM_ENV) {
        strncpy(g_env[g_nenv].k, k, VM_KEY-1);
        strncpy(g_env[g_nenv].v, v, VM_VAL-1);
        g_nenv++;
    }
}

/* ── Value stack ─────────────────────────────────────────────── */
static char g_stk[VM_STACK][VM_VAL];
static int  g_sp = 0;

static void push(const char *v) {
    if (g_sp >= VM_STACK) { fputs("stack overflow\n", stderr); return; }
    strncpy(g_stk[g_sp++], v, VM_VAL-1);
    g_stk[g_sp-1][VM_VAL-1] = '\0';
}
static const char *pop(void) {
    if (g_sp <= 0) { fputs("stack underflow\n", stderr); return ""; }
    return g_stk[--g_sp];
}
static const char *peek(void) {
    if (g_sp <= 0) return "";
    return g_stk[g_sp-1];
}

/* ── String table ────────────────────────────────────────────── */
static char g_st[VM_ST];
static int  g_st_size;

static const char *st_get(uint16_t off) {
    if (off >= (uint16_t)g_st_size) return "";
    return g_st + off;
}

/* ── Code ────────────────────────────────────────────────────── */
static uint8_t g_code[VM_CODE];
static int     g_code_size;

/* ── Capability table ────────────────────────────────────────── */
typedef struct { uint16_t name_off; int code_off; } Cap;
static Cap g_caps[VM_CAPS];
static int g_ncaps;

static int cap_find(uint16_t name_off) {
    const char *name = st_get(name_off);
    for (int i = 0; i < g_ncaps; i++)
        if (!strcmp(st_get(g_caps[i].name_off), name)) return g_caps[i].code_off;
    return -1;
}
static int cap_find_str(const char *name) {
    for (int i = 0; i < g_ncaps; i++)
        if (!strcmp(st_get(g_caps[i].name_off), name)) return g_caps[i].code_off;
    return -1;
}

/* ── File I/O ────────────────────────────────────────────────── */
static char g_file_buf[VM_FILE];
static char *vm_read_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    size_t n = fread(g_file_buf, 1, VM_FILE-1, f);
    fclose(f);
    g_file_buf[n] = '\0';
    return g_file_buf;
}

/* ── List helpers ────────────────────────────────────────────── */
static int list_count(const char *s) {
    if (!s || !*s) return 0;
    int n = 1;
    for (const char *p = s; *p; p++) if (*p == SEP) n++;
    return n;
}
static const char *list_item(const char *s, int idx) {
    static char buf[VM_VAL];
    if (!s || !*s) { buf[0]='\0'; return buf; }
    int cur = 0;
    const char *p = s;
    while (cur < idx) {
        const char *nx = strchr(p, SEP);
        if (!nx) { buf[0]='\0'; return buf; }
        p = nx+1; cur++;
    }
    const char *end = strchr(p, SEP);
    size_t len = end ? (size_t)(end-p) : strlen(p);
    if (len >= VM_VAL) len = VM_VAL-1;
    memcpy(buf, p, len); buf[len] = '\0';
    return buf;
}

/* ── Builtins ────────────────────────────────────────────────── */
static int truthy(const char *v) { return v && *v && strcmp(v,"0"); }

static void vm_call_builtin(uint8_t bid, uint8_t argc) {
    /* collect args from stack (last pushed = last arg) */
    static char args[VM_STACK][VM_VAL];
    for (int i = argc-1; i >= 0; i--) {
        const char *v = pop();
        strncpy(args[i], v, VM_VAL-1);
        args[i][VM_VAL-1] = '\0';
    }
    static char out[VM_LIST];

    switch (bid) {
    case B_PRINT:
        for (int i = 0; i < argc; i++) {
            fputs(args[i], stdout);
            if (i < argc-1) fputc(' ', stdout);
        }
        fputc('\n', stdout);
        push("0");
        break;

    case B_SET:
        /* set: push args[0] literal — caller will STORE it */
        push(argc > 0 ? args[0] : "");
        break;

    case B_CONCAT: {
        out[0] = '\0';
        size_t pos = 0;
        for (int i = 0; i < argc; i++) {
            /* resolve env vars */
            const char *v = env_get(args[i]);
            if (!v) v = args[i];
            size_t len = strlen(v);
            if (pos + len < VM_LIST-1) { memcpy(out+pos, v, len); pos += len; }
        }
        out[pos] = '\0';
        push(out);
        break;
    }

    case B_SPLIT: {
        if (argc < 2) { push(""); break; }
        const char *str = args[0];
        const char *delim = args[1];
        if (!*delim) { push(str); break; }
        out[0] = '\0';
        size_t pos = 0;
        const char *p = str;
        size_t dlen = strlen(delim);
        while (*p) {
            const char *f = strstr(p, delim);
            size_t chunk = f ? (size_t)(f-p) : strlen(p);
            if (pos + chunk < VM_LIST-1) { memcpy(out+pos, p, chunk); pos += chunk; }
            if (!f) break;
            if (pos < VM_LIST-1) out[pos++] = SEP;
            p = f + dlen;
        }
        out[pos] = '\0';
        push(out);
        break;
    }

    case B_GET_ITEM: {
        if (argc < 2) { push(""); break; }
        int idx = atoi(args[1]);
        push(list_item(args[0], idx));
        break;
    }

    case B_LENGTH: {
        char buf[32];
        if (argc < 1) { push("0"); break; }
        const char *v = args[0];
        if (v && strchr(v, SEP)) snprintf(buf, sizeof buf, "%d", list_count(v));
        else snprintf(buf, sizeof buf, "%zu", v ? strlen(v) : 0);
        push(buf);
        break;
    }

    case B_COUNT: {
        char buf[32];
        snprintf(buf, sizeof buf, "%d", argc > 0 ? list_count(args[0]) : 0);
        push(buf);
        break;
    }

    case B_EQ:   push(argc>=2 && !strcmp(args[0],args[1]) ? "1" : "0"); break;
    case B_NEQ:  push(argc>=2 && strcmp(args[0],args[1])  ? "1" : "0"); break;
    case B_GT:   push(argc>=2 && atof(args[0])>atof(args[1]) ? "1":"0"); break;
    case B_LT:   push(argc>=2 && atof(args[0])<atof(args[1]) ? "1":"0"); break;
    case B_GTE:  push(argc>=2 && atof(args[0])>=atof(args[1])? "1":"0"); break;
    case B_LTE:  push(argc>=2 && atof(args[0])<=atof(args[1])? "1":"0"); break;
    case B_NOT:  push(argc>=1 && !truthy(args[0]) ? "1" : "0"); break;
    case B_AND:  push(argc>=2 && truthy(args[0]) && truthy(args[1]) ? "1":"0"); break;
    case B_OR:   push(argc>=2 && (truthy(args[0])||truthy(args[1])) ? "1":"0"); break;
    case B_IS_SET: push(argc>=1 && env_get(args[0]) ? "1":"0"); break;

    case B_ADD: { char b[64]; double r=atof(args[0])+atof(args[1]);
        if(r==(long long)r) snprintf(b,sizeof b,"%lld",(long long)r); else snprintf(b,sizeof b,"%g",r);
        push(b); break; }
    case B_SUB: { char b[64]; double r=atof(args[0])-atof(args[1]);
        if(r==(long long)r) snprintf(b,sizeof b,"%lld",(long long)r); else snprintf(b,sizeof b,"%g",r);
        push(b); break; }
    case B_MUL: { char b[64]; double r=atof(args[0])*atof(args[1]);
        if(r==(long long)r) snprintf(b,sizeof b,"%lld",(long long)r); else snprintf(b,sizeof b,"%g",r);
        push(b); break; }
    case B_DIV: { char b[64]; double dv=atof(args[1]);
        if(!dv){push("0");break;} double r=atof(args[0])/dv;
        if(r==(long long)r) snprintf(b,sizeof b,"%lld",(long long)r); else snprintf(b,sizeof b,"%g",r);
        push(b); break; }
    case B_MOD: { char b[64]; long long bv=atoll(args[1]);
        if(!bv){push("0");break;} snprintf(b,sizeof b,"%lld",atoll(args[0])%bv);
        push(b); break; }

    case B_CONTAINS: push(argc>=2 && strstr(args[0],args[1]) ? "1":"0"); break;
    case B_STARTS:   push(argc>=2 && !strncmp(args[0],args[1],strlen(args[1])) ? "1":"0"); break;
    case B_ENDS: {
        if (argc < 2) { push("0"); break; }
        size_t sl=strlen(args[0]), xl=strlen(args[1]);
        push(sl>=xl && !strcmp(args[0]+sl-xl,args[1]) ? "1":"0");
        break;
    }

    case B_TRIM: {
        if (argc < 1) { push(""); break; }
        static char buf[VM_VAL];
        strncpy(buf, args[0], VM_VAL-1);
        char *s = buf;
        while (*s==' '||*s=='\t'||*s=='\n'||*s=='\r') s++;
        char *e = s+strlen(s)-1;
        while (e>s && (*e==' '||*e=='\t'||*e=='\n'||*e=='\r')) *e--='\0';
        push(s);
        break;
    }

    case B_UPPER: {
        if (argc < 1) { push(""); break; }
        static char buf[VM_VAL];
        for (int i = 0; args[0][i] && i < VM_VAL-1; i++) buf[i]=(char)toupper((unsigned char)args[0][i]);
        buf[strlen(args[0])] = '\0';
        push(buf);
        break;
    }

    case B_LOWER: {
        if (argc < 1) { push(""); break; }
        static char buf[VM_VAL];
        for (int i = 0; args[0][i] && i < VM_VAL-1; i++) buf[i]=(char)tolower((unsigned char)args[0][i]);
        buf[strlen(args[0])] = '\0';
        push(buf);
        break;
    }

    case B_SUBSTR: {
        if (argc < 2) { push(""); break; }
        static char buf[VM_VAL];
        int start = atoi(args[1]);
        int take = (argc >= 3) ? atoi(args[2]) : -1;
        size_t slen = strlen(args[0]);
        if (start < 0 || (size_t)start >= slen) { push(""); break; }
        size_t avail = slen - (size_t)start;
        size_t n = (take < 0 || (size_t)take > avail) ? avail : (size_t)take;
        if (n >= VM_VAL) n = VM_VAL-1;
        memcpy(buf, args[0]+start, n); buf[n] = '\0';
        push(buf);
        break;
    }

    case B_REPLACE: {
        if (argc < 3) { push(argc>0?args[0]:""); break; }
        static char buf[VM_VAL];
        size_t pos=0, nlen=strlen(args[1]), rlen=strlen(args[2]);
        const char *p = args[0];
        if (!nlen) { push(args[0]); break; }
        while (*p && pos < VM_VAL-1) {
            const char *f = strstr(p, args[1]);
            if (!f) { size_t l=strlen(p); if(pos+l<VM_VAL){memcpy(buf+pos,p,l);pos+=l;} break; }
            size_t chunk=(size_t)(f-p);
            if(pos+chunk>=VM_VAL) break;
            memcpy(buf+pos,p,chunk); pos+=chunk;
            if(pos+rlen>=VM_VAL) break;
            memcpy(buf+pos,args[2],rlen); pos+=rlen;
            p=f+nlen;
        }
        buf[pos]='\0';
        push(buf);
        break;
    }

    case B_INDEX_OF: {
        if (argc < 2) { push("-1"); break; }
        const char *f = strstr(args[0], args[1]);
        char buf[32]; snprintf(buf, sizeof buf, "%d", f ? (int)(f-args[0]) : -1);
        push(buf);
        break;
    }

    case B_APPEND: {
        if (argc < 2) { push(argc>0?args[0]:""); break; }
        static char buf[VM_LIST];
        if (!*args[0]) snprintf(buf, VM_LIST, "%s", args[1]);
        else snprintf(buf, VM_LIST, "%s%c%s", args[0], SEP, args[1]);
        push(buf);
        break;
    }

    case B_JOIN: {
        if (argc < 2) { push(argc>0?args[0]:""); break; }
        static char buf[VM_LIST];
        size_t pos=0;
        const char *p=args[0];
        int first=1;
        size_t dlen=strlen(args[1]);
        while (*p) {
            const char *end=strchr(p,SEP);
            size_t len=end?(size_t)(end-p):strlen(p);
            if(!first&&pos+dlen<VM_LIST){memcpy(buf+pos,args[1],dlen);pos+=dlen;}
            if(pos+len<VM_LIST){memcpy(buf+pos,p,len);pos+=len;}
            first=0;
            if(!end) break;
            p=end+1;
        }
        buf[pos]='\0';
        push(buf);
        break;
    }

    case B_READ_FILE: {
        if (argc < 1) { push(""); break; }
        char *data = vm_read_file(args[0]);
        push(data ? data : "");
        break;
    }

    case B_WRITE_FILE: {
        if (argc >= 2) {
            FILE *f = fopen(args[0], "w");
            if (f) { fputs(args[1], f); fclose(f); }
        }
        push("0");
        break;
    }

    case B_SRCH_BRAINS: {
        /* Placeholder: returns empty — search_brains moves to Ashy layer */
        push("");
        break;
    }

    case B_LIST_DIR: {
        if (argc < 1) { push(""); break; }
        static char buf[VM_LIST];
        buf[0]='\0'; size_t pos=0;
        DIR *d = opendir(args[0]);
        if (!d) { push(""); break; }
        struct dirent *e; int first=1;
        while ((e=readdir(d))) {
            if (e->d_name[0]=='.') continue;
            static char full[512];
            snprintf(full,sizeof full,"%s/%s",args[0],e->d_name);
            if(!first&&pos<VM_LIST-1) buf[pos++]=SEP;
            size_t l=strlen(full);
            if(pos+l<VM_LIST-1){memcpy(buf+pos,full,l);pos+=l;}
            first=0;
        }
        closedir(d); buf[pos]='\0';
        push(buf);
        break;
    }

    case B_SEARCH_ATF: {
        if (argc < 2) { push(""); break; }
        char *data = vm_read_file(args[0]);
        if (!data) { push(""); break; }
        static char buf[VM_LIST];
        buf[0]='\0'; size_t pos=0; int first=1;
        char *line=data;
        while (*line) {
            char *eol=strchr(line,'\n'); if(eol)*eol='\0';
            int is_rec=!strncmp(line,"RECORD",6);
            if(!strcmp(args[1],"RECORD")) {
                if(is_rec) {
                    const char *sep=strstr(line," : ");
                    if(sep) {
                        const char *id=sep+3;
                        size_t il=strlen(id);
                        if(!first&&pos<VM_LIST-1) buf[pos++]=SEP;
                        if(pos+il<VM_LIST-1){memcpy(buf+pos,id,il);pos+=il;}
                        first=0;
                    }
                }
            } else if (strstr(line,args[1])) {
                size_t ll=strlen(line);
                if(!first&&pos<VM_LIST-1) buf[pos++]=SEP;
                if(pos+ll<VM_LIST-1){memcpy(buf+pos,line,ll);pos+=ll;}
                first=0;
            }
            if(!eol) break;
            line=eol+1;
        }
        buf[pos]='\0';
        push(buf);
        break;
    }

    case B_WRITE_ATF: {
        /* write_atf path id [field val ...] */
        if (argc < 2) { push("0"); break; }
        FILE *f = fopen(args[0], "a");
        if (f) {
            fprintf(f, "RECORD : %s\n", args[1]);
            for (int i = 2; i+1 < argc; i+=2)
                fprintf(f, "HAS : %s : %s\n", args[i], args[i+1]);
            fputc('\n', f);
            fclose(f);
        }
        push("0");
        break;
    }

    case B_CALL_CAP: {
        /* handled by OP_CALLC, but allow runtime call too */
        if (argc < 1) { push("0"); break; }
        int off = cap_find_str(args[0]);
        if (off < 0) { fprintf(stderr, "no cap: %s\n", args[0]); push("0"); break; }
        /* will run via the normal execution path — push offset as signal */
        /* For now: we just note this is a call — the VM loop handles it */
        push(args[0]); /* name on stack for caller to use */
        break;
    }

    default:
        fprintf(stderr, "unknown builtin 0x%02X\n", bid);
        push("");
    }
}

/* ── Execution frame ─────────────────────────────────────────── */
typedef struct { int pc; int sp_base; } Frame;
static Frame g_frames[VM_CALLS];
static int   g_nframes;

/* ── Each loop state ─────────────────────────────────────────── */
typedef struct {
    int loop_pc;       /* pc of EACH instruction */
    int done_pc;       /* pc after ECHD, for exit */
    const char *list;  /* pointer into env value */
    int idx;           /* current index */
    int count;         /* total count */
    uint16_t var_off;  /* string table offset for loop var name */
} EachState;
static EachState g_each[VM_EACH];
static int       g_neach;

/* ── Main execute loop ───────────────────────────────────────── */
static void vm_exec(int start_pc) {
    int pc = start_pc;
    while (pc < g_code_size) {
        uint8_t op = g_code[pc];
        switch (op) {
        case OP_HALT:
            return;

        case OP_RET:
            if (g_nframes > 0) {
                Frame fr = g_frames[--g_nframes];
                pc = fr.pc;
                /* restore stack pointer */
                g_sp = fr.sp_base;
                /* push return value (was on top of inner frame stack) */
                /* nothing to return for now */
            } else {
                return;
            }
            break;

        case OP_PUSH_S: {
            uint16_t off = abf_get16(g_code + pc + 1);
            push(st_get(off));
            pc += 3;
            break;
        }

        case OP_PUSH_V: {
            uint16_t off = abf_get16(g_code + pc + 1);
            const char *name = st_get(off);
            const char *val = env_get(name);
            push(val ? val : "");
            pc += 3;
            break;
        }

        case OP_STORE: {
            uint16_t off = abf_get16(g_code + pc + 1);
            const char *name = st_get(off);
            const char *val = peek();
            env_set(name, val);
            pc += 3;
            break;
        }

        case OP_CALL: {
            uint8_t bid   = g_code[pc + 1];
            uint8_t argc  = g_code[pc + 2];
            vm_call_builtin(bid, argc);
            pc += 3;
            break;
        }

        case OP_CALLC: {
            uint16_t name_off = abf_get16(g_code + pc + 1);
            int target = cap_find(name_off);
            if (target < 0) {
                fprintf(stderr, "capability not found: %s\n", st_get(name_off));
                pc += 3;
                break;
            }
            g_frames[g_nframes++] = (Frame){ .pc = pc + 3, .sp_base = g_sp };
            pc = target;
            break;
        }

        case OP_CAP: {
            /* capability entry point — skip the name, it's just metadata */
            pc += 3;
            break;
        }

        case OP_JMP: {
            int16_t off = abf_get16s(g_code + pc + 1);
            pc += 3 + off;
            break;
        }

        case OP_JZ: {
            int16_t off = abf_get16s(g_code + pc + 1);
            const char *v = pop();
            pc += 3;
            if (!truthy(v)) pc += off;
            break;
        }

        case OP_JNZ: {
            int16_t off = abf_get16s(g_code + pc + 1);
            const char *v = pop();
            pc += 3;
            if (truthy(v)) pc += off;
            break;
        }

        case OP_POP:
            pop();
            pc++;
            break;

        case OP_DUP:
            push(peek());
            pc++;
            break;

        case OP_EACH: {
            uint16_t list_off = abf_get16(g_code + pc + 1);
            uint16_t var_off  = abf_get16(g_code + pc + 3);
            const char *list_name = st_get(list_off);
            const char *list_val = env_get(list_name);
            if (!list_val || !*list_val) {
                /* skip to ECHD */
                int depth = 1;
                pc += 5;
                while (pc < g_code_size && depth > 0) {
                    uint8_t oop = g_code[pc];
                    if (oop == OP_EACH) { depth++; pc += 5; }
                    else if (oop == OP_ECHD) { depth--; if (depth==0) { pc += 3; break; } else pc += 3; }
                    else if (oop == OP_CALL || oop == OP_CALLC || oop == OP_JMP || oop == OP_JZ || oop == OP_JNZ || oop == OP_CAP || oop == OP_STORE || oop == OP_PUSH_S || oop == OP_PUSH_V) pc += 3;
                    else pc++;
                }
                break;
            }
            if (g_neach >= VM_EACH) { pc += 5; break; }
            g_each[g_neach] = (EachState){
                .loop_pc = pc,
                .list = list_val,
                .idx = 0,
                .count = list_count(list_val),
                .var_off = var_off
            };
            /* set first item */
            env_set(st_get(var_off), list_item(list_val, 0));
            g_neach++;
            pc += 5;
            break;
        }

        case OP_ECHD: {
            if (g_neach <= 0) { pc += 3; break; }
            EachState *es = &g_each[g_neach-1];
            es->idx++;
            if (es->idx < es->count) {
                env_set(st_get(es->var_off), list_item(es->list, es->idx));
                pc = es->loop_pc + 5; /* jump back to body start */
            } else {
                g_neach--;
                pc += 3;
            }
            break;
        }

        default:
            fprintf(stderr, "unknown op 0x%02X at pc=%d\n", op, pc);
            return;
        }
    }
}

/* ── Load ABF file ───────────────────────────────────────────── */
static uint8_t g_raw[VM_FILE];

static int load_abf(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open: %s\n", path); return -1; }
    size_t n = fread(g_raw, 1, VM_FILE-1, f);
    fclose(f);
    if (n < ABF_HEADER_SIZE) { fputs("abf too short\n", stderr); return -1; }
    if (g_raw[0]!=ABF_MAGIC0||g_raw[1]!=ABF_MAGIC1||g_raw[2]!=ABF_MAGIC2||g_raw[3]!=ABF_VERSION) {
        fputs("not an ABF file\n", stderr); return -1;
    }
    uint16_t st_size   = abf_get16(g_raw + 4);
    uint16_t code_size = abf_get16(g_raw + 6);
    if (ABF_HEADER_SIZE + st_size + code_size > n) { fputs("abf truncated\n", stderr); return -1; }
    /* string table */
    g_st_size = st_size;
    memcpy(g_st, g_raw + ABF_HEADER_SIZE, st_size);
    /* code */
    g_code_size = code_size;
    memcpy(g_code, g_raw + ABF_HEADER_SIZE + st_size, code_size);
    return 0;
}

/* Scan code for CAP entries to build capability table */
static void scan_caps(void) {
    g_ncaps = 0;
    for (int pc = 0; pc < g_code_size && g_ncaps < VM_CAPS; ) {
        uint8_t op = g_code[pc];
        if (op == OP_CAP) {
            uint16_t name_off = abf_get16(g_code + pc + 1);
            g_caps[g_ncaps++] = (Cap){ .name_off = name_off, .code_off = pc };
            pc += 3;
        } else if (op == OP_CALL || op == OP_CALLC || op == OP_JMP || op == OP_JZ ||
                   op == OP_JNZ || op == OP_STORE || op == OP_PUSH_S || op == OP_PUSH_V) {
            pc += 3;
        } else if (op == OP_EACH) {
            pc += 5;
        } else {
            pc++;
        }
    }
}

/* ── Builtin name→ID table (for AKF text bytecode) ──────────── */
typedef struct { const char *name; uint8_t id; } BEntry;
static const BEntry BUILTINS[] = {
    {"print",B_PRINT},{"set",B_SET},{"concat",B_CONCAT},{"split",B_SPLIT},
    {"get_item",B_GET_ITEM},{"length",B_LENGTH},{"count",B_COUNT},
    {"eq",B_EQ},{"neq",B_NEQ},{"gt",B_GT},{"lt",B_LT},{"gte",B_GTE},{"lte",B_LTE},
    {"not",B_NOT},{"and",B_AND},{"or",B_OR},{"is_set",B_IS_SET},
    {"add",B_ADD},{"sub",B_SUB},{"mul",B_MUL},{"div",B_DIV},{"mod",B_MOD},
    {"contains",B_CONTAINS},{"trim",B_TRIM},{"upper",B_UPPER},{"lower",B_LOWER},
    {"substr",B_SUBSTR},{"replace",B_REPLACE},{"index_of",B_INDEX_OF},
    {"starts_with",B_STARTS},{"ends_with",B_ENDS},{"append",B_APPEND},{"join",B_JOIN},
    {"read_file",B_READ_FILE},{"write_file",B_WRITE_FILE},{"search_brains",B_SRCH_BRAINS},
    {"list_dir",B_LIST_DIR},{"search_atf",B_SEARCH_ATF},{"write_atf",B_WRITE_ATF},
    {"call_cap",B_CALL_CAP},
    {NULL,0}
};

/* Forward declarations for AKF */
static void akf_exec(int start);
static void akf_exec_block(int start, int end);

/* ── AKF (text bytecode) interpreter ─────────────────────────── */
/* AKF is the text-based format ashyc.ashy generates.             */
/* Format: OP:arg1:arg2 one per line. Structured blocks (no jumps)*/

#define AKF_MAX_LINES 4096
#define AKF_MAX_ARG    512

typedef struct {
    char op[16];
    char a1[AKF_MAX_ARG];
    char a2[AKF_MAX_ARG];
    int  match; /* for IF/EACH: index of matching ENDIF/ENDEACH */
} AkfInstr;

static AkfInstr g_akf[AKF_MAX_LINES];
static int       g_akf_n;

/* AKF capability table (separate from ABF caps) */
typedef struct { char name[VM_KEY]; int line; } AkfCap;
static AkfCap g_akf_caps[VM_CAPS];
static int     g_akf_ncaps;

static int akf_cap_find(const char *name) {
    for (int i = 0; i < g_akf_ncaps; i++)
        if (!strcmp(g_akf_caps[i].name, name)) return g_akf_caps[i].line;
    return -1;
}

static int load_akf(const char *path) {
    char *src = vm_read_file(path);
    if (!src) { fprintf(stderr, "cannot read: %s\n", path); return -1; }

    g_akf_n = 0;
    g_akf_ncaps = 0;

    char *line = src;
    while (*line && g_akf_n < AKF_MAX_LINES) {
        char *eol = strchr(line, '\n');
        if (eol) *eol = '\0';

        /* strip leading whitespace */
        char *L = line;
        while (*L == ' ' || *L == '\t') L++;

        if (*L && *L != '#') {
            AkfInstr *ins = &g_akf[g_akf_n];
            ins->match = -1;

            /* parse OP:arg1:arg2 */
            char *p1 = strchr(L, ':');
            if (p1) {
                size_t olen = (size_t)(p1-L);
                if (olen >= 16) olen = 15;
                memcpy(ins->op, L, olen); ins->op[olen] = '\0';
                char *p2 = strchr(p1+1, ':');
                if (p2) {
                    size_t a1len = (size_t)(p2-(p1+1));
                    if (a1len >= AKF_MAX_ARG) a1len = AKF_MAX_ARG-1;
                    memcpy(ins->a1, p1+1, a1len); ins->a1[a1len] = '\0';
                    strncpy(ins->a2, p2+1, AKF_MAX_ARG-1);
                } else {
                    strncpy(ins->a1, p1+1, AKF_MAX_ARG-1);
                    ins->a2[0] = '\0';
                }
            } else {
                strncpy(ins->op, L, 15);
                ins->a1[0] = ins->a2[0] = '\0';
            }

            /* build cap table */
            if (!strcmp(ins->op, "CAP") && *ins->a1 && g_akf_ncaps < VM_CAPS) {
                strncpy(g_akf_caps[g_akf_ncaps].name, ins->a1, VM_KEY-1);
                g_akf_caps[g_akf_ncaps].line = g_akf_n;
                g_akf_ncaps++;
            }

            g_akf_n++;
        }

        if (!eol) break;
        line = eol + 1;
    }

    /* resolve block matching (IF→ENDIF, EACH→ENDEACH) */
    int stack[64]; int sp = 0;
    for (int i = 0; i < g_akf_n; i++) {
        const char *op = g_akf[i].op;
        if (!strcmp(op,"IF")||!strcmp(op,"IFNOT")||!strcmp(op,"EACH")) {
            if (sp < 64) stack[sp++] = i;
        } else if (!strcmp(op,"ENDIF")||!strcmp(op,"ENDEACH")) {
            if (sp > 0) {
                int open = stack[--sp];
                g_akf[open].match = i;
                g_akf[i].match   = open;
            }
        }
    }
    return 0;
}

/* AKF execution — forward declaration needed */
static void akf_exec(int start);

static void akf_call_cap(const char *name) {
    int line = akf_cap_find(name);
    if (line < 0) { fprintf(stderr, "akf: cap not found: %s\n", name); return; }
    akf_exec(line);
}

/* Builtin lookup by name for AKF */
static uint8_t akf_builtin_id(const char *name) {
    for (int i = 0; BUILTINS[i].name; i++)
        if (!strcmp(BUILTINS[i].name, name)) return BUILTINS[i].id;
    return 0xFF;
}

static void akf_exec(int start) {
    int i = start + 1; /* skip the CAP line itself */
    while (i < g_akf_n) {
        AkfInstr *ins = &g_akf[i];
        const char *op = ins->op;

        if (!strcmp(op,"RET") || !strcmp(op,"HALT")) return;

        if (!strcmp(op,"CAP")) return; /* reached next cap = done */

        if (!strcmp(op,"PUSHS")) {
            push(ins->a1);
            i++; continue;
        }
        if (!strcmp(op,"PUSHV")) {
            const char *v = env_get(ins->a1);
            push(v ? v : ins->a1);  /* resolve: env-val or literal */
            i++; continue;
        }
        if (!strcmp(op,"STORE")) {
            env_set(ins->a1, peek());
            i++; continue;
        }
        if (!strcmp(op,"POP")) {
            pop();
            i++; continue;
        }
        if (!strcmp(op,"CALL")) {
            uint8_t bid = akf_builtin_id(ins->a1);
            uint8_t argc = (uint8_t)atoi(ins->a2);
            if (bid != 0xFF) vm_call_builtin(bid, argc);
            else { fprintf(stderr, "akf: unknown builtin: %s\n", ins->a1); push(""); }
            i++; continue;
        }
        if (!strcmp(op,"CALLC")) {
            akf_call_cap(ins->a1);
            i++; continue;
        }
        if (!strcmp(op,"IF")) {
            const char *v = env_get(ins->a1);
            if (!truthy(v)) {
                /* skip to ENDIF */
                i = (ins->match >= 0) ? ins->match + 1 : i + 1;
            } else {
                i++;
            }
            continue;
        }
        if (!strcmp(op,"IFNOT")) {
            const char *v = env_get(ins->a1);
            if (truthy(v)) {
                i = (ins->match >= 0) ? ins->match + 1 : i + 1;
            } else {
                i++;
            }
            continue;
        }
        if (!strcmp(op,"ENDIF")) { i++; continue; }

        if (!strcmp(op,"EACH")) {
            const char *list_val = env_get(ins->a1);
            if (!list_val || !*list_val) {
                i = (ins->match >= 0) ? ins->match + 1 : i + 1;
                continue;
            }
            int end_line = (ins->match >= 0) ? ins->match : g_akf_n;
            int count = list_count(list_val);
            for (int idx = 0; idx < count; idx++) {
                env_set(ins->a2, list_item(list_val, idx));
                akf_exec_block(i + 1, end_line);
            }
            i = end_line + 1;
            continue;
        }
        if (!strcmp(op,"ENDEACH")) { i++; continue; }

        /* unknown */
        i++;
    }
}

/* Execute AKF instructions from start to end (exclusive) */
static void akf_exec_block(int start, int end) {
    int save_sp = g_sp;
    for (int i = start; i < end && i < g_akf_n; ) {
        AkfInstr *ins = &g_akf[i];
        const char *op = ins->op;

        if (!strcmp(op,"RET")||!strcmp(op,"HALT")||!strcmp(op,"CAP")) break;
        if (!strcmp(op,"ENDEACH")||!strcmp(op,"ENDIF")) break;

        if (!strcmp(op,"PUSHS"))  { push(ins->a1); i++; continue; }
        if (!strcmp(op,"PUSHV"))  { const char*v=env_get(ins->a1); push(v?v:ins->a1); i++; continue; }  /* resolve: env-val or literal */
        if (!strcmp(op,"STORE"))  { env_set(ins->a1, peek()); i++; continue; }
        if (!strcmp(op,"POP"))    { pop(); i++; continue; }
        if (!strcmp(op,"CALL"))   {
            uint8_t bid=akf_builtin_id(ins->a1); uint8_t argc=(uint8_t)atoi(ins->a2);
            if(bid!=0xFF) vm_call_builtin(bid,argc); else push("");
            i++; continue;
        }
        if (!strcmp(op,"CALLC"))  { akf_call_cap(ins->a1); i++; continue; }
        if (!strcmp(op,"IF")) {
            const char *v=env_get(ins->a1);
            if (!truthy(v)) { i=(ins->match>=0)?ins->match+1:i+1; }
            else {
                int blk_end=(ins->match>=0)?ins->match:end;
                akf_exec_block(i+1, blk_end); i=blk_end+1;
            }
            continue;
        }
        if (!strcmp(op,"IFNOT")) {
            const char *v=env_get(ins->a1);
            if (truthy(v)) { i=(ins->match>=0)?ins->match+1:i+1; }
            else {
                int blk_end=(ins->match>=0)?ins->match:end;
                akf_exec_block(i+1,blk_end); i=blk_end+1;
            }
            continue;
        }
        if (!strcmp(op,"ENDIF"))  { i++; continue; }
        if (!strcmp(op,"EACH")) {
            const char *lv=env_get(ins->a1);
            int blk_end=(ins->match>=0)?ins->match:end;
            if (lv&&*lv) {
                int cnt=list_count(lv);
                for(int idx=0;idx<cnt;idx++){
                    env_set(ins->a2,list_item(lv,idx));
                    akf_exec_block(i+1,blk_end);
                }
            }
            i=blk_end+1; continue;
        }
        if (!strcmp(op,"ENDEACH")) { i++; continue; }
        i++;
    }
    (void)save_sp;
}

/* ── HTTP server builtin (minimal, single-threaded) ─────────── */
#include <sys/socket.h>
#include <netinet/in.h>

static void b_http_serve_vm(int argc, char argv[][VM_VAL]) {
    int port = (argc >= 1) ? atoi(argv[0]) : 8080;
    const char *handler_cap = (argc >= 2) ? argv[1] : "handle_request";

    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) { fputs("socket failed\n", stderr); push("0"); return; }
    int yes = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(srv, (struct sockaddr*)&addr, sizeof addr) < 0) {
        fputs("bind failed\n", stderr); close(srv); push("0"); return;
    }
    listen(srv, 16);
    fprintf(stderr, "ashyvm http server on port %d\n", port);

    static char req_buf[65536];
    for (;;) {
        int conn = accept(srv, NULL, NULL);
        if (conn < 0) continue;

        ssize_t n = recv(conn, req_buf, sizeof req_buf - 1, 0);
        if (n <= 0) { close(conn); continue; }
        req_buf[n] = '\0';

        /* parse method, path */
        static char method[16], path[256], body[4096];
        method[0] = path[0] = body[0] = '\0';
        sscanf(req_buf, "%15s %255s", method, path);

        /* find body after \r\n\r\n */
        const char *b = strstr(req_buf, "\r\n\r\n");
        if (b) strncpy(body, b+4, sizeof body - 1);

        /* set env vars for handler */
        env_set("http_method", method);
        env_set("http_path",   path);
        env_set("http_body",   body);
        env_set("http_status", "200");
        env_set("http_content_type", "text/html; charset=utf-8");
        env_set("http_response_body", "");

        /* call handler capability */
        int cap_line = akf_cap_find(handler_cap);
        if (cap_line >= 0) {
            akf_exec(cap_line);
        } else {
            /* try ABF cap */
            int off = cap_find_str(handler_cap);
            if (off >= 0) vm_exec(off);
        }

        /* build HTTP response */
        const char *status = env_get("http_status");
        const char *ctype  = env_get("http_content_type");
        const char *rbody  = env_get("http_response_body");
        if (!status) status = "200";
        if (!ctype)  ctype  = "text/html; charset=utf-8";
        if (!rbody)  rbody  = "";

        static char resp[131072];
        int rlen = snprintf(resp, sizeof resp,
            "HTTP/1.1 %s OK\r\n"
            "Content-Type: %s\r\n"
            "Content-Length: %zu\r\n"
            "Connection: close\r\n"
            "\r\n"
            "%s",
            status, ctype, strlen(rbody), rbody);
        send(conn, resp, (size_t)rlen, 0);
        close(conn);
    }
    close(srv);
    push("0");
}

/* ── main ────────────────────────────────────────────────────── */
int main(int argc, char **argv) {
    if (argc < 2) {
        fputs("usage: ashyvm <file.abf|file.akf> [goal <cap>] [k=v ...]\n", stderr);
        return 1;
    }

    /* magic constants */
    env_set("SPACE",   " ");
    env_set("EMPTY",   "");
    env_set("PIPE",    "|");
    env_set("COLON",   ":");
    env_set("NEWLINE", "\n");
    env_set("TAB",     "\t");
    env_set("COMMA",   ",");
    env_set("UNIT",    "\x1f");
    env_set("DOT",     ".");
    env_set("SLASH",   "/");
    env_set("ARROW",   "=>");
    env_set("HASH",    "#");
    env_set("STAR",    "*");
    env_set("BANG",    "!");
    env_set("AMP",     "&");
    env_set("SEMI",    ";");

    /* user args */
    const char *goal = NULL;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "goal") && i+1 < argc) { goal = argv[++i]; }
        else if (strchr(argv[i], '=')) {
            char *eq = strchr(argv[i], '=');
            *eq = '\0'; env_set(argv[i], eq+1); *eq = '=';
        }
    }

    /* detect file type by extension */
    const char *path = argv[1];
    size_t plen = strlen(path);
    int is_akf = (plen > 4 && !strcmp(path + plen - 4, ".akf"));

    if (is_akf) {
        if (load_akf(path) < 0) return 1;
        int start = 0;
        if (goal) {
            start = akf_cap_find(goal);
            if (start < 0) { fprintf(stderr, "capability not found: %s\n", goal); return 1; }
        } else if (g_akf_ncaps > 0) {
            start = g_akf_caps[0].line;
        }
        akf_exec(start);
    } else {
        if (load_abf(path) < 0) return 1;
        scan_caps();
        int start_pc = 0;
        if (goal) {
            start_pc = cap_find_str(goal);
            if (start_pc < 0) { fprintf(stderr, "capability not found: %s\n", goal); return 1; }
        } else if (g_ncaps > 0) {
            start_pc = g_caps[0].code_off;
        }
        vm_exec(start_pc);
    }
    return 0;
}
