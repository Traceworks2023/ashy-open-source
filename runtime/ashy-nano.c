/*
 * ashy-nano — Minimal Ashy interpreter
 * Target: binary smaller than equivalent C program
 * Strategy: no heap, static arrays only, direct syscalls
 * Builtins: only what cannot be expressed in Ashy itself
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>

/* ── Limits ─────────────────────────────────────────────────── */
#define MAX_ENV      256
#define MAX_KEY       64
#define MAX_VAL     4096
#define MAX_CAPS      64
#define MAX_ARGS      32
#define MAX_LIST   65536   /* \x1f-separated list buffer */
#define MAX_FILE  262144   /* file read buffer */
#define MAX_STACK     64   /* call stack depth */
#define MAX_LINES   8192
#define MAX_LINE_LEN 512

static const char SEP = '\x1f';

/* ── Environment ─────────────────────────────────────────────── */
typedef struct { char k[MAX_KEY]; char v[MAX_VAL]; } Slot;
static Slot g_env[MAX_ENV];
static int  g_nenv = 0;

static const char *env_get(const char *k) {
    for (int i = 0; i < g_nenv; i++)
        if (!strcmp(g_env[i].k, k)) return g_env[i].v;
    return NULL;
}
static void env_set(const char *k, const char *v) {
    for (int i = 0; i < g_nenv; i++)
        if (!strcmp(g_env[i].k, k)) { strncpy(g_env[i].v, v, MAX_VAL-1); return; }
    if (g_nenv < MAX_ENV) {
        strncpy(g_env[g_nenv].k, k, MAX_KEY-1);
        strncpy(g_env[g_nenv].v, v, MAX_VAL-1);
        g_nenv++;
    }
}

/* Magic constants — always available in env */
static void env_init_magic(void) {
    env_set("SPACE",   " ");
    env_set("EMPTY",   "");
    env_set("PIPE",    "|");
    env_set("COLON",   ":");
    env_set("NEWLINE", "\n");
    env_set("TAB",     "\t");
    env_set("COMMA",   ",");
    env_set("DOT",     ".");
    env_set("SLASH",   "/");
    env_set("UNIT",    "\x1f");
    env_set("ARROW",   "=>");
    env_set("HASH",    "#");
    env_set("STAR",    "*");
    env_set("BANG",    "!");
    env_set("AMP",     "&");
    env_set("AT",      "@");
    env_set("SEMI",    ";");
    env_set("LBRACE",  "{");
    env_set("RBRACE",  "}");
    env_set("LPAREN",  "(");
    env_set("RPAREN",  ")");
}

/* Resolve token: if it's an env var return its value, else literal */
static const char *resolve(const char *tok) {
    const char *v = env_get(tok);
    return v ? v : tok;
}

/* ── File store ──────────────────────────────────────────────── */
static char g_file_buf[MAX_FILE];

static char *read_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    size_t n = fread(g_file_buf, 1, MAX_FILE-1, f);
    fclose(f);
    g_file_buf[n] = '\0';
    return g_file_buf;
}
static int write_file(const char *path, const char *data) {
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fputs(data, f);
    fclose(f);
    return 0;
}
static int append_file_raw(const char *path, const char *data) {
    FILE *f = fopen(path, "a");
    if (!f) return -1;
    fputs(data, f);
    fclose(f);
    return 0;
}

/* ── Lines ───────────────────────────────────────────────────── */
static char g_lines[MAX_LINES][MAX_LINE_LEN];
static int  g_nlines = 0;

static void load_lines(const char *src) {
    g_nlines = 0;
    const char *p = src;
    while (*p && g_nlines < MAX_LINES) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len >= MAX_LINE_LEN) len = MAX_LINE_LEN - 1;
        memcpy(g_lines[g_nlines], p, len);
        g_lines[g_nlines][len] = '\0';
        g_nlines++;
        if (!eol) break;
        p = eol + 1;
    }
}

/* ── Tokenizer ───────────────────────────────────────────────── */
static char g_args[MAX_ARGS][MAX_VAL];
static int  g_argc = 0;

static int tokenize(const char *line) {
    g_argc = 0;
    const char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    while (*p && *p != '#' && g_argc < MAX_ARGS) {
        if (*p == '"') {
            p++;
            char *dst = g_args[g_argc++];
            int n = 0;
            while (*p && *p != '"' && n < MAX_VAL-1) *dst++ = *p++, n++;
            *dst = '\0';
            if (*p == '"') p++;
        } else {
            char *dst = g_args[g_argc++];
            int n = 0;
            while (*p && *p != ' ' && *p != '\t' && n < MAX_VAL-1) *dst++ = *p++, n++;
            *dst = '\0';
        }
        while (*p == ' ' || *p == '\t') p++;
    }
    return g_argc;
}

/* Indentation level of a line */
static int indent(const char *line) {
    int n = 0;
    while (line[n] == ' ') n++;
    while (line[n] == '\t') n += 4, line++;
    return n;
}

