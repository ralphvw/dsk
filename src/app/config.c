#include "app/config.h"

#include <stdlib.h>

static const char *env(const char *name) {
    const char *v = getenv(name);
    return v && *v ? v : NULL;
}

void config_load(dsk_config *cfg) {
    *cfg = (dsk_config){.model = DS_DEFAULT_MODEL, .thinking = DS_THINK_DEFAULT, .motion = true};
    cfg->api_key = env("DEEPSEEK_API_KEY");
    cfg->base_url = env("DEEPSEEK_BASE_URL");
    if (env("DSK_MODEL")) cfg->model = env("DSK_MODEL");
    if (env("DSK_REDUCE_MOTION")) cfg->motion = false;
}
