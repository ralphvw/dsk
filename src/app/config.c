#include "app/config.h"

#include <stdlib.h>

static const char *env(const char *name) {
    const char *v = name ? getenv(name) : NULL;
    return v && *v ? v : NULL;
}

void config_load(dsk_config *cfg) {
    *cfg = (dsk_config){.model = LLM_DEFAULT_MODEL, .thinking = LLM_THINK_DEFAULT, .motion = true};
    if (env("DSK_MODEL")) cfg->model = env("DSK_MODEL");
    if (env("DSK_REDUCE_MOTION")) cfg->motion = false;
}

llm_config config_provider(const llm_provider *p) {
    return (llm_config){.api_key = env(p->key_env), .base_url = env(p->url_env)};
}