/* ── Capability table ────────────────────────────────────────── */
typedef struct { char name[MAX_KEY]; int line; } Cap;
static Cap  g_caps[MAX_CAPS];
static int  g_ncaps = 0;

static int cap_find(const char *name) {
    for (int i = 0; i < g_ncaps; i++)
        if (!strcmp(g_caps[i].name, name)) return g_caps[i].line;
    return -1;
}

/* ── List helpers ────────────────────────────────────────────── */
static char g_list[MAX_LIST];

/* Count items in \x1f-separated list */
static int list_count(const char *list) {
    if (!list || !*list) return 0;
    int n = 1;
    for (const char *p = list; *p; p++) if (*p == SEP) n++;
    return n;
}

/* Get item at index from \x1f-separated list */
static const char *list_item(const char *list, int idx) {
    static char buf[MAX_VAL];
    if (!list || !*list) { buf[0]='\0'; return buf; }
    int cur = 0;
    const char *p = list;
    while (cur < idx) {
        const char *next = strchr(p, SEP);
        if (!next) { buf[0]='\0'; return buf; }
        p = next + 1;
        cur++;
    }
    const char *end = strchr(p, SEP);
    size_t len = end ? (size_t)(end - p) : strlen(p);
    if (len >= MAX_VAL) len = MAX_VAL-1;
    memcpy(buf, p, len);
    buf[len] = '\0';
    return buf;
}

/* ── Forward declarations ────────────────────────────────────── */
static void run_cap(const char *name);
static void exec_lines(int start, int end_line);

/* ── Builtins ────────────────────────────────────────────────── */

static void b_print(int argc, char argv[][MAX_VAL]) {
    for (int i = 0; i < argc; i++) {
        const char *v = resolve(argv[i]);
        fputs(v, stdout);
        if (i < argc-1) fputc(' ', stdout);
    }
    fputc('\n', stdout);
}

static void b_set(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 1 || !dst) return;
    /* set stores the LITERAL token, not env lookup */
    env_set(dst, argv[0]);
}

static void b_concat(int argc, char argv[][MAX_VAL], const char *dst) {
    static char buf[MAX_VAL];
    buf[0] = '\0';
    size_t pos = 0;
    for (int i = 0; i < argc; i++) {
        const char *v = resolve(argv[i]);
        size_t len = strlen(v);
        if (pos + len < MAX_VAL-1) { memcpy(buf+pos, v, len); pos += len; }
    }
    buf[pos] = '\0';
    if (dst) env_set(dst, buf);
}

static void b_split(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    const char *str = resolve(argv[0]);
    const char *delim = resolve(argv[1]);
    if (!str || !delim || !*delim) { env_set(dst, str ? str : ""); return; }
    static char out[MAX_LIST];
    out[0] = '\0';
    size_t pos = 0;
    const char *p = str;
    size_t dlen = strlen(delim);
    while (*p) {
        const char *found = strstr(p, delim);
        if (!found) {
            size_t len = strlen(p);
            if (pos + len < MAX_LIST-1) { memcpy(out+pos, p, len); pos += len; }
            break;
        }
        size_t len = (size_t)(found - p);
        if (pos + len < MAX_LIST-1) { memcpy(out+pos, p, len); pos += len; }
        if (pos < MAX_LIST-1) out[pos++] = SEP;
        p = found + dlen;
    }
    out[pos] = '\0';
    env_set(dst, out);
}

static void b_join(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    const char *list = resolve(argv[0]);
    const char *delim = resolve(argv[1]);
    static char out[MAX_LIST];
    out[0] = '\0';
    size_t pos = 0;
    const char *p = list;
    size_t dlen = strlen(delim);
    int first = 1;
    while (*p) {
        const char *end = strchr(p, SEP);
        size_t len = end ? (size_t)(end-p) : strlen(p);
        if (!first && pos + dlen < MAX_LIST-1) { memcpy(out+pos, delim, dlen); pos += dlen; }
        if (pos + len < MAX_LIST-1) { memcpy(out+pos, p, len); pos += len; }
        first = 0;
        if (!end) break;
        p = end + 1;
    }
    out[pos] = '\0';
    env_set(dst, out);
}

static void b_get_item(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    const char *list = resolve(argv[0]);
    int idx = atoi(resolve(argv[1]));
    env_set(dst, list_item(list, idx));
}

static void b_length(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 1 || !dst) return;
    const char *v = resolve(argv[0]);
    /* If it looks like a \x1f list, count items; else string length */
    char buf[32];
    if (v && strchr(v, SEP)) snprintf(buf, sizeof buf, "%d", list_count(v));
    else snprintf(buf, sizeof buf, "%zu", v ? strlen(v) : 0);
    env_set(dst, buf);
}

static void b_count(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 1 || !dst) return;
    const char *v = resolve(argv[0]);
    char buf[32];
    snprintf(buf, sizeof buf, "%d", list_count(v));
    env_set(dst, buf);
}

