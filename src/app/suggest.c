#include "app/suggest.h"

#include "core/utf8.h"

#include <ctype.h>
#include <string.h>

#define SUGGEST_CONTEXT_BYTES 2400
#define SUGGEST_MESSAGE_BYTES 600
#define SUGGEST_SUMMARY_BYTES 800
#define SUGGEST_MAX_BYTES     120

static char SUGGEST_SYSTEM[] =
    "You suggest the next prompt the user might send to a coding agent. "
    "Reply with one short, concrete message in the user's voice and language, at most 10 words. "
    "Write only that message: no quotes, no explanation, no bullet list. "
    "If there is no useful next step, reply with an empty line.";

static str clip(str s, size_t max_bytes) {
    if (s.n <= max_bytes) return s;
    size_t at = 0;
    while (at < s.n) {
        int w;
        size_t k = utf8_grapheme(s, at, &w);
        if (!k || at + k > max_bytes) break;
        at += k;
    }
    return str_sub(s, 0, at);
}

static str trim(str s) {
    while (s.n && isspace((unsigned char)s.p[0])) {
        s.p++;
        s.n--;
    }
    while (s.n && isspace((unsigned char)s.p[s.n - 1]))
        s.n--;
    return s;
}

static str message_text(const llm_message *m) {
    if (m->content && *m->content) return str_from(m->content);
    if (m->summary && *m->summary) return str_from(m->summary);
    return S("");
}

static const char *role_label(llm_role role) {
    switch (role) {
    case LLM_USER: return "User";
    case LLM_ASSISTANT: return "Assistant";
    case LLM_TOOL: return "Tool";
    case LLM_SYSTEM: return "System";
    }
    return "Other";
}

/*
 * A conversation excerpt that ends at the newest message, capped so a long
 * session doesn't turn every suggestion into a large request.
 */
void suggest_user_prompt(const llm_message *history, size_t n, str summary, buf *out) {
    buf_clear(out);
    size_t start = n, used = 0;
    for (size_t i = n; i-- > 0;) {
        if (history[i].role == LLM_SYSTEM) continue;
        str text = message_text(&history[i]);
        if (!text.n) continue;
        size_t take = MIN(text.n, (size_t)SUGGEST_MESSAGE_BYTES);
        if (used && used + take + 16 > SUGGEST_CONTEXT_BYTES) break;
        used += take + 16;
        start = i;
    }
    if (start == n && !summary.n) return;

    buf_puts(out, "Recent conversation:\n");
    if (summary.n) {
        str s = clip(summary, SUGGEST_SUMMARY_BYTES);
        buf_puts(out, "Earlier summary: ");
        buf_append(out, s.p, s.n);
        buf_putc(out, '\n');
    }
    for (size_t i = start; i < n; i++) {
        if (history[i].role == LLM_SYSTEM) continue;
        str text = message_text(&history[i]);
        if (!text.n) continue;
        str line = clip(text, SUGGEST_MESSAGE_BYTES);
        buf_printf(out, "%s: ", role_label(history[i].role));
        buf_append(out, line.p, line.n);
        buf_putc(out, '\n');
    }
    buf_puts(out, "\nSuggest the user's next message.");
}

/* Pick the first useful line of a model reply and turn it into a plain prompt. */
bool suggest_clean(str raw, buf *out) {
    buf_clear(out);
    size_t at = 0;
    str line = S("");
    while (at < raw.n) {
        size_t end = at;
        while (end < raw.n && raw.p[end] != '\n')
            end++;
        line = trim(str_make(raw.p + at, end - at));
        if (line.n && !str_starts_with(line, S("```"))) break;
        line = S("");
        at = end + 1;
    }
    if (!line.n) return false;

    if (str_starts_with(line, S("• ")))
        line = trim(str_sub(line, strlen("• "), line.n));
    else if (line.n >= 2 && (line.p[0] == '-' || line.p[0] == '*') && line.p[1] == ' ')
        line = trim(str_sub(line, 2, line.n));
    else if (isdigit((unsigned char)line.p[0])) {
        size_t i = 0;
        while (i < line.n && isdigit((unsigned char)line.p[i]))
            i++;
        if (i + 1 < line.n && (line.p[i] == '.' || line.p[i] == ')') && line.p[i + 1] == ' ')
            line = trim(str_sub(line, i + 2, line.n));
    }
    if (line.n >= 2 && line.p[0] == line.p[line.n - 1] &&
        (line.p[0] == '"' || line.p[0] == '\'' || line.p[0] == '`'))
        line = trim(str_sub(line, 1, line.n - 1));

    line = trim(clip(line, SUGGEST_MAX_BYTES));
    if (!line.n) return false;
    buf_append(out, line.p, line.n);
    return true;
}

static void on_event(const llm_event *ev, void *ud) {
    suggester *s = ud;
    switch (ev->kind) {
    case LLM_EV_CONTENT: buf_append_str(&s->pending, ev->text); break;
    case LLM_EV_DONE:
        s->stream = NULL;
        if (!suggest_clean(buf_str(&s->pending), &s->text)) buf_clear(&s->text);
        buf_clear(&s->pending);
        if (s->ready) s->ready(s->ud, ev->usage);
        break;
    case LLM_EV_ERROR:
        s->stream = NULL;
        buf_clear(&s->pending);
        buf_clear(&s->text);
        if (s->ready) s->ready(s->ud, NULL);
        break;
    default: break;
    }
}

void suggester_init(suggester *s, void (*ready)(void *ud, const llm_usage *usage), void *ud) {
    *s = (suggester){.ready = ready, .ud = ud};
}

void suggester_free(suggester *s) {
    suggester_clear(s);
    buf_free(&s->pending);
    buf_free(&s->text);
}

str suggester_text(const suggester *s) {
    return buf_str(&s->text);
}

void suggester_clear(suggester *s) {
    if (s->stream) {
        llm_cancel(s->stream);
        s->stream = NULL;
    }
    buf_clear(&s->pending);
    buf_clear(&s->text);
}

void suggester_request(suggester *s, llm_client *client, const llm_params *params,
                       const llm_message *history, size_t n, str summary) {
    suggester_clear(s);
    if (!client || !params) return;
    buf user = {0};
    suggest_user_prompt(history, n, summary, &user);
    if (!user.len) {
        buf_free(&user);
        return;
    }
    llm_message msgs[2] = {
        {.role = LLM_SYSTEM, .content = SUGGEST_SYSTEM},
        {.role = LLM_USER, .content = user.data},
    };
    s->stream = llm_chat(client, params, msgs, ARRAY_LEN(msgs), on_event, s);
    buf_free(&user);
}
