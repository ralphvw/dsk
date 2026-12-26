#ifndef DSK_APP_CONFIG_H
#define DSK_APP_CONFIG_H

#include "app/keymap.h"
#include "core/buf.h"
#include "llm/llm.h"

typedef struct {
    const char *model;     /* --model, DSK_MODEL */
    const char *effort;    /* --effort */
    llm_thinking thinking; /* --no-think */
    bool motion;           /* ambient animation; off with DSK_REDUCE_MOTION */
    bool tips;             /* status-line tips; off with DSK_NO_TIPS */
    key_binding key_new;   /* key_new in the config file */
    key_binding key_next;  /* key_next */
    key_binding key_prev;  /* key_prev */
    key_binding key_pick;  /* key_pick */
} dsk_config;

/* Defaults, then the environment. Flags are applied on top by main(). */
void config_load(dsk_config *cfg);

/* How to reach a provider: its key and base URL. The key comes from the environment
   variable the provider names, else a key entered during this run, else the config
   file. It is NULL when there is none. The returned `api_key` stays valid until the
   next config_provider() call. */
llm_config config_provider(const llm_provider *p);

/*
 * The config file: a small NAME=value text file at $XDG_CONFIG_HOME/dsk/config, or
 * ~/.config/dsk/config. Because it can hold an API key, dsk only trusts a private
 * file - a regular file owned by the user with no group or other permission bits -
 * never follows a symlink, and writes it with mode 0600 in a 0700 directory.
 */
bool config_file_path(buf *out);
/* The value saved for `name`, into `out` (cleared first). False when there is none or
   the file is missing or refused. */
bool config_file_read(const char *name, buf *out);
/* Save `name=value`, keeping any other lines. Returns false and fills `err` on failure. */
bool config_file_write(const char *name, const char *value, buf *err);

/* Keep a provider's key for the rest of this run (even if saving it failed). */
void config_remember_key(const llm_provider *p, const char *key);
/* Write a provider's key to the config file. Returns false and fills `err` on failure. */
bool config_save_key(const llm_provider *p, const char *key, buf *err);

static inline llm_params config_params(const dsk_config *cfg) {
    return (llm_params){.model = cfg->model, .thinking = cfg->thinking, .effort = cfg->effort};
}

#endif
