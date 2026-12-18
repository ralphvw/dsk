#include "render/highlight.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/*
 * One generic lexer, configured per language: comments, strings, numbers,
 * keywords and types. Not a parser; just enough to make code easy to scan.
 */
typedef struct {
    const char *names; /* space-separated aliases */
    const char *line_comment;
    const char *line_comment2;
    const char *block_open, *block_close;
    const char *quotes; /* string delimiters */
    bool triple_quotes; /* python-style """ strings */
    bool preproc;       /* '#' at line start is a directive (C family) */
    bool dollar_vars;   /* $name in shells */
    const char *keywords;
    const char *types;
    bool word_comments; /* the comment marker counts only at the start of a word */
} lang_def;

#define C_TYPES                                                                                    \
    " void char short int long float double signed unsigned bool size_t ssize_t uint8_t uint16_t " \
    "uint32_t uint64_t int8_t int16_t int32_t int64_t uintptr_t intptr_t FILE NULL true false "
#define C_KEYWORDS                                                                                 \
    " if else for while do switch case default break continue return goto struct union enum "      \
    "typedef static extern const volatile inline register sizeof restrict _Noreturn _Alignof "

static const lang_def LANGS[] = {
    {" c h ", "//", NULL, "/*", "*/", "\"'", false, true, false, C_KEYWORDS, C_TYPES, false},
    {" cpp c++ cc cxx hpp hh hxx ", "//", NULL, "/*", "*/", "\"'", false, true, false,
     C_KEYWORDS " class public private protected virtual override final template typename "
                "namespace using new delete try catch throw noexcept constexpr consteval auto "
                "decltype operator friend explicit mutable this co_await co_return co_yield ",
     C_TYPES " std string vector map unique_ptr shared_ptr nullptr ", false},
    {" python py ", "#", NULL, NULL, NULL, "\"'", true, false, false,
     " def class return if elif else for while in not and or is import from as with try except "
     "finally raise pass break continue lambda yield global nonlocal async await del assert match "
     "case ",
     " None True False self int str float list dict set tuple bool bytes object type print len "
     "range ",
     false},
    {" javascript js jsx mjs typescript ts tsx ", "//", NULL, "/*", "*/", "\"'`", false, false,
     false,
     " function return if else for while do switch case default break continue var let const new "
     "delete typeof instanceof in of class extends super this import export from as async await "
     "yield try catch finally throw interface type enum implements declare readonly public "
     "private protected static ",
     " null undefined true false number string boolean any unknown never void object Promise "
     "Array Map Set ",
     false},
    {" go golang ", "//", NULL, "/*", "*/", "\"'`", false, false, false,
     " func return if else for range switch case default break continue go defer select chan "
     "package import type struct interface map var const fallthrough goto ",
     " nil true false int int8 int16 int32 int64 uint uint8 uint16 uint32 uint64 float32 float64 "
     "string bool byte rune error any ",
     false},
    {" rust rs ", "//", NULL, "/*", "*/", "\"", false, false, false,
     " fn let mut return if else for while loop match in impl trait struct enum pub use mod crate "
     "self super where as ref move async await dyn unsafe const static type break continue ",
     " Self true false None Some Ok Err i8 i16 i32 i64 i128 isize u8 u16 u32 u64 u128 usize f32 "
     "f64 bool char str String Vec Option Result Box ",
     false},
    {" swift ", "//", NULL, "/*", "*/", "\"", false, false, false,
     " func let var return if else guard for while repeat in switch case default break continue "
     "struct class enum protocol extension import init deinit self super throws throw try catch "
     "async await some any where public private internal fileprivate static override mutating ",
     " nil true false Int Double Float String Bool Array Dictionary Set Optional Void ", false},
    {" java kotlin kt ", "//", NULL, "/*", "*/", "\"'", false, false, false,
     " class interface enum extends implements public private protected static final abstract "
     "return if else for while do switch case default break continue new try catch finally throw "
     "throws import package this super fun val var when is in object override ",
     " null true false void int long short byte char float double boolean String Integer List "
     "Map ",
     false},
    {" sh bash zsh shell fish ", "#", NULL, NULL, NULL, "\"'", false, false, true,
     " if then else elif fi for while until do done case esac in function return local export "
     "readonly set unset source exit ",
     " echo cd ls cat grep sed awk find make git rm cp mv mkdir sudo printf ", true},
    {" json jsonc ", "//", NULL, "/*", "*/", "\"", false, false, false, "", " true false null ",
     false},
    {" yaml yml toml ini ", "#", NULL, NULL, NULL, "\"'", false, false, false, "",
     " true false null yes no on off ", false},
    {" sql ", "--", NULL, "/*", "*/", "'\"", false, false, false,
     " select from where insert into values update set delete create table drop alter index join "
     "left right inner outer on group by order having limit offset as and or not null is in "
     "distinct union all primary key foreign references default ",
     " int integer text varchar bigint boolean timestamp date real ", false},
    {" lua ", "--", NULL, NULL, NULL, "\"'", false, false, false,
     " function local return if then else elseif end for while do repeat until in and or not "
     "break ",
     " nil true false ", false},
    {" make makefile mk cmake meson ", "#", NULL, NULL, NULL, "\"'", false, false, true,
     " if else endif ifeq ifneq include project executable library dependency foreach endforeach ",
     "", false},
};

