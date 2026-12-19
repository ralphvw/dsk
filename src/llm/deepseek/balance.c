#include "llm/deepseek/deepseek.h"

#include "yyjson.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static double balance_num(yyjson_val *v) {
    if (yyjson_is_str(v)) return strtod(yyjson_get_str(v), NULL);
    if (yyjson_is_num(v)) return yyjson_get_num(v);
    return 0.0;
}

bool ds_parse_balance(str body, llm_balance *out, buf *err) {
    memset(out, 0, sizeof(*out));
    buf_clear(err);
    yyjson_doc *doc = yyjson_read(body.p, body.n, 0);
    if (!doc) {
        buf_puts(err, "the balance response wasn't valid JSON");
        return false;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        buf_puts(err, "unexpected response from the balance endpoint");
        return false;
    }
    out->available = yyjson_get_bool(yyjson_obj_get(root, "is_available"));
    yyjson_val *infos = yyjson_obj_get(root, "balance_infos");
    size_t n = yyjson_arr_size(infos);
    if (n) {
        out->infos = xcalloc(n, sizeof(*out->infos));
        size_t i, max;
        yyjson_val *v;
        yyjson_arr_foreach(infos, i, max, v) {
            if (!yyjson_is_obj(v)) continue;
            llm_balance_info *bi = &out->infos[out->ninfos++];
            const char *currency = yyjson_get_str(yyjson_obj_get(v, "currency"));
            snprintf(bi->currency, sizeof(bi->currency), "%s", currency ? currency : "");
            bi->total = balance_num(yyjson_obj_get(v, "total_balance"));
            bi->granted = balance_num(yyjson_obj_get(v, "granted_balance"));
            bi->topped_up = balance_num(yyjson_obj_get(v, "topped_up_balance"));
        }
    }
    yyjson_doc_free(doc);
    return true;
}
