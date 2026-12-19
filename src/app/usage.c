#include "app/usage.h"

#include <stdio.h>
#include <string.h>

static const char *const KIND_NAMES[USAGE_KINDS] = {"Chat", "Background", "Suggestions"};

void usage_stats_add(usage_stats *s, const llm_usage *u, double cost) {
    if (!u) return;
    s->tokens.input += u->input;
    s->tokens.cached += u->cached;
    s->tokens.output += u->output;
    s->tokens.reasoning += u->reasoning;
    s->requests++;
    if (cost >= 0.0)
        s->cost += cost;
    else
        s->unpriced++;
}

void usage_totals_add(usage_totals *t, usage_kind kind, const llm_usage *u, double cost) {
    if (kind >= USAGE_KINDS) return;
    usage_stats_add(&t->by_kind[kind], u, cost);
}

usage_stats usage_totals_total(const usage_totals *t) {
    usage_stats total = {0};
    for (int i = 0; i < USAGE_KINDS; i++) {
        const usage_stats *s = &t->by_kind[i];
        total.tokens.input += s->tokens.input;
        total.tokens.cached += s->tokens.cached;
        total.tokens.output += s->tokens.output;
        total.tokens.reasoning += s->tokens.reasoning;
        total.cost += s->cost;
        total.requests += s->requests;
        total.unpriced += s->unpriced;
    }
    return total;
}

static void format_cost(const usage_stats *s, char *out, size_t size) {
    if (s->requests && s->unpriced == s->requests)
        snprintf(out, size, "unknown");
    else if (s->unpriced)
        snprintf(out, size, "$%.4f (+%zu unpriced)", s->cost, s->unpriced);
    else
        snprintf(out, size, "$%.4f", s->cost);
}

void usage_balance_section(const llm_balance *balance, str unavailable, buf *out) {
    buf_clear(out);
    buf_puts(out, "**Account balance**\n\n");
    if (!balance) {
        if (unavailable.n)
            buf_append(out, unavailable.p, unavailable.n);
        else
            buf_puts(out, "Unavailable.");
        buf_putc(out, '\n');
        return;
    }
    buf_printf(out, "Available: %s\n\n", balance->available ? "yes" : "no");
    if (!balance->ninfos) {
        buf_puts(out, "No balance information returned.\n");
        return;
    }
    buf_puts(out, "| Currency | Total | Granted | Topped up |\n|---|---:|---:|---:|\n");
    for (size_t i = 0; i < balance->ninfos; i++) {
        const llm_balance_info *bi = &balance->infos[i];
        buf_printf(out, "| %s | %.2f | %.2f | %.2f |\n", bi->currency, bi->total, bi->granted,
                   bi->topped_up);
    }
}

void usage_report(const usage_totals *t, const char *model, long context_tokens,
                  long context_window, buf *out) {
    buf_clear(out);
    usage_stats total = usage_totals_total(t);
    buf_puts(out, "**Usage** · since dsk started\n\n");
    if (!total.requests) {
        buf_puts(out, "No model requests yet.\n");
    } else {
        buf_puts(out, "| | Requests | Input | Cached | Output | Thinking | Cost |\n"
                      "|---|---:|---:|---:|---:|---:|---:|\n");
        for (int i = 0; i < USAGE_KINDS; i++) {
            const usage_stats *s = &t->by_kind[i];
            if (!s->requests) continue;
            char cost[64];
            format_cost(s, cost, sizeof(cost));
            buf_printf(out, "| %s | %zu | %ld | %ld | %ld | %ld | %s |\n", KIND_NAMES[i],
                       s->requests, s->tokens.input, s->tokens.cached, s->tokens.output,
                       s->tokens.reasoning, cost);
        }
        char cost[64];
        format_cost(&total, cost, sizeof(cost));
        buf_printf(out,
                   "| **Total** | **%zu** | **%ld** | **%ld** | **%ld** | **%ld** | **%s** |\n",
                   total.requests, total.tokens.input, total.tokens.cached, total.tokens.output,
                   total.tokens.reasoning, cost);
    }
    buf_printf(out, "\nModel: `%s`", model && *model ? model : "unknown");
    if (context_window > 0)
        buf_printf(out, " · Context: ~%ld / %ld tokens (%.1f%%)", context_tokens, context_window,
                   100.0 * (double)context_tokens / (double)context_window);
    else
        buf_printf(out, " · Context: ~%ld tokens", context_tokens);
    buf_putc(out, '\n');
}