static bool word_in(const char *list, const char *w, size_t n) {
    if (!list || !n || n > 40) return false;
    char key[44];
    key[0] = ' ';
    memcpy(key + 1, w, n);
    key[n + 1] = ' ';
    key[n + 2] = '\0';
    return strstr(list, key) != NULL;
}

static const lang_def *find_lang(str lang) {
    if (!lang.n || lang.n > 20) return NULL;
    char lower[24];
    for (size_t i = 0; i < lang.n; i++)
        lower[i] = (char)tolower((unsigned char)lang.p[i]);
    for (size_t i = 0; i < ARRAY_LEN(LANGS); i++)
        if (word_in(LANGS[i].names, lower, lang.n)) return &LANGS[i];
    return NULL;
}

static bool is_diff(str lang) {
    return str_eq(lang, S("diff")) || str_eq(lang, S("patch")) || str_eq(lang, S("udiff"));
}

static bool is_console(str lang) {
    return str_eq(lang, S("console")) || str_eq(lang, S("shell-session")) ||
           str_eq(lang, S("terminal")) || str_eq(lang, S("sh-session"));
}

static bool has_prefix(str s, size_t i, const char *p) {
    size_t n = strlen(p);
    return i + n <= s.n && memcmp(s.p + i, p, n) == 0;
}

/* Where the first line with something on it starts. */
static size_t first_content_line(str s) {
    size_t i = 0, line = 0;
    while (i < s.n && (s.p[i] == '\n' || s.p[i] == ' ')) {
        if (s.p[i] == '\n') line = i + 1;
        i++;
    }
    return line;
}

/* Untagged code that opens like a patch: git, diff -u, svn, or a bare hunk. */
static bool looks_like_diff(str s) {
    size_t i = first_content_line(s);
    return has_prefix(s, i, "diff --git ") || has_prefix(s, i, "--- ") ||
           has_prefix(s, i, "Index: ") || has_prefix(s, i, "@@ -");
}

static bool starts_with_prompt(str s, size_t i) {
    return has_prefix(s, i, "$ ") || has_prefix(s, i, "% ");
}

bool highlight_known(str lang) {
    return is_diff(lang) || is_console(lang) || find_lang(lang) != NULL;
}

typedef struct {
    hl_run *runs;
    size_t n, cap;
} run_list;

static void push(run_list *l, size_t off, size_t len, hl_kind kind) {
    if (!len) return;
    if (l->n && l->runs[l->n - 1].kind == kind &&
        l->runs[l->n - 1].off + l->runs[l->n - 1].len == off) {
        l->runs[l->n - 1].len += (uint32_t)len;
        return;
    }
    ARRAY_GROW(l->runs, l->cap, l->n + 1);
    l->runs[l->n++] = (hl_run){(uint32_t)off, (uint32_t)len, kind};
}

static bool starts(str s, size_t i, const char *tok) {
    size_t n = tok ? strlen(tok) : 0;
    return n && i + n <= s.n && memcmp(s.p + i, tok, n) == 0;
}

static size_t line_end(str s, size_t i) {
    while (i < s.n && s.p[i] != '\n')
        i++;
    return i;
}

/*
 * File headers run from a "diff"/"Index:" line (or the top) to the first hunk,
 * so a removed line that happens to start with "--" isn't taken for one.
 */
static void lex_diff(str s, run_list *out) {
    bool header = true;
    for (size_t i = 0; i < s.n;) {
        size_t e = line_end(s, i);
        hl_kind k = HL_PLAIN;
        if (starts(s, i, "diff ") || starts(s, i, "Index: ")) header = true;
        if (starts(s, i, "@@")) {
            header = false;
            k = HL_META;
        } else if (header) {
            k = HL_HEADER;
        } else if (e > i && s.p[i] == '+') {
            k = HL_ADDED;
        } else if (e > i && s.p[i] == '-') {
            k = HL_REMOVED;
        }
        push(out, i, e - i, k);
        if (e < s.n) push(out, e, 1, HL_PLAIN);
        i = e + 1;
    }
}

static bool ident_start(char c) {
    return isalpha((unsigned char)c) || c == '_';
}
static bool ident_char(char c) {
    return isalnum((unsigned char)c) || c == '_';
}