static void b_trim(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 1 || !dst) return;
    const char *v = resolve(argv[0]);
    static char buf[MAX_VAL];
    strncpy(buf, v, MAX_VAL-1);
    buf[MAX_VAL-1] = '\0';
    char *s = buf;
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') s++;
    char *e = s + strlen(s) - 1;
    while (e > s && (*e == ' ' || *e == '\t' || *e == '\n' || *e == '\r')) *e-- = '\0';
    env_set(dst, s);
}

static void b_upper(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 1 || !dst) return;
    static char buf[MAX_VAL];
    const char *v = resolve(argv[0]);
    for (int i = 0; v[i] && i < MAX_VAL-1; i++) buf[i] = (char)toupper((unsigned char)v[i]);
    buf[strlen(v)] = '\0';
    env_set(dst, buf);
}

static void b_lower(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 1 || !dst) return;
    static char buf[MAX_VAL];
    const char *v = resolve(argv[0]);
    for (int i = 0; v[i] && i < MAX_VAL-1; i++) buf[i] = (char)tolower((unsigned char)v[i]);
    buf[strlen(v)] = '\0';
    env_set(dst, buf);
}

static void b_substr(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    const char *v = resolve(argv[0]);
    int start = atoi(resolve(argv[1]));
    int len_arg = (argc >= 3) ? atoi(resolve(argv[2])) : -1;
    static char buf[MAX_VAL];
    size_t slen = strlen(v);
    if (start < 0 || (size_t)start >= slen) { env_set(dst, ""); return; }
    size_t avail = slen - (size_t)start;
    size_t take = (len_arg < 0 || (size_t)len_arg > avail) ? avail : (size_t)len_arg;
    if (take >= MAX_VAL) take = MAX_VAL-1;
    memcpy(buf, v + start, take);
    buf[take] = '\0';
    env_set(dst, buf);
}

static void b_replace(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 3 || !dst) return;
    const char *hay = resolve(argv[0]);
    const char *needle = resolve(argv[1]);
    const char *rep = resolve(argv[2]);
    if (!*needle) { env_set(dst, hay); return; }
    static char buf[MAX_VAL];
    size_t pos = 0, nlen = strlen(needle), rlen = strlen(rep);
    const char *p = hay;
    while (*p && pos < MAX_VAL-1) {
        const char *found = strstr(p, needle);
        if (!found) {
            size_t left = strlen(p);
            if (pos + left >= MAX_VAL) left = MAX_VAL-1-pos;
            memcpy(buf+pos, p, left); pos += left;
            break;
        }
        size_t chunk = (size_t)(found-p);
        if (pos+chunk >= MAX_VAL) break;
        memcpy(buf+pos, p, chunk); pos += chunk;
        if (pos+rlen >= MAX_VAL) break;
        memcpy(buf+pos, rep, rlen); pos += rlen;
        p = found + nlen;
    }
    buf[pos] = '\0';
    env_set(dst, buf);
}

static void b_contains(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    const char *hay = resolve(argv[0]);
    const char *needle = resolve(argv[1]);
    env_set(dst, strstr(hay, needle) ? "1" : "0");
}

static void b_starts_with(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    const char *str = resolve(argv[0]);
    const char *pre = resolve(argv[1]);
    env_set(dst, strncmp(str, pre, strlen(pre)) == 0 ? "1" : "0");
}

static void b_ends_with(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    const char *str = resolve(argv[0]);
    const char *suf = resolve(argv[1]);
    size_t sl = strlen(str), xl = strlen(suf);
    env_set(dst, (sl >= xl && !strcmp(str + sl - xl, suf)) ? "1" : "0");
}

static void b_index_of(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    const char *hay = resolve(argv[0]);
    const char *needle = resolve(argv[1]);
    const char *found = strstr(hay, needle);
    char buf[32];
    snprintf(buf, sizeof buf, "%d", found ? (int)(found - hay) : -1);
    env_set(dst, buf);
}

static void b_append(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    const char *list = resolve(argv[0]);
    const char *item = resolve(argv[1]);
    static char buf[MAX_LIST];
    if (!list || !*list) { env_set(dst, item); return; }
    snprintf(buf, MAX_LIST, "%s%c%s", list, SEP, item);
    env_set(dst, buf);
}

/* Comparison builtins */
static void b_eq(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    const char *a = resolve(argv[0]), *b = resolve(argv[1]);
    env_set(dst, !strcmp(a, b) ? "1" : "0");
}
static void b_neq(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    const char *a = resolve(argv[0]), *b = resolve(argv[1]);
    env_set(dst, strcmp(a, b) ? "1" : "0");
}
static void b_gt(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    env_set(dst, atof(resolve(argv[0])) > atof(resolve(argv[1])) ? "1" : "0");
}
static void b_lt(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    env_set(dst, atof(resolve(argv[0])) < atof(resolve(argv[1])) ? "1" : "0");
}
static void b_gte(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    env_set(dst, atof(resolve(argv[0])) >= atof(resolve(argv[1])) ? "1" : "0");
}
static void b_lte(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    env_set(dst, atof(resolve(argv[0])) <= atof(resolve(argv[1])) ? "1" : "0");
}
static void b_not(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 1 || !dst) return;
    const char *v = resolve(argv[0]);
    env_set(dst, (!v || !strcmp(v,"0") || !strcmp(v,"")) ? "1" : "0");
}
static void b_and(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    const char *a = resolve(argv[0]), *b = resolve(argv[1]);
    int ta = (a && strcmp(a,"0") && *a);
    int tb = (b && strcmp(b,"0") && *b);
    env_set(dst, (ta && tb) ? "1" : "0");
}
static void b_or(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    const char *a = resolve(argv[0]), *b = resolve(argv[1]);
    int ta = (a && strcmp(a,"0") && *a);
    int tb = (b && strcmp(b,"0") && *b);
    env_set(dst, (ta || tb) ? "1" : "0");
}
static void b_is_set(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 1 || !dst) return;
    env_set(dst, env_get(argv[0]) ? "1" : "0");
}

