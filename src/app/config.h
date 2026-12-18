#ifndef DSK_APP_CONFIG_H
#define DSK_APP_CONFIG_H

#include "api/types.h"

typedef struct {
    const char *api_key;  /* DEEPSEEK_API_KEY */
    const char *base_url; /* DEEPSEEK_BASE_URL, for proxies and tests */
    const char *model;    /* --model, DSK_MODEL */
    const char *effort;   /* --effort */
    ds_thinking thinking; /* --no-think */
    bool motion;          /* ambient animation; off with DSK_REDUCE_MOTION */
} dsk_config;

/* Defaults, then the environment. Flags are applied on top by main(). */
void config_load(dsk_config *cfg);

static inline ds_params config_params(const dsk_config *cfg) {
    return (ds_params){.model = cfg->model, .thinking = cfg->thinking, .effort = cfg->effort};
}

#endif
