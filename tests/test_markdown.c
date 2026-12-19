#include "render/highlight.h"
#include "render/markdown.h"
#include "render/math.h"
#include "test.h"
#include "ui/theme.h"

#include <stdlib.h>

static rdoc doc;
static char joined[4096];

/* Render and join lines with '|', trailing spaces trimmed, for compact assertions. */
static const char *render(const char *md, int width) {
    md_render(str_from(md), width, &doc);
    joined[0] = '\0';
    buf line = {0};
    for (size_t i = 0; i < doc.lines.n; i++) {
        rdoc_line_text(&doc, i, &line);
        while (line.len && line.data[line.len - 1] == ' ')
            line.len--;
        if (i) strncat(joined, "|", sizeof(joined) - strlen(joined) - 1);
        strncat(joined, line.data ? line.data : "",
                MIN(line.len, sizeof(joined) - strlen(joined) - 1));
    }
    buf_free(&line);
    return joined;
}

#define CHECK_MD(md, width, expected) CHECK_STR(str_from(render((md), (width))), expected)

/* Style of the first span whose text contains `needle`. */
static style style_of(const char *needle) {
    for (size_t i = 0; i < doc.spans.n; i++) {
        str t = rdoc_span_text(&doc, &doc.spans.items[i]);
        size_t n = strlen(needle);
        for (size_t j = 0; j + n <= t.n; j++)
            if (memcmp(t.p + j, needle, n) == 0) return doc.spans.items[i].st;
    }
    return (style){0, 0, 0xFF};
}

static void paragraphs_and_inline(void) {
    CHECK_MD("hello world", 40, "hello world");
    CHECK_MD("one\ntwo\n\nthree", 40, "one two||three");
    CHECK_MD("a  \nb", 40, "a|b"); /* hard break */
    CHECK_MD("the quick brown fox jumps", 10, "the quick|brown fox|jumps");
    render("plain **bold** *it* `code` ~~gone~~ [link](http://x)", 80);
    CHECK(style_of("bold").attr & ATTR_BOLD);
    CHECK(style_of("it").attr & ATTR_ITALIC);
    CHECK_EQ(style_of("code").fg, THEME_ACCENT_HI);
    CHECK(style_of("gone").attr & ATTR_STRIKE);
    CHECK(style_of("link").attr & ATTR_UNDERLINE);
    CHECK_EQ(style_of("plain").attr, 0);
    CHECK_MD("AT&amp;T &#x1F40B; &lt;3 &bogus;", 40, "AT&T 🐋 <3 &bogus;");
    CHECK_MD("<b>raw</b>", 40, "<b>raw</b>"); /* HTML is shown, never interpreted */
    /* a cluster split by emphasis is measured as one: 👍 + skin tone in italics */
    render("aaaaaaaa👍*\xf0\x9f\x8f\xbd* x", 10);
    for (size_t l = 0; l < doc.lines.n; l++)
        CHECK(rdoc_line_width(&doc, l) <= 10);
}

static void headings_and_rules(void) {
    CHECK_MD("# Title\ntext", 40, "Title||text");
    render("## Sub", 40);
    CHECK(style_of("Sub").attr & ATTR_BOLD);
    render("### Small", 40);
    CHECK_EQ(style_of("Small").fg, THEME_SECONDARY);
    CHECK_MD("a\n\n---\n\nb", 12, "a||────────────||b");
}

static void lists(void) {
    CHECK_MD("- a\n- b", 40, "• a|• b");
    CHECK_MD("- a\n\n- b", 40, "• a||• b"); /* loose */
    CHECK_MD("3. x\n4. y", 40, "3. x|4. y");
    CHECK_MD("- a\n  - b\n    - c", 40, "• a|  ◦ b|    ▪ c");
    CHECK_MD("- [x] done\n- [ ] todo", 40, "✓ done|○ todo");
    CHECK_MD("- the quick brown fox", 12, "• the quick|  brown fox");
    CHECK_MD("para\n\n- a\n- b\n\nafter", 40, "para||• a|• b||after");
    CHECK_MD("1. one\n\n   more\n2. two", 40, "1. one||   more||2. two");
}

