#ifndef DSK_APP_RESUME_H
#define DSK_APP_RESUME_H

#include "session/session.h"

/* Which conversation to start with: a new one unless a flag says otherwise. */
typedef struct {
    bool last;      /* -c: the latest in this folder */
    const char *id; /* -r ID */
    bool pick;      /* -r alone: let the user choose (interactive only) */
} resume_options;

/* Open the session `opts` asks for, or a new one. NULL (with `err` saying why) if the asked-for
   session can't be had. `data` is filled when an old one is opened. */
session *resume_open(const char *cwd, const char *model, const resume_options *opts,
                     session_data *data, buf *err);

#endif