/* Arithmetic */
static void b_add(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    char buf[64];
    double a = atof(resolve(argv[0])), b = atof(resolve(argv[1]));
    double r = a + b;
    if (r == (long long)r) snprintf(buf, sizeof buf, "%lld", (long long)r);
    else snprintf(buf, sizeof buf, "%g", r);
    env_set(dst, buf);
}
static void b_sub(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    char buf[64];
    double r = atof(resolve(argv[0])) - atof(resolve(argv[1]));
    if (r == (long long)r) snprintf(buf, sizeof buf, "%lld", (long long)r);
    else snprintf(buf, sizeof buf, "%g", r);
    env_set(dst, buf);
}
static void b_mul(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    char buf[64];
    double r = atof(resolve(argv[0])) * atof(resolve(argv[1]));
    if (r == (long long)r) snprintf(buf, sizeof buf, "%lld", (long long)r);
    else snprintf(buf, sizeof buf, "%g", r);
    env_set(dst, buf);
}
static void b_div(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    char buf[64];
    double b = atof(resolve(argv[1]));
    if (b == 0) { env_set(dst, "0"); return; }
    double r = atof(resolve(argv[0])) / b;
    if (r == (long long)r) snprintf(buf, sizeof buf, "%lld", (long long)r);
    else snprintf(buf, sizeof buf, "%g", r);
    env_set(dst, buf);
}
static void b_mod(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    char buf[64];
    long long b = atoll(resolve(argv[1]));
    if (b == 0) { env_set(dst, "0"); return; }
    snprintf(buf, sizeof buf, "%lld", atoll(resolve(argv[0])) % b);
    env_set(dst, buf);
}

/* File I/O builtins */
static void b_read_file(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 1 || !dst) return;
    const char *path = resolve(argv[0]);
    char *data = read_file(path);
    env_set(dst, data ? data : "");
}
static void b_write_file(int argc, char argv[][MAX_VAL]) {
    if (argc < 2) return;
    write_file(resolve(argv[0]), resolve(argv[1]));
}
static void b_append_file(int argc, char argv[][MAX_VAL]) {
    if (argc < 2) return;
    append_file_raw(resolve(argv[0]), resolve(argv[1]));
}

static void b_read_file_section(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 3 || !dst) return;
    const char *path = resolve(argv[0]);
    int start = atoi(resolve(argv[1]));
    int count = atoi(resolve(argv[2]));
    char *data = read_file(path);
    if (!data) { env_set(dst, ""); return; }
    static char out[MAX_VAL];
    out[0] = '\0';
    size_t pos = 0;
    const char *p = data;
    int line = 1;
    while (*p && line < start) {
        if (*p++ == '\n') line++;
    }
    int taken = 0;
    while (*p && taken < count && pos < MAX_VAL-1) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol-p+1) : strlen(p);
        if (pos + len >= MAX_VAL) len = MAX_VAL-1-pos;
        memcpy(out+pos, p, len);
        pos += len;
        p += len;
        taken++;
    }
    out[pos] = '\0';
    env_set(dst, out);
}

/* list_dir: returns \x1f-separated list of files in a directory */
static void b_list_dir(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 1 || !dst) return;
    const char *path = resolve(argv[0]);
    static char out[MAX_LIST];
    out[0] = '\0';
    size_t pos = 0;
    DIR *d = opendir(path);
    if (!d) { env_set(dst, ""); return; }
    struct dirent *e;
    int first = 1;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        static char full[512];
        snprintf(full, sizeof full, "%s/%s", path, e->d_name);
        size_t len = strlen(full);
        if (!first && pos < MAX_LIST-1) out[pos++] = SEP;
        if (pos + len < MAX_LIST-1) { memcpy(out+pos, full, len); pos += len; }
        first = 0;
    }
    closedir(d);
    out[pos] = '\0';
    env_set(dst, out);
}

/* file_exists: returns "1" or "0" */
static void b_file_exists(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 1 || !dst) return;
    struct stat st;
    env_set(dst, stat(resolve(argv[0]), &st) == 0 ? "1" : "0");
}

/* search_brains: recursive search across brains/ tree */
static char g_sb_out[MAX_LIST];
static size_t g_sb_pos;