static void quotes_and_callouts(void) {
    CHECK_MD("> quoted", 40, "│ quoted");
    CHECK_MD("> a\n>\n> b", 40, "│ a|│|│ b");
    CHECK_MD("> one two three four", 12, "│ one two|│ three four");
    render("> wise", 40);
    CHECK(style_of("wise").attr & ATTR_ITALIC);
    CHECK_MD("> [!NOTE]\n> Heads up.", 40, "│ Note|│ Heads up.");
    CHECK_MD("> - x\n> - y", 40, "│ • x|│ • y");
}

static void code_blocks(void) {
    CHECK_MD("```\nplain\n```", 40, "│ plain");
    CHECK_MD("```c\nint x = 1; // one\n```", 40, "│ c|│ int x = 1; // one");
    CHECK(style_of("int").fg != style_of("x =").fg);
    CHECK(style_of("// one").attr & ATTR_ITALIC);
    CHECK_MD("```\n\tindented\n```", 40, "│     indented");
    /* long lines fold at the edge, or at a late space, and hang under their indent */
    CHECK_MD("```\n0123456789abcdef\n```", 12, "│ 0123456789|│   abcdef");
    CHECK_MD("```\n  aaaa bbbb cccc\n```", 14, "│   aaaa bbbb|│     cccc");
    CHECK_MD("```\nab cdefghijklmn\n```", 12, "│ ab cdefghi|│   jklmn"); /* early space: edge */
    CHECK_MD("```diff\n@@ -1 +1 @@\n+    xxxx yyyy\n```", 14,
             "│ diff|│ @@ -1 +1 @@|│ +    xxxx|│       yyyy"); /* hang capped at half */
    /* deep in quotes the code area is 2 columns: a folded wide glyph still fits */
    render(">>>>```\nab🐋🐋\n```", 12);
    for (size_t l = 0; l < doc.lines.n; l++)
        CHECK(rdoc_line_width(&doc, l) <= 12);
    CHECK_MD("text\n\n```\ncode\n```\n\nmore", 40, "text||│ code||more");
    CHECK_MD("- item\n\n  ```\n  x\n  ```", 40, "• item||  │ x");
    CHECK_MD("```py\nunfinished", 40, "│ py|│ unfinished"); /* still streaming */
}

static void diff_colors(void) {
    /* Fenced patches in markdown. */
    render("```diff\n@@ -1,2 +1,2 @@\n context\n-old line\n+new line\n```", 40);
    CHECK_EQ(style_of("-old line").fg, THEME_REMOVED);
    CHECK_EQ(style_of("+new line").fg, THEME_ADDED);
    CHECK(style_of("context").fg != THEME_REMOVED);
    CHECK(style_of("context").fg != THEME_ADDED);

    /* Tool previews and results render through md_render_code with lang "diff". */
    md_render_code(S("@@ -1 +1 @@\n-return 1;\n+return 2;\n"), S("diff"), 40, &doc);
    CHECK_EQ(style_of("-return 1;").fg, THEME_REMOVED);
    CHECK_EQ(style_of("+return 2;").fg, THEME_ADDED);
}

static void tables(void) {
    CHECK_MD("| a | bb |\n|---|---|\n| 1 | 2 |", 40, "a  bb|─  ──|1  2");
    CHECK_MD("| left | right |\n|:--|--:|\n| x | 7 |", 40, "left  right|────  ─────|x         7");
    CHECK_MD("| c |\n|:-:|\n| abcde |", 40, "  c|─────|abcde");
    /* too wide: the widest column wraps */
    CHECK_MD("| k | value |\n|---|---|\n| a | one two three |", 12,
             "k  value|─  ─────────|a  one two|   three");
    render("| H |\n|---|\n| x |", 40);
    CHECK(style_of("H").attr & ATTR_BOLD);
    CHECK_MD("| a | b |\n|---|---|\n| only |", 40, "a     b|────  ─|only");
    CHECK_MD("| a | b |\n|---|---|\n| | x |", 40, "a  b|─  ─|   x"); /* empty cell */
    /* narrow: rows become "header: value" lines */
    CHECK_MD("| k | v |\n|---|---|\n| alphabet | betamax |\n| x | y |", 12,
             "k: alphabet|v: betamax||k: x|v: y");
    /* deep nesting keeps content on screen by dropping inner margins */
    render("> - > 1. > - deep nested text here", 10);
    for (size_t l = 0; l < doc.lines.n; l++)
        CHECK(rdoc_line_width(&doc, l) <= 10);
}

