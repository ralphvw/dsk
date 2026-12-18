#include "render/math.h"

#include <ctype.h>
#include <string.h>

static const struct {
    const char *name;
    const char *glyph;
} SYMBOLS[] = {
    {"alpha", "α"},
    {"beta", "β"},
    {"gamma", "γ"},
    {"delta", "δ"},
    {"epsilon", "ε"},
    {"varepsilon", "ε"},
    {"zeta", "ζ"},
    {"eta", "η"},
    {"theta", "θ"},
    {"vartheta", "ϑ"},
    {"iota", "ι"},
    {"kappa", "κ"},
    {"lambda", "λ"},
    {"mu", "μ"},
    {"nu", "ν"},
    {"xi", "ξ"},
    {"pi", "π"},
    {"rho", "ρ"},
    {"sigma", "σ"},
    {"tau", "τ"},
    {"upsilon", "υ"},
    {"phi", "φ"},
    {"varphi", "φ"},
    {"chi", "χ"},
    {"psi", "ψ"},
    {"omega", "ω"},
    {"Gamma", "Γ"},
    {"Delta", "Δ"},
    {"Theta", "Θ"},
    {"Lambda", "Λ"},
    {"Xi", "Ξ"},
    {"Pi", "Π"},
    {"Sigma", "Σ"},
    {"Phi", "Φ"},
    {"Psi", "Ψ"},
    {"Omega", "Ω"},
    {"times", "×"},
    {"cdot", "·"},
    {"pm", "±"},
    {"mp", "∓"},
    {"div", "÷"},
    {"leq", "≤"},
    {"le", "≤"},
    {"geq", "≥"},
    {"ge", "≥"},
    {"neq", "≠"},
    {"ne", "≠"},
    {"approx", "≈"},
    {"equiv", "≡"},
    {"sim", "∼"},
    {"simeq", "≃"},
    {"cong", "≅"},
    {"propto", "∝"},
    {"infty", "∞"},
    {"partial", "∂"},
    {"nabla", "∇"},
    {"sum", "∑"},
    {"prod", "∏"},
    {"int", "∫"},
    {"iint", "∬"},
    {"oint", "∮"},
    {"in", "∈"},
    {"notin", "∉"},
    {"ni", "∋"},
    {"subset", "⊂"},
    {"subseteq", "⊆"},
    {"supset", "⊃"},
    {"supseteq", "⊇"},
    {"cup", "∪"},
    {"cap", "∩"},
    {"setminus", "∖"},
    {"emptyset", "∅"},
    {"varnothing", "∅"},
    {"forall", "∀"},
    {"exists", "∃"},
    {"neg", "¬"},
    {"lnot", "¬"},
    {"land", "∧"},
    {"wedge", "∧"},
    {"lor", "∨"},
    {"vee", "∨"},
    {"oplus", "⊕"},
    {"otimes", "⊗"},
    {"to", "→"},
    {"rightarrow", "→"},
    {"leftarrow", "←"},
    {"gets", "←"},
    {"Rightarrow", "⇒"},
    {"Leftarrow", "⇐"},
    {"leftrightarrow", "↔"},
    {"Leftrightarrow", "⇔"},
    {"iff", "⇔"},
    {"implies", "⟹"},
    {"mapsto", "↦"},
    {"uparrow", "↑"},
    {"downarrow", "↓"},
    {"ldots", "…"},
    {"dots", "…"},
    {"cdots", "⋯"},
    {"vdots", "⋮"},
    {"circ", "∘"},
    {"bullet", "•"},
    {"star", "⋆"},
    {"degree", "°"},
    {"angle", "∠"},
    {"perp", "⊥"},
    {"parallel", "∥"},
    {"mid", "∣"},
    {"hbar", "ℏ"},
    {"ell", "ℓ"},
    {"Re", "ℜ"},
    {"Im", "ℑ"},
    {"aleph", "ℵ"},
    {"prime", "′"},
    {"langle", "⟨"},
    {"rangle", "⟩"},
    {"lceil", "⌈"},
    {"rceil", "⌉"},
    {"lfloor", "⌊"},
    {"rfloor", "⌋"},
    {"quad", "  "},
    {"qquad", "    "},
    {",", " "},
    {";", " "},
    {":", " "},
    {" ", " "},
    {"!", ""},
    {"left", ""},
    {"right", ""},
    {"big", ""},
    {"Big", ""},
    {"bigg", ""},
    {"displaystyle", ""},
    {"limits", ""},
    {"{", "{"},
    {"}", "}"},
    {"%", "%"},
    {"$", "$"},
    {"#", "#"},
    {"&", "&"},
    {"_", "_"},
    {"\\", " "},
    {"|", "‖"},
};