static void lex(const lang_def *L, str s, run_list *out) {
    bool line_start = true;
    size_t i = 0;
    while (i < s.n) {
        char c = s.p[i];
        size_t start = i;
        if (c == '\n') {
            push(out, i++, 1, HL_PLAIN);
            line_start = true;
            continue;
        }
        if (c == ' ' || c == '\t') {
            push(out, i++, 1, HL_PLAIN);
            continue;
        }
        if (L->preproc && line_start && c == '#') {
            i = line_end(s, i);
            push(out, start, i - start, HL_PREPROC);
            continue;
        }
        line_start = false;
        bool word_start = !L->word_comments || i == 0 || s.p[i - 1] == ' ' || s.p[i - 1] == '\t';
        if (word_start && (starts(s, i, L->line_comment) || starts(s, i, L->line_comment2))) {
            i = line_end(s, i);
            push(out, start, i - start, HL_COMMENT);
            continue;
        }
        if (starts(s, i, L->block_open)) {
            const char *end = NULL;
            size_t from = i + strlen(L->block_open), cl = strlen(L->block_close);
            for (size_t j = from; j + cl <= s.n; j++)
                if (memcmp(s.p + j, L->block_close, cl) == 0) {
                    end = s.p + j + cl;
                    break;
                }
            i = end ? (size_t)(end - s.p) : s.n;
            push(out, start, i - start, HL_COMMENT);
            continue;
        }
        if (L->triple_quotes && (starts(s, i, "\"\"\"") || starts(s, i, "'''"))) {
            char q[4] = {c, c, c, 0};
            i += 3;
            while (i < s.n && !starts(s, i, q))
                i++;
            i = MIN(i + 3, s.n);
            push(out, start, i - start, HL_STRING);
            continue;
        }
        if (strchr(L->quotes, c)) {
            i++;
            while (i < s.n && s.p[i] != c && (s.p[i] != '\n' || c == '`')) {
                if (s.p[i] == '\\' && i + 1 < s.n) i++;
                i++;
            }
            if (i < s.n && s.p[i] == c) i++;
            push(out, start, i - start, HL_STRING);
            continue;
        }
        if (isdigit((unsigned char)c) ||
            (c == '.' && i + 1 < s.n && isdigit((unsigned char)s.p[i + 1]))) {
            while (i < s.n && (isalnum((unsigned char)s.p[i]) || s.p[i] == '.' || s.p[i] == '_' ||
                               s.p[i] == '\''))
                i++;
            push(out, start, i - start, HL_NUMBER);
            continue;
        }
        if (L->dollar_vars && c == '$') {
            i++;
            if (i < s.n && s.p[i] == '{') {
                while (i < s.n && s.p[i] != '}' && s.p[i] != '\n')
                    i++;
                if (i < s.n && s.p[i] == '}') i++;
            } else {
                while (i < s.n && ident_char(s.p[i]))
                    i++;
            }
            push(out, start, i - start, HL_TYPE);
            continue;
        }
        if (ident_start(c)) {
            while (i < s.n && ident_char(s.p[i]))
                i++;
            size_t n = i - start;
            hl_kind k = word_in(L->keywords, s.p + start, n) ? HL_KEYWORD
                        : word_in(L->types, s.p + start, n)  ? HL_TYPE
                                                             : HL_PLAIN;
            push(out, start, n, k);
            continue;
        }
        push(out, i++, 1, HL_PLAIN);
    }
}

/* Lex `s[lo, hi)` as language L, appending runs at their offsets in `s`. */
static void lex_range(const lang_def *L, str s, size_t lo, size_t hi, run_list *out) {
    run_list tmp = {0};
    lex(L, str_sub(s, lo, hi), &tmp);
    for (size_t i = 0; i < tmp.n; i++)
        push(out, lo + tmp.runs[i].off, tmp.runs[i].len, tmp.runs[i].kind);
    free(tmp.runs);
}

/* "$ cmd" lines (and their backslash continuations) are commands; the rest is output. */
static void lex_console(str s, run_list *out) {
    const lang_def *sh = find_lang(S("sh"));
    bool continued = false;
    for (size_t i = 0; i < s.n;) {
        size_t e = line_end(s, i);
        if (continued || starts_with_prompt(s, i)) {
            size_t cmd = continued ? i : i + 1;
            if (!continued) push(out, i, 1, HL_PROMPT);
            lex_range(sh, s, cmd, e, out);
            continued = e > i && s.p[e - 1] == '\\';
        } else {
            push(out, i, e - i, HL_OUTPUT);
        }
        if (e < s.n) push(out, e, 1, HL_PLAIN);
        i = e + 1;
    }
}

size_t highlight(str lang, str code, hl_run **runs) {
    run_list out = {0};
    const lang_def *L = find_lang(lang);
    bool shell = L && L == find_lang(S("sh"));
    if (str_eq(lang, S("output")))
        push(&out, 0, code.n, HL_OUTPUT);
    else if (is_diff(lang) || (!lang.n && looks_like_diff(code)))
        lex_diff(code, &out);
    else if (is_console(lang) || (shell && starts_with_prompt(code, first_content_line(code))))
        lex_console(code, &out);
    else if (L)
        lex(L, code, &out);
    else
        push(&out, 0, code.n, HL_PLAIN);
    *runs = out.runs;
    return out.n;
}