static void math(void) {
    buf b = {0};
    struct {
        const char *tex, *want;
    } cases[] = {
        {"x^2 + y_1", "x² + y₁"},
        {"\\frac{a}{b}", "a/b"},
        {"\\frac{a+1}{2}", "(a+1)/2"},
        {"\\sqrt{x}", "√x"},
        {"\\alpha \\leq \\beta", "α ≤ β"},
        {"\\mathbb{R}^n", "ℝⁿ"},
        {"\\sum_{i=1}^{n} i", "∑ᵢ₌₁ⁿ i"},
        {"e^{i\\pi}", "e^(iπ)"},
        {"\\text{if } x", "if  x"},
        {"\\unknowncmd{x}", "\\unknowncmd{x}"},
        {"A^T", "Aᵀ"},
        {"\\left( x \\right)", "( x )"},
    };
    for (size_t i = 0; i < ARRAY_LEN(cases); i++) {
        buf_clear(&b);
        math_to_unicode(str_from(cases[i].tex), &b);
        CHECK_STR(buf_str(&b), cases[i].want);
    }
    buf_clear(&b);
    math_normalize_delimiters(S("a \\( x \\) b `\\(y\\)`\n```\n\\[z\\]\n```\n\\[ w \\]"), &b);
    CHECK_STR(buf_str(&b), "a $x$ b `\\(y\\)`\n```\n\\[z\\]\n```\n$$w$$");
    buf_free(&b);
    CHECK_MD("so $E = mc^2$ holds", 40, "so E = mc² holds");
    CHECK_MD("then \\(\\alpha\\) wins", 40, "then α wins");
    render("then $x$", 40);
    CHECK_EQ(style_of("x").attr & ATTR_ITALIC, ATTR_ITALIC);
}

/* The kind of run covering byte `off`. */
static hl_kind kind_at(const hl_run *runs, size_t n, size_t off) {
    for (size_t i = 0; i < n; i++)
        if (off >= runs[i].off && off < runs[i].off + runs[i].len) return runs[i].kind;
    return HL_COUNT;
}

