#define _GNU_SOURCE
#include "macros.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "util.h"

/* ---------------- path helpers ---------------- */

/* Python Path.resolve() (non strict). */
static char *resolve_path(const char *p)
{
    char buf[PATH_MAX], dir[PATH_MAX], *slash, out[PATH_MAX + 300];

    if (realpath(p, buf))
        return xstrdup(buf);
    snprintf(dir, sizeof(dir), "%s", p);
    slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = '\0';
        if (realpath(dir, buf)) {
            snprintf(out, sizeof(out), "%s/%s", buf, slash + 1);
            return xstrdup(out);
        }
    }
    return xstrdup(p);
}

static int inside(const char *path, const char *root)
{
    size_t n = strlen(root);
    return strncmp(path, root, n) == 0 && (path[n] == '/' || path[n] == '\0');
}

static const char *rel_of(const char *path, const char *root)
{
    size_t n = strlen(root);
    return path[n] == '/' ? path + n + 1 : path + n;
}

static int is_file(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static int excluded(const char *path, const char *root)
{
    char rel[PATH_MAX], *tok, *save = NULL;

    if (!inside(path, root))
        return 1;
    snprintf(rel, sizeof(rel), "%s", rel_of(path, root));
    if (strcmp(rel, "notifier/notifier.cfg") == 0)
        return 1;
    for (tok = strtok_r(rel, "/", &save); tok; tok = strtok_r(NULL, "/", &save))
        if (strcmp(tok, ".opencreator-updater") == 0 || strcmp(tok, "__pycache__") == 0)
            return 1;
    return 0;
}

/* ---------------- line matchers (hand written equivalents of the regexes) ---------------- */

static const char *skipws(const char *p)
{
    while (*p && isspace((unsigned char)*p))
        p++;
    return p;
}

static int tail_ok(const char *p) /* \s*(?:[#;].*)?$ */
{
    p = skipws(p);
    return *p == '\0' || *p == '#' || *p == ';';
}

/* ^\s*\[\s*include\s+(.+?)\s*\]\s*(?:[#;].*)?$  -> capture in out */
static int parse_include(const char *line, char *out, size_t sz)
{
    const char *p = skipws(line), *r;
    size_t n;

    if (*p != '[')
        return 0;
    p = skipws(p + 1);
    if (strncasecmp(p, "include", 7) != 0 || !isspace((unsigned char)p[7]))
        return 0;
    p = skipws(p + 7);
    for (r = p; *r; r++) {
        if (*r == ']' && tail_ok(r + 1)) {
            n = (size_t)(r - p);
            while (n > 0 && isspace((unsigned char)p[n - 1]))
                n--;
            if (n >= sz)
                n = sz - 1;
            memcpy(out, p, n);
            out[n] = '\0';
            return 1;
        }
    }
    return 0;
}

/* ^\s*\[\s*gcode_macro\s+([^\]]+?)\s*\]\s*(?:[#;].*)?$ */
static int parse_macro(const char *line, char *out, size_t sz)
{
    const char *p = skipws(line), *r;
    size_t n;

    if (*p != '[')
        return 0;
    p = skipws(p + 1);
    if (strncasecmp(p, "gcode_macro", 11) != 0 || !isspace((unsigned char)p[11]))
        return 0;
    p = skipws(p + 11);
    r = strchr(p, ']');
    if (!r || !tail_ok(r + 1))
        return 0;
    n = (size_t)(r - p);
    while (n > 0 && isspace((unsigned char)p[n - 1]))
        n--;
    if (n >= sz)
        n = sz - 1;
    memcpy(out, p, n);
    out[n] = '\0';
    return 1;
}

/* ---------------- line splitting (str.splitlines for \n, \r\n, \r) ---------------- */

static char **split_lines(const char *text, size_t *count)
{
    size_t cap = 16, n = 0;
    char **lines = malloc(cap * sizeof(*lines));
    const char *p = text, *s = text;

    if (!lines)
        abort();
    for (;;) {
        if (*p == '\n' || *p == '\r' || *p == '\0') {
            if (*p == '\0' && p == s)
                break;
            if (n == cap) {
                cap *= 2;
                lines = realloc(lines, cap * sizeof(*lines));
                if (!lines)
                    abort();
            }
            lines[n] = malloc((size_t)(p - s) + 1);
            memcpy(lines[n], s, (size_t)(p - s));
            lines[n][p - s] = '\0';
            n++;
            if (*p == '\0')
                break;
            if (*p == '\r' && p[1] == '\n')
                p++;
            p++;
            s = p;
            continue;
        }
        p++;
    }
    *count = n;
    return lines;
}

static void free_lines(char **lines, size_t n)
{
    size_t k;
    for (k = 0; k < n; k++)
        free(lines[k]);
    free(lines);
}

/* ---------------- scanner ---------------- */

struct def {
    char upper[256];
    char name[256];
    char *file; /* relative */
    long line;
    size_t index, count;
};

struct scan {
    char *root;
    char **files;     /* absolute, ordered */
    size_t nfiles, capfiles;
    char **stack;
    size_t nstack, capstack;
    struct def *defs;
    size_t ndefs, capdefs;
    struct { char *file; long line; } *seen; /* (abs path, line) */
    size_t nseen, capseen;
    Json *warnings;
};

static void warn(struct scan *s, const char *file, const char *msg)
{
    Json *w = jobj();
    jset(w, "file", jstr(file));
    jset(w, "error", jstr(msg));
    jpush(s->warnings, w);
}

static int has_magic(const char *s) { return strpbrk(s, "*?[") != NULL; }

static char *clean_pattern(const char *value)
{
    char *v = xstrdup(value), *h = strchr(v, '#'), *s;
    size_t n;

    if (h)
        *h = '\0';
    str_trim(v);
    s = v;
    while (*s == '"' || *s == '\'')
        s++;
    n = strlen(s);
    while (n > 0 && (s[n - 1] == '"' || s[n - 1] == '\''))
        s[--n] = '\0';
    s = xstrdup(s);
    free(v);
    return s;
}

static int same_path_components(const char *a, const char *b)
{
    char ta[PATH_MAX], tb[PATH_MAX], *ca[64], *cb[64], *tok, *save;
    int na = 0, nb = 0, k;

    snprintf(ta, sizeof(ta), "%s", a);
    snprintf(tb, sizeof(tb), "%s", b);
    for (tok = strtok_r(ta, "/", &save); tok && na < 64; tok = strtok_r(NULL, "/", &save))
        if (strcmp(tok, ".") != 0)
            ca[na++] = tok;
    for (tok = strtok_r(tb, "/", &save); tok && nb < 64; tok = strtok_r(NULL, "/", &save))
        if (strcmp(tok, ".") != 0)
            cb[nb++] = tok;
    if (na != nb)
        return 0;
    for (k = 0; k < na; k++)
        if (strcmp(ca[k], cb[k]) != 0)
            return 0;
    return 1;
}

static void visit(struct scan *s, const char *input, int depth);

static void do_include(struct scan *s, const char *pattern_raw, const char *cur_abs)
{
    char *pat = clean_pattern(pattern_raw), full[PATH_MAX * 2], dir[PATH_MAX], *slash;
    glob_t g;
    size_t k, matches = 0;
    char **found = NULL;
    int is_custom;

    if (!*pat) {
        /* empty pattern: no matches, nothing literal to warn about except the empty name */
        char rel[PATH_MAX];
        char msg[PATH_MAX + 64];
        snprintf(rel, sizeof(rel), "%s", rel_of(cur_abs, s->root));
        snprintf(msg, sizeof(msg), "Include file does not exist: %s", pat);
        warn(s, rel, msg);
        free(pat);
        return;
    }
    snprintf(dir, sizeof(dir), "%s", cur_abs);
    slash = strrchr(dir, '/');
    if (slash)
        *slash = '\0';
    if (pat[0] == '/')
        snprintf(full, sizeof(full), "%s", pat);
    else
        snprintf(full, sizeof(full), "%s/%s", dir, pat);

    memset(&g, 0, sizeof(g));
    if (glob(full, 0, NULL, &g) == 0) {
        for (k = 0; k < g.gl_pathc; k++) {
            char *res = resolve_path(g.gl_pathv[k]);
            if (!is_file(res) || !inside(res, s->root) || excluded(res, s->root)) {
                free(res);
                continue;
            }
            found = realloc(found, (matches + 1) * sizeof(*found));
            found[matches++] = res;
        }
    }
    globfree(&g);

    is_custom = pat[0] != '/' && same_path_components(pat, "notifier/notifier.cfg");
    if (matches == 0 && !has_magic(pat) && !is_custom) {
        char rel[PATH_MAX], msg[PATH_MAX + 64];
        snprintf(rel, sizeof(rel), "%s", rel_of(cur_abs, s->root));
        snprintf(msg, sizeof(msg), "Include file does not exist: %s", pat);
        warn(s, rel, msg);
    }
    for (k = 0; k < matches; k++) {
        visit(s, found[k], 1);
        free(found[k]);
    }
    free(found);
    free(pat);
}

static void visit(struct scan *s, const char *input, int depth)
{
    char *path = resolve_path(input), *text;
    char **lines;
    size_t nlines, k, fidx;
    int in_stack = 0;

    (void)depth;
    if (!is_file(path) || !inside(path, s->root) || excluded(path, s->root)) {
        free(path);
        return;
    }
    for (k = 0; k < s->nstack; k++)
        if (strcmp(s->stack[k], path) == 0)
            in_stack = 1;
    if (in_stack) {
        warn(s, rel_of(path, s->root), "Recursive include detected");
        free(path);
        return;
    }

    for (fidx = 0; fidx < s->nfiles; fidx++)
        if (strcmp(s->files[fidx], path) == 0)
            break;
    if (fidx == s->nfiles) {
        if (s->nfiles == s->capfiles) {
            s->capfiles = s->capfiles ? s->capfiles * 2 : 16;
            s->files = realloc(s->files, s->capfiles * sizeof(*s->files));
        }
        s->files[s->nfiles++] = xstrdup(path);
    }

    if (s->nstack == s->capstack) {
        s->capstack = s->capstack ? s->capstack * 2 : 8;
        s->stack = realloc(s->stack, s->capstack * sizeof(*s->stack));
    }
    s->stack[s->nstack++] = path;

    text = read_file(path, NULL, 8 * 1024 * 1024);
    if (!text) {
        warn(s, rel_of(path, s->root), strerror(errno));
        s->nstack--;
        free(path);
        return;
    }
    lines = split_lines(text, &nlines);
    free(text);

    for (k = 0; k < nlines; k++) {
        char *line = xstrdup(lines[k]), *hash = strchr(line, '#'), cap[PATH_MAX];
        const char *st;

        if (hash)
            *hash = '\0';
        st = skipws(line);
        if (*st == '\0' || *st == ';') {
            free(line);
            continue;
        }
        if (parse_include(line, cap, sizeof(cap))) {
            char *p2 = xstrdup(cap);
            str_trim(p2);
            do_include(s, p2, path);
            free(p2);
            free(line);
            continue;
        }
        if (parse_macro(line, cap, sizeof(cap))) {
            size_t q;
            int dup = 0;
            if (cap[0]) {
                for (q = 0; q < s->nseen; q++)
                    if (s->seen[q].line == (long)k + 1 && strcmp(s->seen[q].file, path) == 0)
                        dup = 1;
                if (!dup) {
                    if (s->nseen == s->capseen) {
                        s->capseen = s->capseen ? s->capseen * 2 : 16;
                        s->seen = realloc(s->seen, s->capseen * sizeof(*s->seen));
                    }
                    s->seen[s->nseen].file = xstrdup(path);
                    s->seen[s->nseen].line = (long)k + 1;
                    s->nseen++;
                    if (s->ndefs == s->capdefs) {
                        s->capdefs = s->capdefs ? s->capdefs * 2 : 32;
                        s->defs = realloc(s->defs, s->capdefs * sizeof(*s->defs));
                    }
                    memset(&s->defs[s->ndefs], 0, sizeof(struct def));
                    snprintf(s->defs[s->ndefs].name, sizeof(s->defs[0].name), "%.255s", cap);
                    snprintf(s->defs[s->ndefs].upper, sizeof(s->defs[0].upper), "%.255s", cap);
                    str_upper(s->defs[s->ndefs].upper);
                    s->defs[s->ndefs].file = xstrdup(rel_of(path, s->root));
                    s->defs[s->ndefs].line = (long)k + 1;
                    s->ndefs++;
                }
            }
        }
        free(line);
    }
    free_lines(lines, nlines);
    s->nstack--;
    free(path);
}

static int cmp_defs(const void *a, const void *b)
{
    const struct def *x = a, *y = b;
    char lx[256], ly[256];
    int c;

    snprintf(lx, sizeof(lx), "%s", x->name);
    snprintf(ly, sizeof(ly), "%s", y->name);
    str_lower(lx);
    str_lower(ly);
    c = strcmp(lx, ly);
    if (c)
        return c;
    {
        char *fx = xstrdup(x->file), *fy = xstrdup(y->file);
        str_lower(fx);
        str_lower(fy);
        c = strcmp(fx, fy);
        free(fx);
        free(fy);
    }
    if (c)
        return c;
    return x->line < y->line ? -1 : (x->line > y->line);
}

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

Json *macros_scan_existing(const char *config_dir, char *err, size_t errsz)
{
    struct scan s;
    char *root = resolve_path(config_dir), entry_in[PATH_MAX + 16], *entry;
    Json *res, *macros, *files, *dups;
    size_t k, q, dupn = 0;
    char **dupnames = NULL;

    snprintf(entry_in, sizeof(entry_in), "%s/printer.cfg", root);
    entry = resolve_path(entry_in);
    if (!inside(entry, root)) {
        snprintf(err, errsz, "Entry configuration must be inside the Klipper config directory");
        free(root);
        free(entry);
        return NULL;
    }
    if (!is_file(entry)) {
        snprintf(err, errsz, "[Errno 2] No such file or directory: '%s'", entry);
        free(root);
        free(entry);
        return NULL;
    }

    memset(&s, 0, sizeof(s));
    s.root = root;
    s.warnings = jarr();
    visit(&s, entry, 0);

    /* discovery-order index / count per command name, then sort for output */
    for (k = 0; k < s.ndefs; k++) {
        size_t before = 0, total = 0;
        for (q = 0; q < s.ndefs; q++) {
            if (strcmp(s.defs[q].upper, s.defs[k].upper) != 0)
                continue;
            total++;
            if (q < k)
                before++;
        }
        s.defs[k].index = before + 1;
        s.defs[k].count = total;
        if (total > 1 && before == 0) {
            dupnames = realloc(dupnames, (dupn + 1) * sizeof(*dupnames));
            dupnames[dupn++] = xstrdup(s.defs[k].upper);
        }
    }
    qsort(dupnames, dupn, sizeof(*dupnames), cmp_str);
    qsort(s.defs, s.ndefs, sizeof(*s.defs), cmp_defs);

    macros = jarr();
    for (k = 0; k < s.ndefs; k++) {
        Json *m = jobj();
        jset(m, "name", jstr(s.defs[k].name));
        jset(m, "file", jstr(s.defs[k].file));
        jset(m, "line", jint(s.defs[k].line));
        jset(m, "duplicated", jbool(s.defs[k].count > 1));
        jset(m, "definition_index", jint((long long)s.defs[k].index));
        jset(m, "definition_count", jint((long long)s.defs[k].count));
        jpush(macros, m);
        free(s.defs[k].file);
    }
    free(s.defs);

    files = jarr();
    for (k = 0; k < s.nfiles; k++)
        jpush(files, jstr(rel_of(s.files[k], root)));
    dups = jarr();
    for (k = 0; k < dupn; k++) {
        jpush(dups, jstr(dupnames[k]));
        free(dupnames[k]);
    }
    free(dupnames);

    res = jobj();
    jset(res, "entry_file", jstr(rel_of(entry, root)));
    jset(res, "files", files);
    jset(res, "macros", macros);
    jset(res, "warnings", s.warnings);
    jset(res, "file_count", jint((long long)s.nfiles));
    jset(res, "macro_definition_count", jint((long long)macros->len));
    jset(res, "duplicate_names", dups);

    for (k = 0; k < s.nfiles; k++)
        free(s.files[k]);
    free(s.files);
    for (k = 0; k < s.nseen; k++)
        free(s.seen[k].file);
    free(s.seen);
    free(s.stack);
    free(root);
    free(entry);
    return res;
}

/* ---------------- custom macros ---------------- */

static int name_ok(const char *n) { return match_name(n, 1, 1, 64); }

static int custom_paths(const char *config_dir, char **root_out, char **file_out, char *err, size_t errsz)
{
    char *root = resolve_path(config_dir), cf[PATH_MAX + 32], *file;

    snprintf(cf, sizeof(cf), "%s/notifier/notifier.cfg", root);
    file = resolve_path(cf);
    if (!inside(file, root)) {
        snprintf(err, errsz, "Custom macro file must remain inside the Klipper config directory");
        free(root);
        free(file);
        return -1;
    }
    *root_out = root;
    *file_out = file;
    return 0;
}

/* ^\s*\[([^\]]+)\]\s*(?:[#;].*)?$ -> trimmed section name */
static int parse_section(const char *line, char *out, size_t sz)
{
    const char *p = skipws(line), *r;
    size_t n;

    if (*p != '[')
        return 0;
    p++;
    r = strchr(p, ']');
    if (!r || r == p || !tail_ok(r + 1))
        return 0;
    n = (size_t)(r - p);
    if (n >= sz)
        n = sz - 1;
    memcpy(out, p, n);
    out[n] = '\0';
    str_trim(out);
    return 1;
}

/* ^gcode_macro\s+(.+?)$ fullmatch, case-insens -> name */
static int macro_section(const char *section, const char **name)
{
    const char *p;
    if (strncasecmp(section, "gcode_macro", 11) != 0 || !isspace((unsigned char)section[11]))
        return 0;
    p = skipws(section + 11);
    if (!*p)
        return 0;
    *name = p;
    return 1;
}

Json *macros_read_custom(const char *config_dir, char *err, size_t errsz)
{
    char *root, *path, *text;
    char **lines;
    size_t nlines, k;
    Json *result = jarr();
    char *cur_name = NULL;
    SB cur;

    if (custom_paths(config_dir, &root, &path, err, errsz) != 0) {
        json_free(result);
        return NULL;
    }
    free(root);
    text = read_file(path, NULL, 8 * 1024 * 1024);
    free(path);
    if (!text)
        return result; /* missing file -> [] */

    lines = split_lines(text, &nlines);
    free(text);
    sb_init(&cur);

#define FLUSH()                                                                                      \
    do {                                                                                             \
        if (cur_name) {                                                                              \
            Json *m = jobj();                                                                        \
            size_t cl = cur.n;                                                                       \
            char *c = sb_take(&cur);                                                                 \
            while (cl > 0 && isspace((unsigned char)c[cl - 1]))                                      \
                c[--cl] = '\0';                                                                      \
            jset(m, "name", jstr(cur_name));                                                         \
            jset(m, "content", jstr(c));                                                             \
            jpush(result, m);                                                                        \
            free(c);                                                                                 \
            free(cur_name);                                                                          \
            cur_name = NULL;                                                                         \
        }                                                                                            \
    } while (0)

    for (k = 0; k < nlines; k++) {
        char section[512];
        if (parse_section(lines[k], section, sizeof(section))) {
            const char *name;
            FLUSH();
            if (macro_section(section, &name)) {
                if (!name_ok(name)) {
                    snprintf(err, errsz, "Invalid macro name in notifier.cfg: %s", name);
                    free_lines(lines, nlines);
                    json_free(result);
                    sb_free(&cur);
                    return NULL;
                }
                cur_name = xstrdup(name);
                sb_init(&cur);
                sb_add(&cur, lines[k]);
            }
        } else if (cur_name) {
            sb_add(&cur, "\n");
            sb_add(&cur, lines[k]);
        }
    }
    FLUSH();
    free_lines(lines, nlines);
    sb_free(&cur);
    return result;
}

static int validate_macro_text(const char *name_in, const Json *content_j, char **out, char *err, size_t errsz)
{
    char *name = xstrdup(name_in), **lines, section[512];
    const char *content, *actual;
    size_t nlines;
    char *copy, *first;

    str_trim(name);
    if (!name_ok(name)) {
        snprintf(err, errsz, "Macro name may contain only letters, numbers, underscore, dot and hyphen");
        free(name);
        return -1;
    }
    if (!content_j || content_j->t != J_STR) {
        snprintf(err, errsz, "Macro configuration cannot be empty");
        free(name);
        return -1;
    }
    content = content_j->s;
    copy = xstrdup(content);
    first = xstrdup(copy);
    str_trim(first);
    if (!*first) {
        snprintf(err, errsz, "Macro configuration cannot be empty");
        free(name); free(copy); free(first);
        return -1;
    }
    free(first);
    if (content_j->len > 32768) {
        snprintf(err, errsz, "Macro configuration is too large");
        free(name); free(copy);
        return -1;
    }
    lines = split_lines(content, &nlines);
    first = xstrdup(nlines ? lines[0] : "");
    str_trim(first);
    if (!parse_section(first, section, sizeof(section)) || !macro_section(section, &actual)) {
        snprintf(err, errsz, "Content must start with [gcode_macro NAME]");
        goto fail;
    }
    if (strcmp(actual, name) != 0) {
        snprintf(err, errsz, "Macro section name does not match the selected macro");
        goto fail;
    }
    if (memchr(content_j->s, '\0', content_j->len) != NULL || strlen(content) != content_j->len) {
        snprintf(err, errsz, "NUL characters are not allowed");
        goto fail;
    }
    {
        size_t cl = strlen(copy);
        while (cl > 0 && isspace((unsigned char)copy[cl - 1]))
            copy[--cl] = '\0';
        *out = malloc(cl + 2);
        memcpy(*out, copy, cl);
        (*out)[cl] = '\n';
        (*out)[cl + 1] = '\0';
    }
    free_lines(lines, nlines);
    free(first); free(name); free(copy);
    return 0;
fail:
    free_lines(lines, nlines);
    free(first); free(name); free(copy);
    return -1;
}

Json *macros_save_custom(const char *config_dir, const Json *macros, char *err, size_t errsz)
{
    char *root, *path, **names = NULL, **contents = NULL, *dirbuf, *slash;
    size_t k, q, n = 0;
    SB out;
    struct stat st;
    mode_t mode = 0600;
    char tmpl[PATH_MAX + 64];
    int fd;
    Json *res;

    if (!macros || macros->t != J_ARR) {
        snprintf(err, errsz, "Macros must be a list");
        return NULL;
    }
    if (custom_paths(config_dir, &root, &path, err, errsz) != 0)
        return NULL;
    free(root);

    for (k = 0; k < macros->len; k++) {
        const Json *item = macros->items[k];
        const Json *nm;
        char *name, *content = NULL;

        if (!item || item->t != J_OBJ) {
            snprintf(err, errsz, "Each macro must be an object");
            goto bad;
        }
        nm = jget(item, "name");
        name = xstrdup(nm && nm->t == J_STR ? nm->s : "");
        str_trim(name);
        if (validate_macro_text(name, jget(item, "content") ? jget(item, "content") : NULL, &content, err, errsz) != 0) {
            free(name);
            goto bad;
        }
        {
            char *lk = xstrdup(name);
            str_lower(lk);
            for (q = 0; q < n; q++) {
                char *other = xstrdup(names[q]);
                str_lower(other);
                if (strcmp(other, lk) == 0) {
                    snprintf(err, errsz, "Duplicate custom macro name: %s", name);
                    free(other); free(lk); free(name); free(content);
                    goto bad;
                }
                free(other);
            }
            free(lk);
        }
        names = realloc(names, (n + 1) * sizeof(*names));
        contents = realloc(contents, (n + 1) * sizeof(*contents));
        names[n] = name;
        contents[n] = content;
        n++;
    }

    sb_init(&out);
    sb_add(&out, "# OpenCreator Notifier\n# Plugin-managed custom notification macros.\n"
                 "# Changes made here are managed by the OpenCreator Notifier UI.\n");
    if (n)
        sb_add(&out, "\n");
    for (k = 0; k < n; k++) {
        sb_add(&out, contents[k]);
        if (k != n - 1)
            sb_add(&out, "\n");
    }

    dirbuf = xstrdup(path);
    slash = strrchr(dirbuf, '/');
    if (slash)
        *slash = '\0';
    mkdir_p(dirbuf, 0755);
    if (stat(path, &st) == 0)
        mode = st.st_mode & 0777;
    snprintf(tmpl, sizeof(tmpl), "%s/.notifier-XXXXXX.tmp", dirbuf);
    fd = mkstemps(tmpl, 4);
    free(dirbuf);
    if (fd < 0) {
        snprintf(err, errsz, "%s", strerror(errno));
        sb_free(&out);
        goto bad;
    }
    {
        size_t off = 0;
        while (off < out.n) {
            ssize_t w = write(fd, out.p + off, out.n - off);
            if (w < 0 && errno == EINTR)
                continue;
            if (w <= 0) {
                snprintf(err, errsz, "%s", strerror(errno));
                close(fd);
                unlink(tmpl);
                sb_free(&out);
                goto bad;
            }
            off += (size_t)w;
        }
    }
    fsync(fd);
    fchmod(fd, mode);
    close(fd);
    if (rename(tmpl, path) != 0) {
        snprintf(err, errsz, "%s", strerror(errno));
        unlink(tmpl);
        sb_free(&out);
        goto bad;
    }

    res = jobj();
    jset(res, "ok", jbool(1));
    jset(res, "count", jint((long long)n));
    jset(res, "path", jstr(path));
    jset(res, "bytes", jint((long long)out.n));
    sb_free(&out);
    for (k = 0; k < n; k++) {
        free(names[k]);
        free(contents[k]);
    }
    free(names);
    free(contents);
    free(path);
    return res;

bad:
    for (k = 0; k < n; k++) {
        free(names[k]);
        free(contents[k]);
    }
    free(names);
    free(contents);
    free(path);
    return NULL;
}

int macros_delete_custom(const char *config_dir, const char *name_in, char *err, size_t errsz)
{
    Json *all = macros_read_custom(config_dir, err, errsz), *kept, *res;
    char *name = xstrdup(name_in), *lname;
    size_t k;

    if (!all) {
        free(name);
        return -1;
    }
    str_trim(name);
    lname = xstrdup(name);
    str_lower(lname);
    kept = jarr();
    for (k = 0; k < all->len; k++) {
        char *other = xstrdup(jstr_or(all->items[k], "name", ""));
        str_lower(other);
        if (strcmp(other, lname) != 0)
            jpush(kept, json_dup(all->items[k]));
        free(other);
    }
    if (kept->len == all->len) {
        snprintf(err, errsz, "Custom macro not found: %s", name);
        json_free(all); json_free(kept); free(name); free(lname);
        return -1;
    }
    res = macros_save_custom(config_dir, kept, err, errsz);
    json_free(all);
    json_free(kept);
    free(name);
    free(lname);
    if (!res)
        return -1;
    json_free(res);
    return 0;
}