/* Operator names that print as upright words. */
static const char *WORDS[] = {"sin",    "cos",  "tan",  "cot",  "sec", "csc", "arcsin", "arccos",
                              "arctan", "sinh", "cosh", "tanh", "log", "ln",  "lg",     "exp",
                              "lim",    "max",  "min",  "sup",  "inf", "det", "gcd",    "deg",
                              "dim",    "ker",  "arg",  "Pr",   "mod"};

/* Commands whose single argument is printed as-is. */
static const char *PASS_ARG[] = {"text",   "mathrm",       "mathit",   "mathbf",    "mathsf",
                                 "mathtt", "operatorname", "textbf",   "textit",    "boldsymbol",
                                 "bm",     "mbox",         "hat",      "bar",       "vec",
                                 "tilde",  "dot",          "overline", "underline", "widehat"};

/* Characters with Unicode super/subscript forms. A script converts only if all of it does. */
static const char SCRIPT_CHARS[] = "0123456789+-=()niaehijklmoprstuvx";
static const char *SUPER[] = {"⁰",  "¹",  "²",  "³",  "⁴",  "⁵",  "⁶",  "⁷",  "⁸",  "⁹",  "⁺",
                              "⁻",  "⁼",  "⁽",  "⁾",  "ⁿ",  "ⁱ",  NULL, NULL, NULL, NULL, NULL,
                              NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL};
static const char *SUB[] = {"₀", "₁", "₂", "₃", "₄", "₅", "₆", "₇", "₈", "₉", "₊",
                            "₋", "₌", "₍", "₎", "ₙ", "ᵢ", "ₐ", "ₑ", "ₕ", "ᵢ", "ⱼ",
                            "ₖ", "ₗ", "ₘ", "ₒ", "ₚ", "ᵣ", "ₛ", "ₜ", "ᵤ", "ᵥ", "ₓ"};

typedef struct {
    str s;
    size_t i;
    int depth;
} parser;

static void convert_seq(parser *p, buf *out, bool stop_at_brace);

static str read_command(parser *p) {
    size_t start = p->i;
    if (p->i < p->s.n && isalpha((unsigned char)p->s.p[p->i])) {
        while (p->i < p->s.n && isalpha((unsigned char)p->s.p[p->i]))
            p->i++;
    } else if (p->i < p->s.n) {
        p->i++; /* a one-character control symbol like \, or \{ */
    }
    return str_sub(p->s, start, p->i);
}

static void skip_spaces(parser *p) {
    while (p->i < p->s.n && p->s.p[p->i] == ' ')
        p->i++;
}

/* One argument: a {group}, a \command, or a single character. */
static void convert_arg(parser *p, buf *out) {
    skip_spaces(p);
    if (p->i >= p->s.n) return;
    char c = p->s.p[p->i];
    if (c == '{') {
        p->i++;
        convert_seq(p, out, true);
        if (p->i < p->s.n && p->s.p[p->i] == '}') p->i++;
        return;
    }
    if (c == '\\') {
        size_t start = p->i;
        p->i++;
        read_command(p);
        parser sub = {str_sub(p->s, start, p->i), 0, p->depth};
        convert_seq(&sub, out, false);
        return;
    }
    size_t k = 1;
    while (p->i + k < p->s.n && ((unsigned char)p->s.p[p->i + k] & 0xC0) == 0x80)
        k++;
    buf_append(out, p->s.p + p->i, k);
    p->i += k;
}

