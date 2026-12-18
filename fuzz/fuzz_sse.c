/* libFuzzer target: arbitrary response bytes through the SSE parser and API decoder. */
#include "llm/deepseek/deepseek.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static void on_event(const llm_event *ev, void *ud) {
    size_t *n = ud;
    *n += ev->text.n;
    if (ev->kind == LLM_EV_DONE && ev->message->content) *n += 1;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (!size) return 0;
    size_t seen = 0;
    ds_decoder d;
    ds_decoder_init(&d, on_event, &seen);
    size_t chunk = (size_t)(data[0] % 13) + 1;
    for (size_t i = 1; i < size; i += chunk)
        ds_decoder_feed(&d, (const char *)data + i, size - i < chunk ? size - i : chunk);
    ds_decoder_finish(&d);
    ds_decoder_free(&d);
    return 0;
}