static void sb_search_dir(const char *dir, const char *keyword) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        static char path[512];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            sb_search_dir(path, keyword);
            continue;
        }
        /* check extension: .acf .atf .brain */
        size_t nl = strlen(e->d_name);
        int ok = (nl > 4 && !strcmp(e->d_name+nl-4, ".acf")) ||
                 (nl > 4 && !strcmp(e->d_name+nl-4, ".atf")) ||
                 (nl > 6 && !strcmp(e->d_name+nl-6, ".brain"));
        if (!ok) continue;
        char *data = read_file(path);
        if (!data) continue;
        /* search line by line */
        char *line = data;
        while (*line) {
            char *eol = strchr(line, '\n');
            if (eol) *eol = '\0';
            if (strstr(line, keyword)) {
                /* emit: path|line */
                if (g_sb_pos > 0 && g_sb_pos < MAX_LIST-1) g_sb_out[g_sb_pos++] = SEP;
                size_t pl = strlen(path);
                size_t ll = strlen(line);
                if (g_sb_pos + pl + 1 + ll < MAX_LIST-1) {
                    memcpy(g_sb_out+g_sb_pos, path, pl); g_sb_pos += pl;
                    g_sb_out[g_sb_pos++] = '|';
                    memcpy(g_sb_out+g_sb_pos, line, ll); g_sb_pos += ll;
                }
            }
            if (!eol) break;
            *eol = '\n'; /* restore */
            line = eol + 1;
        }
    }
    closedir(d);
}

static void b_search_brains(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 1 || !dst) return;
    g_sb_out[0] = '\0';
    g_sb_pos = 0;
    sb_search_dir("brains", resolve(argv[0]));
    g_sb_out[g_sb_pos] = '\0';
    env_set(dst, g_sb_out);
}

/* search_atf: find RECORD IDs or matching lines in ATF file */
static void b_search_atf(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 2 || !dst) return;
    const char *path = resolve(argv[0]);
    const char *query = resolve(argv[1]);
    char *data = read_file(path);
    if (!data) { env_set(dst, ""); return; }
    static char out[MAX_LIST];
    out[0] = '\0';
    size_t pos = 0;
    char *line = data;
    int first = 1;
    while (*line) {
        char *eol = strchr(line, '\n');
        if (eol) *eol = '\0';
        /* RECORD search: match "RECORD : id" lines */
        int is_record = strncmp(line, "RECORD", 6) == 0;
        int matches_query = strstr(line, query) != NULL;
        if (!strcmp(query, "RECORD")) {
            /* special: return all RECORD IDs */
            if (is_record) {
                /* extract id: after " : " */
                const char *sep = strstr(line, " : ");
                if (sep) {
                    const char *id = sep + 3;
                    size_t idlen = strlen(id);
                    if (!first && pos < MAX_LIST-1) out[pos++] = SEP;
                    if (pos + idlen < MAX_LIST-1) { memcpy(out+pos, id, idlen); pos += idlen; }
                    first = 0;
                }
            }
        } else if (matches_query) {
            size_t ll = strlen(line);
            if (!first && pos < MAX_LIST-1) out[pos++] = SEP;
            if (pos + ll < MAX_LIST-1) { memcpy(out+pos, line, ll); pos += ll; }
            first = 0;
        }
        if (!eol) break;
        line = eol + 1;
    }
    out[pos] = '\0';
    env_set(dst, out);
}

/* write_atf: append a record to an ATF file */
static void b_write_atf(int argc, char argv[][MAX_VAL]) {
    if (argc < 2) return;
    const char *path = resolve(argv[0]);
    const char *id = resolve(argv[1]);
    static char line[MAX_VAL];
    snprintf(line, sizeof line, "RECORD : %s\n", id);
    append_file_raw(path, line);
    for (int i = 2; i+1 < argc; i += 2) {
        snprintf(line, sizeof line, "HAS : %s : %s\n", resolve(argv[i]), resolve(argv[i+1]));
        append_file_raw(path, line);
    }
}

/* get_record: read fields from ATF file for a given record ID */
static void b_get_record(int argc, char argv[][MAX_VAL]) {
    if (argc < 2) return;
    const char *path = resolve(argv[0]);
    const char *id   = resolve(argv[1]);
    char *data = read_file(path);
    if (!data) return;
    char *line = data;
    int in_rec = 0;
    while (*line) {
        char *eol = strchr(line, '\n');
        if (eol) *eol = '\0';
        if (strncmp(line, "RECORD", 6) == 0) {
            const char *sep = strstr(line, " : ");
            in_rec = sep && !strcmp(sep+3, id);
        } else if (in_rec && strncmp(line, "HAS", 3) == 0) {
            /* HAS : field : value */
            const char *p1 = strstr(line, " : ");
            if (p1) {
                const char *p2 = strstr(p1+3, " : ");
                if (p2) {
                    static char key[MAX_KEY], val[MAX_VAL];
                    size_t klen = (size_t)(p2 - (p1+3));
                    if (klen >= MAX_KEY) klen = MAX_KEY-1;
                    memcpy(key, p1+3, klen); key[klen] = '\0';
                    strncpy(val, p2+3, MAX_VAL-1);
                    env_set(key, val);
                }
            }
        } else if (in_rec && *line == '\0') {
            break; /* blank line = end of record */
        }
        if (!eol) break;
        line = eol + 1;
    }
}

