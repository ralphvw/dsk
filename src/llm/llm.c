#include "llm/llm.h"

#include "llm/deepseek/deepseek.h"

#include <stdlib.h>
#include <string.h>

/* Providers, the default first. */
static const llm_provider *const PROVIDERS[] = {&LLM_DEEPSEEK};

static const llm_model MODELS[] = {
    {"deepseek-flash", "deepseek", "fast and inexpensive", 1000000, 384000},
    {"deepseek-v4-pro", "deepseek", "strongest, for harder problems", 1000000, 384000},
};

const llm_model *llm_models(size_t *n) {
    *n = ARRAY_LEN(MODELS);
    return MODELS;
}

const llm_model *llm_model_find(const char *id) {
    for (size_t i = 0; id && i < ARRAY_LEN(MODELS); i++)
        if (!strcmp(MODELS[i].id, id)) return &MODELS[i];
    return NULL;
}

const llm_provider *llm_provider_find(const char *name) {
    for (size_t i = 0; name && i < ARRAY_LEN(PROVIDERS); i++)
        if (!strcmp(PROVIDERS[i]->name, name)) return PROVIDERS[i];
    return NULL;
}

const llm_provider *llm_provider_for(const char *model) {
    const llm_model *m = llm_model_find(model);
    const llm_provider *p = m ? llm_provider_find(m->provider) : NULL;
    return p ? p : PROVIDERS[0];
}

double llm_cost(const char *model, const llm_usage *u, time_t when) {
    return llm_provider_for(model)->cost(model, u, when);
}

void llm_balance_free(llm_balance *b) {
    free(b->infos);
    *b = (llm_balance){0};
}
