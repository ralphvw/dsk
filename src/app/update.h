#ifndef DSK_APP_UPDATE_H
#define DSK_APP_UPDATE_H

#include "core/buf.h"

#define UPDATE_REPO          "ralphvw/dsk"
#define UPDATE_API_URL       "https://api.github.com/repos/" UPDATE_REPO "/releases/latest"
#define UPDATE_INSTALLER_URL "https://raw.githubusercontent.com/" UPDATE_REPO "/main/install.sh"
#define UPDATE_CHECK_TTL_S   (24 * 60 * 60)

/* Compare dotted versions, with or without a leading v: <0, 0 or >0. */
int update_version_cmp(const char *a, const char *b);
/* True when `latest` names a newer release than `current`. */
bool update_is_newer(const char *latest, const char *current);
/* The tag_name of a GitHub release JSON body, into `out` (empty when false). */
bool update_parse_tag(str json, char *out, size_t size);

/* The latest tag seen and when (unix time) GitHub was last checked. */
bool update_cache_read(char *tag, size_t size, long long *checked_at);
void update_cache_write(const char *tag);

/* Blocking release lookup for `dsk update`. Ends with an empty `tag` when the
   repository has no releases (or is private and no token is set). */
bool update_latest_blocking(char *tag, size_t size, buf *err);

/* `dsk update`: install the latest release into the running binary's prefix. */
int update_run(const char *argv0);

#endif