/* call_cap: invoke a capability by name */
static void b_call_cap(int argc, char argv[][MAX_VAL]) {
    if (argc < 1) return;
    run_cap(resolve(argv[0]));
}

/* ── HTTP server (minimal, one handler) ────────────────────────── */
/* Declared later, after exec_lines is available */

/* ── Source file registry ─────────────────────────────────────── */
#define MAX_SOURCES 32
static char g_sources[MAX_SOURCES][256];
static int  g_nsources = 0;

static void load_source(const char *path) {
    if (g_nsources >= MAX_SOURCES) return;
    strncpy(g_sources[g_nsources++], path, 255);
}

/* ── Capability scanner ───────────────────────────────────────── */
static char g_all_src[MAX_FILE * 4];  /* concatenated source */
static int  g_all_nlines = 0;
static char g_all_lines[MAX_LINES][MAX_LINE_LEN];

static void scan_caps_in(const char *text) {
    const char *p = text;
    int lineno = g_all_nlines;
    while (*p && g_all_nlines < MAX_LINES) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol-p) : strlen(p);
        if (len >= MAX_LINE_LEN) len = MAX_LINE_LEN-1;
        memcpy(g_all_lines[g_all_nlines], p, len);
        g_all_lines[g_all_nlines][len] = '\0';
        /* check for capability declaration */
        const char *L = g_all_lines[g_all_nlines];
        while (*L == ' ' || *L == '\t') L++;
        if (strncmp(L, "capability ", 11) == 0) {
            const char *name = L + 11;
            while (*name == ' ') name++;
            if (g_ncaps < MAX_CAPS) {
                strncpy(g_caps[g_ncaps].name, name, MAX_KEY-1);
                g_caps[g_ncaps].line = g_all_nlines;
                g_ncaps++;
            }
        }
        g_all_nlines++;
        if (!eol) break;
        p = eol + 1;
    }
    (void)lineno;
}

/* ── Execution engine ─────────────────────────────────────────── */

/* Truthy check */
static int truthy(const char *v) {
    if (!v || !*v) return 0;
    if (!strcmp(v, "0")) return 0;
    return 1;
}

/* Dispatch a single call */
static void dispatch(int argc, char argv[][MAX_VAL], const char *dst) {
    if (argc < 1) return;
    const char *cmd = argv[0];
    int a = argc - 1;
    char (*av)[MAX_VAL] = argv + 1;

    if      (!strcmp(cmd,"print"))         b_print(a, av);
    else if (!strcmp(cmd,"set"))           b_set(a, av, dst);
    else if (!strcmp(cmd,"concat"))        b_concat(a, av, dst);
    else if (!strcmp(cmd,"split"))         b_split(a, av, dst);
    else if (!strcmp(cmd,"join"))          b_join(a, av, dst);
    else if (!strcmp(cmd,"get_item"))      b_get_item(a, av, dst);
    else if (!strcmp(cmd,"length"))        b_length(a, av, dst);
    else if (!strcmp(cmd,"count"))         b_count(a, av, dst);
    else if (!strcmp(cmd,"trim"))          b_trim(a, av, dst);
    else if (!strcmp(cmd,"upper"))         b_upper(a, av, dst);
    else if (!strcmp(cmd,"lower"))         b_lower(a, av, dst);
    else if (!strcmp(cmd,"substr"))        b_substr(a, av, dst);
    else if (!strcmp(cmd,"replace"))       b_replace(a, av, dst);
    else if (!strcmp(cmd,"contains"))      b_contains(a, av, dst);
    else if (!strcmp(cmd,"starts_with"))   b_starts_with(a, av, dst);
    else if (!strcmp(cmd,"ends_with"))     b_ends_with(a, av, dst);
    else if (!strcmp(cmd,"index_of"))      b_index_of(a, av, dst);
    else if (!strcmp(cmd,"append"))        b_append(a, av, dst);
    else if (!strcmp(cmd,"eq"))            b_eq(a, av, dst);
    else if (!strcmp(cmd,"neq"))           b_neq(a, av, dst);
    else if (!strcmp(cmd,"gt"))            b_gt(a, av, dst);
    else if (!strcmp(cmd,"lt"))            b_lt(a, av, dst);
    else if (!strcmp(cmd,"gte"))           b_gte(a, av, dst);
    else if (!strcmp(cmd,"lte"))           b_lte(a, av, dst);
    else if (!strcmp(cmd,"not"))           b_not(a, av, dst);
    else if (!strcmp(cmd,"and"))           b_and(a, av, dst);
    else if (!strcmp(cmd,"or"))            b_or(a, av, dst);
    else if (!strcmp(cmd,"is_set"))        b_is_set(a, av, dst);
    else if (!strcmp(cmd,"add"))           b_add(a, av, dst);
    else if (!strcmp(cmd,"sub"))           b_sub(a, av, dst);
    else if (!strcmp(cmd,"mul"))           b_mul(a, av, dst);
    else if (!strcmp(cmd,"div"))           b_div(a, av, dst);
    else if (!strcmp(cmd,"mod"))           b_mod(a, av, dst);
    else if (!strcmp(cmd,"read_file"))     b_read_file(a, av, dst);
    else if (!strcmp(cmd,"write_file"))    b_write_file(a, av);
    else if (!strcmp(cmd,"append_file"))   b_append_file(a, av);
    else if (!strcmp(cmd,"read_file_section")) b_read_file_section(a, av, dst);
    else if (!strcmp(cmd,"list_dir"))      b_list_dir(a, av, dst);
    else if (!strcmp(cmd,"file_exists"))   b_file_exists(a, av, dst);
    else if (!strcmp(cmd,"search_brains")) b_search_brains(a, av, dst);
    else if (!strcmp(cmd,"search_atf"))    b_search_atf(a, av, dst);
    else if (!strcmp(cmd,"write_atf"))     b_write_atf(a, av);
    else if (!strcmp(cmd,"get_record"))    b_get_record(a, av);
    else if (!strcmp(cmd,"call_cap"))      b_call_cap(a, av);
    else {
        fprintf(stderr, "unknown builtin: %s\n", cmd);
    }
}

