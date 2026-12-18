#include "tools/diff.h"

#include <stdint.h>
#include <stdlib.h>

/*
 * Myers' O(ND) diff over lines, after trimming the common head and tail (most
 * edits touch a small middle). The edit distance is capped: past it, the
 * middle is shown as removed then added, which is still a correct diff.
 */
#define MAX_D 1500

typedef enum { OP_EQ, OP_DEL, OP_INS } op_kind;

typedef struct {
    op_kind kind;
    uint32_t a, b; /* line index in a (EQ, DEL) and in b (EQ, INS) */
} op;

typedef struct {
    op *ops;
    size_t n, cap;
} op_list;

static void push(op_list *l, op_kind kind, size_t a, size_t b) {
    ARRAY_GROW(l->ops, l->cap, l->n + 1);
    l->ops[l->n++] = (op){kind, (uint32_t)a, (uint32_t)b};
}

static size_t split_lines(str s, str **out) {
    size_t n = 0, cap = 0;
    str *lines = NULL;
    size_t start = 0;
    for (size_t i = 0; i <= s.n; i++) {
        if (i == s.n && start == s.n) break; /* a final newline ends the last line */
        if (i == s.n || s.p[i] == '\n') {
            ARRAY_GROW(lines, cap, n + 1);
            lines[n++] = str_sub(s, start, i);
            start = i + 1;
        }
    }
    *out = lines;
    return n;
}

/* Myers on a[lo_a, hi_a) × b[lo_b, hi_b); appends ops in order. False if over MAX_D. */
static bool myers(const str *a, size_t lo_a, size_t hi_a, const str *b, size_t lo_b, size_t hi_b,
                  op_list *out) {
    int n = (int)(hi_a - lo_a), m = (int)(hi_b - lo_b);
    int limit = MIN(n + m, MAX_D);
    size_t width = (size_t)(2 * limit + 3);
    int *v = xcalloc(width, sizeof(int));
#define V(k) v[(k) + limit + 1]
    /* trace[d] holds V over k = -d..d after step d */
    int **trace = xcalloc((size_t)limit + 1, sizeof(int *));
    int found = -1;
    for (int d = 0; d <= limit && found < 0; d++) {
        for (int k = -d; k <= d; k += 2) {
            int x = (k == -d || (k != d && V(k - 1) < V(k + 1))) ? V(k + 1) : V(k - 1) + 1;
            int y = x - k;
            while (x < n && y < m && str_eq(a[lo_a + (size_t)x], b[lo_b + (size_t)y])) {
                x++;
                y++;
            }
            V(k) = x;
            if (x >= n && y >= m) found = d;
        }
        trace[d] = xmalloc((size_t)(2 * d + 1) * sizeof(int));
        for (int k = -d; k <= d; k++)
            trace[d][k + d] = V(k);
    }
#undef V
    free(v);
    bool ok = found >= 0;
    if (ok) {
        /* walk back from the end, collecting ops in reverse */
        op_list rev = {0};
        int x = n, y = m;
        for (int d = found; d > 0; d--) {
            const int *prev = trace[d - 1];
#define P(k) prev[(k) + d - 1]
            int k = x - y;
            bool down = k == -d || (k != d && P(k - 1) < P(k + 1));
            int pk = down ? k + 1 : k - 1;
            int px = P(pk), py = px - pk;
#undef P
            while (x > px + (down ? 0 : 1) && y > py + (down ? 1 : 0)) {
                x--;
                y--;
                push(&rev, OP_EQ, lo_a + (size_t)x, lo_b + (size_t)y);
            }
            if (down)
                push(&rev, OP_INS, lo_a + (size_t)px, lo_b + (size_t)py);
            else
                push(&rev, OP_DEL, lo_a + (size_t)px, lo_b + (size_t)py);
            x = px;
            y = py;
        }
        while (x > 0 && y > 0) {
            x--;
            y--;
            push(&rev, OP_EQ, lo_a + (size_t)x, lo_b + (size_t)y);
        }
        for (size_t i = rev.n; i-- > 0;)
            push(out, rev.ops[i].kind, rev.ops[i].a, rev.ops[i].b);
        free(rev.ops);
    }
    for (int d = 0; d <= limit; d++)
        free(trace[d]);
    free(trace);
    return ok;
}

static void emit_line(buf *out, char mark, str line) {
    buf_putc(out, mark);
    buf_append_str(out, line);
    buf_putc(out, '\n');
}

void diff_unified(str sa, str sb, int context, buf *out, int *added, int *removed) {
    str *a, *b;
    size_t na = split_lines(sa, &a), nb = split_lines(sb, &b);
    size_t head = 0;
    while (head < na && head < nb && str_eq(a[head], b[head]))
        head++;
    size_t tail = 0;
    while (tail < na - head && tail < nb - head && str_eq(a[na - 1 - tail], b[nb - 1 - tail]))
        tail++;

    op_list ops = {0};
    for (size_t i = 0; i < head; i++)
        push(&ops, OP_EQ, i, i);
    size_t mark = ops.n;
    if (!myers(a, head, na - tail, b, head, nb - tail, &ops)) {
        ops.n = mark;
        for (size_t i = head; i < na - tail; i++)
            push(&ops, OP_DEL, i, head);
        for (size_t i = head; i < nb - tail; i++)
            push(&ops, OP_INS, na - tail, i);
    }
    for (size_t i = 0; i < tail; i++)
        push(&ops, OP_EQ, na - tail + i, nb - tail + i);

    int plus = 0, minus = 0;
    size_t ctx = (size_t)MAX(context, 0);
    for (size_t i = 0; i < ops.n;) {
        if (ops.ops[i].kind == OP_EQ) {
            i++;
            continue;
        }
        /* a hunk: back up for context, then run until a gap of 2×context equal lines */
        size_t start = i > ctx ? i - ctx : 0, end = i;
        size_t last_change = i;
        for (size_t j = i; j < ops.n; j++) {
            if (ops.ops[j].kind != OP_EQ)
                last_change = j;
            else if (j - last_change > 2 * ctx)
                break;
        }
        end = MIN(last_change + ctx + 1, ops.n);

        size_t old_n = 0, new_n = 0;
        for (size_t j = start; j < end; j++) {
            if (ops.ops[j].kind != OP_INS) old_n++;
            if (ops.ops[j].kind != OP_DEL) new_n++;
        }
        size_t old_start = ops.ops[start].a, new_start = ops.ops[start].b;
        buf_printf(out, "@@ -%zu", old_start + (old_n ? 1 : 0));
        if (old_n != 1) buf_printf(out, ",%zu", old_n);
        buf_printf(out, " +%zu", new_start + (new_n ? 1 : 0));
        if (new_n != 1) buf_printf(out, ",%zu", new_n);
        buf_puts(out, " @@\n");
        for (size_t j = start; j < end; j++) {
            const op *o = &ops.ops[j];
            if (o->kind == OP_EQ) {
                emit_line(out, ' ', a[o->a]);
            } else if (o->kind == OP_DEL) {
                emit_line(out, '-', a[o->a]);
                minus++;
            } else {
                emit_line(out, '+', b[o->b]);
                plus++;
            }
        }
        i = end;
    }
    if (added) *added = plus;
    if (removed) *removed = minus;
    free(ops.ops);
    free(a);
    free(b);
}
