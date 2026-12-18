#ifndef DSK_APP_CONFIG_H
#define DSK_APP_CONFIG_H

#include "llm/llm.h"

typedef struct {
    const char *model;     /* --model, DSK_MODEL */
    const char *effort;    /* --effort */
    llm_thinking thinking; /* --no-think */
    bool motion;           /* ambient animation; off with DSK_REDUCE_MOTION */
} dsk_config;

/* Defaults, then the environment. Flags are applied on top by main(). */
void config_load(dsk_config *cfg);

/* How to reach a provider: its key and base URL, from the environment variables it names.
   The key is NULL when it isn't set. */
llm_config config_provider(const llm_provider *p);

static inline llm_params config_params(const dsk_config *cfg) {
    return (llm_params){.model = cfg->model, .thinking = cfg->thinking, .effort = cfg->effort};
}

#endif
