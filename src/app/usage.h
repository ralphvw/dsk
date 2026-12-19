#ifndef DSK_APP_USAGE_H
#define DSK_APP_USAGE_H

#include "core/buf.h"
#include "llm/llm.h"

typedef enum {
    USAGE_CHAT,       /* main conversation, including compaction */
    USAGE_BACKGROUND, /* background reviews/tasks */
    USAGE_SUGGESTION, /* input prompt suggestions */
    USAGE_KINDS
} usage_kind;

typedef struct {
    llm_usage tokens;
    double cost; /* USD of priced requests */
    size_t requests;
    size_t unpriced; /* requests whose model has no known price */
} usage_stats;

typedef struct {
    usage_stats by_kind[USAGE_KINDS];
} usage_totals;

void usage_stats_add(usage_stats *s, const llm_usage *u, double cost);
void usage_totals_add(usage_totals *t, usage_kind kind, const llm_usage *u, double cost);
usage_stats usage_totals_total(const usage_totals *t);

/* Render the account balance section, or why it couldn't be fetched. */
void usage_balance_section(const llm_balance *balance, str unavailable, buf *out);

/* Render the `/usage` markdown report for usage since this run started. */
void usage_report(const usage_totals *t, const char *model, long context_tokens,
                  long context_window, buf *out);

#endif