static void highlighting(void) {
    hl_run *runs;
    str code = S("if (x) return \"s\"; // c\n#include <a>\n");
    size_t n = highlight(S("c"), code, &runs);
    size_t covered = 0;
    hl_kind first_kind = runs[0].kind;
    bool saw_string = false, saw_comment = false, saw_preproc = false;
    for (size_t i = 0; i < n; i++) {
        CHECK_EQ(runs[i].off, covered); /* runs tile the input exactly */
        covered += runs[i].len;
        saw_string |= runs[i].kind == HL_STRING;
        saw_comment |= runs[i].kind == HL_COMMENT;
        saw_preproc |= runs[i].kind == HL_PREPROC;
    }
    CHECK_EQ(covered, code.n);
    CHECK_EQ(first_kind, HL_KEYWORD);
    CHECK(saw_string && saw_comment && saw_preproc);
    free(runs);

    n = highlight(S("diff"), S("@@ -1 +1 @@\n-old\n+new\n"), &runs);
    CHECK_EQ(runs[0].kind, HL_META);
    bool added = false, removed = false;
    for (size_t i = 0; i < n; i++) {
        added |= runs[i].kind == HL_ADDED;
        removed |= runs[i].kind == HL_REMOVED;
    }
    CHECK(added && removed);
    free(runs);

    /* untagged patches are recognized; file headers end at the first hunk */
    str patch = S("diff --git a/x b/x\n--- a/x\n+++ b/x\n@@ -1 +1 @@\n--- a sql comment\n+new\n");
    n = highlight(S(""), patch, &runs);
    CHECK_EQ(runs[0].kind, HL_HEADER);
    hl_kind last_dashes = HL_PLAIN;
    for (size_t i = 0; i < n; i++)
        if (runs[i].len >= 3 && memcmp(patch.p + runs[i].off, "---", 3) == 0)
            last_dashes = runs[i].kind;
    CHECK_EQ(last_dashes, HL_REMOVED);
    free(runs);
    n = highlight(S(""), S("just text\n--- not a diff\n"), &runs);
    CHECK_EQ(n, 1);
    CHECK_EQ(runs[0].kind, HL_PLAIN);
    free(runs);

    /* shell sessions: prompt, command, output; continuations stay commands */
    str session = S("$ echo a#b \\\n  more\nhi\n");
    n = highlight(S("bash"), session, &runs);
    CHECK_EQ(runs[0].kind, HL_PROMPT);
    CHECK_EQ(kind_at(runs, n, 2), HL_TYPE);    /* echo */
    CHECK_EQ(kind_at(runs, n, 8), HL_PLAIN);   /* the # in a#b is not a comment */
    CHECK_EQ(kind_at(runs, n, 15), HL_PLAIN);  /* "more" continues the command */
    CHECK_EQ(kind_at(runs, n, 20), HL_OUTPUT); /* hi */
    free(runs);
    n = highlight(S("bash"), S("echo hi # note\n"), &runs); /* plain script: no prompts */
    CHECK(runs[0].kind != HL_PROMPT);
    CHECK_EQ(runs[n - 1].kind == HL_COMMENT || runs[n - 2].kind == HL_COMMENT, 1);
    free(runs);

    n = highlight(S("python"), S("def f():\n    \"\"\"doc\n    more\"\"\"\n"), &runs);
    CHECK_EQ(runs[0].kind, HL_KEYWORD);
    free(runs);
    n = highlight(S("klingon"), S("qapla'"), &runs);
    CHECK_EQ(n, 1);
    CHECK_EQ(runs[0].kind, HL_PLAIN);
    free(runs);
    CHECK(highlight_known(S("TS")));
    CHECK(!highlight_known(S("")));
}

static void survives_streaming_prefixes(void) {
    /* every prefix of a document must render without crashing */
    const char *md = "# T\n\n- [x] a **b\n  > q `c\n\n| x | y |\n|:-|-:|\n| 1 | 2\n\n```rust\nfn "
                     "main() {}\n```\n\\[ \\frac{1}{2} \\]";
    size_t n = strlen(md);
    for (size_t i = 0; i <= n; i++) {
        md_render(str_make(md, i), 30, &doc);
        for (size_t l = 0; l < doc.lines.n; l++)
            CHECK(rdoc_line_width(&doc, l) <= 30);
    }
}

static void finds_the_last_code_block(void) {
    str code = {0};
    CHECK(!md_last_code(S("no code here"), &code));
    CHECK(md_last_code(S("a\n```c\nint x;\n```\nb\n~~~\nlast\n  two\n~~~\nend"), &code));
    CHECK_STR(code, "last\n  two");
    CHECK(md_last_code(S("```\n```"), &code));
    CHECK_EQ(code.n, 0);
    CHECK(md_last_code(S("````md\n```\ninner\n```\n````"), &code)); /* longer fence wins */
    CHECK_STR(code, "```\ninner\n```");
    CHECK(md_last_code(S("```py\nprint(1)\n"), &code)); /* still streaming */
    CHECK_STR(code, "print(1)");
}

int main(void) {
    RUN(paragraphs_and_inline);
    RUN(headings_and_rules);
    RUN(lists);
    RUN(quotes_and_callouts);
    RUN(code_blocks);
    RUN(diff_colors);
    RUN(tables);
    RUN(math);
    RUN(highlighting);
    RUN(survives_streaming_prefixes);
    RUN(finds_the_last_code_block);
    rdoc_free(&doc);
    return TEST_EXIT();
}
