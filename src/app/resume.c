#include "app/resume.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

session *resume_open(const char *cwd, const char *model, const resume_options *opts,
                     session_data *data, buf *err) {
    memset(data, 0, sizeof(*data));
    char id[40] = "";
    if (opts->id) {
        snprintf(id, sizeof(id), "%s", opts->id);
    } else if (opts->last) {
        session_info *list;
        size_t n = session_list(cwd, &list);
        if (n) snprintf(id, sizeof(id), "%s", list[0].id);
        free(list);
        if (!n) {
            buf_puts(err, "there's no earlier conversation in this folder to continue");
            return NULL;
        }
    }
    if (!id[0]) return session_new(cwd, model);
    return session_open(cwd, id, data, err);
}
