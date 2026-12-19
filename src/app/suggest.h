#ifndef DSK_APP_SUGGEST_H
#define DSK_APP_SUGGEST_H

#include "core/buf.h"
#include "llm/llm.h"

/*
 * Suggests the user's next prompt for the empty input bar. A short tail of the
 * conversation goes to the model, which answers with one line. The request is
 * asynchronous; `ready` says when a new suggestion is there.
 */
typedef struct {
    llm_stream *stream;
    buf pending; /* content streaming in */
    buf text;    /* the latest finished suggestion, empty when none */
    void (*ready)(void *ud, const llm_usage *usage);
    void *ud;
} suggester;

void suggester_init(suggester *s, void (*ready)(void *ud, const llm_usage *usage), void *ud);
void suggester_free(suggester *s);
/* The latest finished suggestion, or an empty str. */
str suggester_text(const suggester *s);
/* Drop the suggestion and cancel any request in flight. */
void suggester_clear(suggester *s);
/* Ask for a suggestion from `history` and `summary` (both read only during this call). */
void suggester_request(suggester *s, llm_client *client, const llm_params *params,
                       const llm_message *history, size_t n, str summary);

/* Building blocks, exposed for tests. */
void suggest_user_prompt(const llm_message *history, size_t n, str summary, buf *out);
bool suggest_clean(str raw, buf *out);

#endif