static bool is_simple(str s) {
    int width = 0;
    for (size_t i = 0; i < s.n; i++) {
        unsigned char c = (unsigned char)s.p[i];
        if (c == ' ' || c == '+' || c == '-' || c == '/' || c == '=' || c == ',') return false;
        if ((c & 0xC0) != 0x80) width++;
    }
    return width <= 1 || (s.n && strspn(s.p, "0123456789.") == s.n) ||
           strspn(s.p, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") == s.n;
}

static void append_maybe_paren(buf *out, str s) {
    bool paren = !is_simple(s);
    if (paren) buf_putc(out, '(');
    buf_append_str(out, s);
    if (paren) buf_putc(out, ')');
}

static bool script_chars(str s, const char *const *table, buf *out) {
    if (s.n > 12) return false;
    const char *glyphs[12];
    for (size_t i = 0; i < s.n; i++) {
        const char *at = s.p[i] ? strchr(SCRIPT_CHARS, s.p[i]) : NULL;
        if (!at || !table[at - SCRIPT_CHARS]) return false;
        glyphs[i] = table[at - SCRIPT_CHARS];
    }
    for (size_t i = 0; i < s.n; i++)
        buf_puts(out, glyphs[i]);
    return true;
}

static void convert_script(parser *p, buf *out, bool super) {
    buf arg = {0};
    convert_arg(p, &arg);
    str a = buf_str(&arg);
    if (super && str_eq(a, S("\xE2\x80\xB2"))) { /* x^\prime */
        buf_append_str(out, a);
    } else if (super &&
               (str_eq(a, S("T")) || str_eq(a, S("*")) || str_eq(a, S("+")) || str_eq(a, S("-")))) {
        buf_puts(out, str_eq(a, S("T"))   ? "ᵀ"
                      : str_eq(a, S("*")) ? "*"
                      : str_eq(a, S("+")) ? "⁺"
                                          : "⁻");
    } else if (!a.n || !script_chars(a, super ? SUPER : SUB, out)) {
        buf_putc(out, super ? '^' : '_');
        append_maybe_paren(out, a);
    }
    buf_free(&arg);
}

static const char *double_struck(char c) {
    switch (c) {
    case 'R': return "ℝ";
    case 'N': return "ℕ";
    case 'Z': return "ℤ";
    case 'Q': return "ℚ";
    case 'C': return "ℂ";
    case 'P': return "ℙ";
    case 'E': return "𝔼";
    default: return NULL;
    }
}

static void convert_command(parser *p, buf *out) {
    str cmd = read_command(p);
    if (str_eq(cmd, S("frac")) || str_eq(cmd, S("dfrac")) || str_eq(cmd, S("tfrac"))) {
        buf num = {0}, den = {0};
        convert_arg(p, &num);
        convert_arg(p, &den);
        append_maybe_paren(out, buf_str(&num));
        buf_putc(out, '/');
        append_maybe_paren(out, buf_str(&den));
        buf_free(&num);
        buf_free(&den);
        return;
    }
    if (str_eq(cmd, S("sqrt"))) {
        buf arg = {0};
        skip_spaces(p);
        if (p->i < p->s.n && p->s.p[p->i] == '[') { /* \sqrt[n]{x}: keep the index */
            size_t close = p->i;
            while (close < p->s.n && p->s.p[close] != ']')
                close++;
            buf_append(out, p->s.p + p->i + 1, close > p->i ? close - p->i - 1 : 0);
            p->i = MIN(close + 1, p->s.n);
        }
        convert_arg(p, &arg);
        buf_puts(out, "√");
        append_maybe_paren(out, buf_str(&arg));
        buf_free(&arg);
        return;
    }
    if (str_eq(cmd, S("binom"))) {
        buf n = {0}, k = {0};
        convert_arg(p, &n);
        convert_arg(p, &k);
        buf_printf(out, "C(%.*s, %.*s)", (int)n.len, buf_str(&n).p, (int)k.len, buf_str(&k).p);
        buf_free(&n);
        buf_free(&k);
        return;
    }
    if (str_eq(cmd, S("mathbb")) || str_eq(cmd, S("mathcal")) || str_eq(cmd, S("mathfrak"))) {
        buf arg = {0};
        convert_arg(p, &arg);
        const char *g = arg.len == 1 ? double_struck(arg.data[0]) : NULL;
        if (g)
            buf_puts(out, g);
        else
            buf_append_str(out, buf_str(&arg));
        buf_free(&arg);
        return;
    }
    for (size_t i = 0; i < ARRAY_LEN(PASS_ARG); i++) {
        if (str_eq(cmd, str_from(PASS_ARG[i]))) {
            convert_arg(p, out);
            return;
        }
    }
    for (size_t i = 0; i < ARRAY_LEN(WORDS); i++) {
        if (str_eq(cmd, str_from(WORDS[i]))) {
            buf_append_str(out, cmd);
            return;
        }
    }
    for (size_t i = 0; i < ARRAY_LEN(SYMBOLS); i++) {
        if (str_eq(cmd, str_from(SYMBOLS[i].name))) {
            buf_puts(out, SYMBOLS[i].glyph);
            return;
        }
    }
    buf_putc(out, '\\'); /* unknown: keep it, and its argument, visible rather than guess */
    buf_append_str(out, cmd);
    if (p->i < p->s.n && p->s.p[p->i] == '{') {
        buf_putc(out, '{');
        convert_arg(p, out);
        buf_putc(out, '}');
    }
}

static void convert_seq(parser *p, buf *out, bool stop_at_brace) {
    if (++p->depth > 32) { /* pathological nesting: copy the rest verbatim */
        buf_append_str(out, str_sub(p->s, p->i, p->s.n));
        p->i = p->s.n;
        p->depth--;
        return;
    }
    while (p->i < p->s.n) {
        char c = p->s.p[p->i];
        if (c == '}') {
            if (stop_at_brace) break;
            p->i++;
            continue;
        }
        if (c == '{') {
            p->i++;
            convert_seq(p, out, true);
            if (p->i < p->s.n && p->s.p[p->i] == '}') p->i++;
        } else if (c == '\\') {
            p->i++;
            convert_command(p, out);
        } else if (c == '^' || c == '_') {
            p->i++;
            convert_script(p, out, c == '^');
        } else if (c == '&') {
            p->i++; /* alignment marks in aligned environments */
        } else if (c == '~') {
            p->i++;
            buf_putc(out, ' ');
        } else {
            buf_putc(out, c);
            p->i++;
        }
    }
    p->depth--;
}

void math_to_unicode(str tex, buf *out) {
    parser p = {tex, 0, 0};
    convert_seq(&p, out, false);
}

void math_normalize_delimiters(str md, buf *out) {
    bool fenced = false;
    size_t i = 0;
    while (i < md.n) {
        bool line_start = i == 0 || md.p[i - 1] == '\n';
        if (line_start) {
            size_t j = i;
            while (j < md.n && j - i < 4 && md.p[j] == ' ')
                j++;
            if (j + 3 <= md.n &&
                (memcmp(md.p + j, "```", 3) == 0 || memcmp(md.p + j, "~~~", 3) == 0))
                fenced = !fenced;
        }
        if (fenced) {
            buf_putc(out, md.p[i++]);
            continue;
        }
        char c = md.p[i];
        if (c == '`') { /* copy a code span untouched */
            size_t ticks = 0;
            while (i + ticks < md.n && md.p[i + ticks] == '`')
                ticks++;
            size_t j = i + ticks, close = 0;
            while (j < md.n) {
                size_t run = 0;
                while (j + run < md.n && md.p[j + run] == '`')
                    run++;
                if (run == ticks) {
                    close = j + run;
                    break;
                }
                j += run ? run : 1;
            }
            size_t end = close ? close : i + ticks;
            buf_append(out, md.p + i, end - i);
            i = end;
            continue;
        }
        if (c == '\\' && i + 1 < md.n && (md.p[i + 1] == '(' || md.p[i + 1] == '[')) {
            bool display = md.p[i + 1] == '[';
            const char *closer = display ? "\\]" : "\\)";
            const char *end = NULL;
            for (size_t j = i + 2; j + 1 < md.n; j++)
                if (md.p[j] == '\\' && md.p[j + 1] == closer[1]) {
                    end = md.p + j;
                    break;
                }
            if (end) {
                str inner = str_sub(md, i + 2, (size_t)(end - md.p));
                /* trim so "$ x $" doesn't defeat the parser's flanking rules */
                while (inner.n && (inner.p[0] == ' ' || inner.p[0] == '\n'))
                    inner = str_sub(inner, 1, inner.n);
                while (inner.n && (inner.p[inner.n - 1] == ' ' || inner.p[inner.n - 1] == '\n'))
                    inner.n--;
                const char *d = display ? "$$" : "$";
                buf_puts(out, d);
                for (size_t k = 0; k < inner.n; k++) /* display math stays on one line */
                    buf_putc(out, inner.p[k] == '\n' ? ' ' : inner.p[k]);
                buf_puts(out, d);
                i = (size_t)(end - md.p) + 2;
                continue;
            }
        }
        buf_putc(out, c);
        i++;
    }
}
