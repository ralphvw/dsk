/* libFuzzer target: arbitrary bytes, fed in arbitrary chunks, must never crash the decoder. */
#include "term/input.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (!size) return 0;
    input_decoder d;
    input_init(&d);
    size_t chunk = (size_t)(data[0] % 7) + 1, i = 1;
    input_event ev;
    while (i < size) {
        size_t n = size - i < chunk ? size - i : chunk;
        input_feed(&d, (const char *)data + i, n);
        i += n;
        while (input_next(&d, &ev, false)) {
            if (ev.kind == INPUT_PASTE && ev.text.n) (void)ev.text.p[ev.text.n - 1];
        }
    }
    while (input_next(&d, &ev, true)) {
    }
    input_free(&d);
    return 0;
}
