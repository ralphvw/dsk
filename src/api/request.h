#ifndef DSK_API_REQUEST_H
#define DSK_API_REQUEST_H

#include "api/types.h"

/*
 * Serialize a streaming chat-completion request body. Returns a malloc'd
 * JSON string (free with free()), or NULL if `tools_json` is not valid JSON.
 */
char *ds_build_request(const ds_params *p, const ds_message *msgs, size_t n, size_t *len);

#endif