/* Execute lines[start..end) at the given procedure indent level */
static void exec_lines(int start, int end_line) {
    int i = start;
    while (i < end_line) {
        const char *L = g_all_lines[i];
        /* skip blank and comment lines */
        const char *p = L;
        while (*p == ' ' || *p == '\t') p++;
        if (!*p || *p == '#') { i++; continue; }

        /* skip non-call lines (capability, requires, brain, concept, rel, end) */
        if (strncmp(p, "call ", 5) == 0) {
            /* parse: call <cmd> [args...] [=>dst] */
            const char *rest = p + 5;
            /* tokenize the rest */
            static char toks[MAX_ARGS][MAX_VAL];
            int ntoks = 0;
            const char *q = rest;
            while (*q && ntoks < MAX_ARGS) {
                while (*q == ' ' || *q == '\t') q++;
                if (!*q) break;
                if (*q == '"') {
                    q++;
                    char *d = toks[ntoks++];
                    int n = 0;
                    while (*q && *q != '"' && n < MAX_VAL-1) *d++ = *q++, n++;
                    *d = '\0';
                    if (*q == '"') q++;
                } else {
                    char *d = toks[ntoks++];
                    int n = 0;
                    while (*q && *q != ' ' && *q != '\t' && n < MAX_VAL-1) *d++ = *q++, n++;
                    *d = '\0';
                }
            }
            /* find =>dst */
            const char *dst = NULL;
            int actual_argc = ntoks;
            for (int t = 0; t < ntoks; t++) {
                if (toks[t][0] == '=' && toks[t][1] == '>') {
                    dst = toks[t] + 2;
                    actual_argc = t;
                    break;
                }
            }
            /* build argv: argv[0]=cmd, argv[1..]=args */
            dispatch(actual_argc, toks, dst);
            i++;
            continue;
        }

        /* each <listvar> do <itemvar> */
        if (strncmp(p, "each ", 5) == 0) {
            char each_args[MAX_ARGS][MAX_VAL];  /* must NOT be static — nested each loops share call stack */
            int each_argc = 0;
            const char *q = p + 5;
            while (*q && each_argc < MAX_ARGS) {
                while (*q == ' ' || *q == '\t') q++;
                if (!*q) break;
                char *d = each_args[each_argc++];
                int n = 0;
                while (*q && *q != ' ' && *q != '\t' && n < MAX_VAL-1) *d++ = *q++, n++;
                *d = '\0';
            }
            /* each <listvar> do <itemvar>  OR  each <listvar> from=<file> as=<alias> */
            const char *list_var = each_args[0];
            const char *item_var = NULL;
            for (int t = 1; t < each_argc; t++) {
                if (!strcmp(each_args[t], "do") && t+1 < each_argc) {
                    item_var = each_args[t+1];
                    break;
                }
            }
            if (!item_var) { i++; continue; }
            const char *list_val = env_get(list_var);
            if (!list_val || !*list_val) {
                /* skip to matching end */
                int depth = 1;
                i++;
                while (i < end_line && depth > 0) {
                    const char *ln = g_all_lines[i];
                    const char *pp = ln; while (*pp==' '||*pp=='\t') pp++;
                    if (!strncmp(pp,"each ",5)||!strncmp(pp,"if ",3)||!strncmp(pp,"if\t",3)) depth++;
                    if (!strcmp(pp,"end")) depth--;
                    i++;
                }
                continue;
            }
            /* find the matching end */
            int body_start = i + 1;
            int body_end = body_start;
            int depth = 1;
            while (body_end < end_line && depth > 0) {
                const char *ln = g_all_lines[body_end];
                const char *pp = ln; while (*pp==' '||*pp=='\t') pp++;
                if (!strncmp(pp,"each ",5)||!strncmp(pp,"if ",3)||!strncmp(pp,"if\t",3)) depth++;
                if (!strcmp(pp,"end")) depth--;
                body_end++;
            }
            int body_end_line = body_end - 1; /* points at "end" line */
            /* iterate */
            int count = list_count(list_val);
            for (int idx = 0; idx < count; idx++) {
                env_set(item_var, list_item(list_val, idx));
                exec_lines(body_start, body_end_line);
            }
            i = body_end;
            continue;
        }

        /* if <cond> / if not <cond> */
        if (strncmp(p, "if ", 3) == 0 || strncmp(p, "if\t", 3) == 0) {
            const char *cond_str = p + 3;
            while (*cond_str == ' ' || *cond_str == '\t') cond_str++;
            int negate = 0;
            if (strncmp(cond_str, "not ", 4) == 0) { negate = 1; cond_str += 4; }
            while (*cond_str == ' ' || *cond_str == '\t') cond_str++;
            /* strip trailing whitespace */
            static char cond_buf[MAX_KEY];
            strncpy(cond_buf, cond_str, MAX_KEY-1);
            cond_buf[MAX_KEY-1] = '\0';
            char *e = cond_buf + strlen(cond_buf) - 1;
            while (e > cond_buf && (*e==' '||*e=='\t')) *e-- = '\0';
            const char *cv = env_get(cond_buf);
            int cond_true = cv ? truthy(cv) : 0;
            if (negate) cond_true = !cond_true;
            /* find body and skip */
            int body_start = i + 1;
            int body_end = body_start;
            int depth = 1;
            while (body_end < end_line && depth > 0) {
                const char *ln = g_all_lines[body_end];
                const char *pp = ln; while (*pp==' '||*pp=='\t') pp++;
                if (!strncmp(pp,"if ",3)||!strncmp(pp,"if\t",3)||!strncmp(pp,"each ",5)) depth++;
                if (!strcmp(pp,"end")) depth--;
                body_end++;
            }
            int body_end_line = body_end - 1;
            if (cond_true) exec_lines(body_start, body_end_line);
            i = body_end;
            continue;
        }

        i++;
    }
}

static void run_cap(const char *name) {
    int cap_line = cap_find(name);
    if (cap_line < 0) { fprintf(stderr, "capability not found: %s\n", name); return; }
    /* find "procedure" line after capability */
    int proc_line = cap_line + 1;
    while (proc_line < g_all_nlines) {
        const char *L = g_all_lines[proc_line];
        const char *p = L; while (*p==' '||*p=='\t') p++;
        if (!strncmp(p, "procedure", 9)) break;
        proc_line++;
    }
    if (proc_line >= g_all_nlines) {
        fprintf(stderr, "no procedure in capability: %s\n", name);
        return;
    }
    /* find end of procedure (next capability at same or lower indent, or EOF) */
    int proc_end = proc_line + 1;
    while (proc_end < g_all_nlines) {
        const char *L = g_all_lines[proc_end];
        const char *p = L; while (*p==' '||*p=='\t') p++;
        if (!strncmp(p, "capability ", 11)) break;
        if (!strncmp(p, "brain ", 6)) break;
        proc_end++;
    }
    exec_lines(proc_line + 1, proc_end);
}

/* ── Main ─────────────────────────────────────────────────────── */
int main(int argc, char **argv) {
    env_init_magic();

    /* Parse args: file.ashy [goal <cap>] [key=value ...] */
    const char *main_file = NULL;
    const char *goal = NULL;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "goal") && i+1 < argc) {
            goal = argv[++i];
        } else if (strchr(argv[i], '=') && argv[i][0] != '-') {
            /* key=value */
            char *eq = strchr(argv[i], '=');
            *eq = '\0';
            env_set(argv[i], eq+1);
            *eq = '=';
        } else if (!main_file) {
            main_file = argv[i];
        }
    }

    if (!main_file) {
        fprintf(stderr, "usage: ashy-nano <file.ashy> [goal <cap>] [key=value ...]\n");
        return 1;
    }

    /* Load source file */
    char *src = read_file(main_file);
    if (!src) { fprintf(stderr, "cannot read: %s\n", main_file); return 1; }

    /* Scan capabilities */
    scan_caps_in(src);

    /* Auto-load capability files from capabilities/ */
    {
        DIR *d = opendir("capabilities");
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                size_t nl = strlen(e->d_name);
                if (nl < 6 || strcmp(e->d_name+nl-5, ".ashy")) continue;
                static char path[256];
                snprintf(path, sizeof path, "capabilities/%s", e->d_name);
                char *cap_src = read_file(path);
                if (cap_src) scan_caps_in(cap_src);
            }
            closedir(d);
        }
    }

    /* Run goal or default to first capability */
    if (goal) {
        run_cap(goal);
    } else if (g_ncaps > 0) {
        run_cap(g_caps[0].name);
    } else {
        fprintf(stderr, "no capability found in %s\n", main_file);
        return 1;
    }

    return 0;
}
