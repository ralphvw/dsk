#include "app/usage.h"
#include "test.h"

#include <math.h>
#include <string.h>

static void adds_and_totals(void) {
    usage_totals t = {0};
    llm_usage chat = {.input = 100, .cached = 80, .output = 20, .reasoning = 5};
    llm_usage bg = {.input = 50, .output = 10};
    llm_usage suggest = {.input = 20, .output = 4};
    usage_totals_add(&t, USAGE_CHAT, &chat, 0.0012);
    usage_totals_add(&t, USAGE_BACKGROUND, &bg, -1.0);
    usage_totals_add(&t, USAGE_SUGGESTION, &suggest, 0.0001);

    usage_stats total = usage_totals_total(&t);
    CHECK_EQ(total.requests, 3);
    CHECK_EQ(total.tokens.input, 170);
    CHECK_EQ(total.tokens.cached, 80);
    CHECK_EQ(total.tokens.output, 34);
    CHECK_EQ(total.tokens.reasoning, 5);
    CHECK_EQ(total.unpriced, 1);
    CHECK(fabs(total.cost - 0.0013) < 1e-9);
    CHECK_EQ(t.by_kind[USAGE_CHAT].requests, 1);
    CHECK_EQ(t.by_kind[USAGE_BACKGROUND].tokens.input, 50);
    CHECK(fabs(t.by_kind[USAGE_SUGGESTION].cost - 0.0001) < 1e-9);

    usage_stats single = {0};
    usage_stats_add(&single, &chat, 0.0);
    CHECK_EQ(single.requests, 1);
    CHECK_EQ(single.unpriced, 0);
    CHECK_EQ(single.cost, 0.0);
}

static void formats_balance(void) {
    llm_balance_info infos[] = {
        {"CNY", 110.0, 10.0, 100.0},
        {"USD", 5.5, 0.0, 5.5},
    };
    llm_balance bal = {.available = true, .infos = infos, .ninfos = ARRAY_LEN(infos)};
    buf out = {0};
    usage_balance_section(&bal, S(""), &out);
    CHECK(str_find(buf_str(&out), S("**Account balance**")) != NULL);
    CHECK(str_find(buf_str(&out), S("Available: yes")) != NULL);
    CHECK(str_find(buf_str(&out), S("| CNY | 110.00 | 10.00 | 100.00 |")) != NULL);
    CHECK(str_find(buf_str(&out), S("| USD | 5.50 | 0.00 | 5.50 |")) != NULL);

    usage_balance_section(NULL, S("Set the API key to fetch the account balance."), &out);
    CHECK_STR(buf_str(&out),
              "**Account balance**\n\nSet the API key to fetch the account balance.\n");
    buf_free(&out);
}

static void formats_report(void) {
    usage_totals t = {0};
    llm_usage chat = {.input = 100, .cached = 80, .output = 20, .reasoning = 5};
    llm_usage bg = {.input = 50, .output = 10};
    usage_totals_add(&t, USAGE_CHAT, &chat, 0.0012);
    usage_totals_add(&t, USAGE_BACKGROUND, &bg, -1.0);
    buf out = {0};
    usage_report(&t, "deepseek-flash", 1234, 1000000, &out);
    str text = buf_str(&out);
    CHECK(str_find(text, S("| Chat | 1 | 100 | 80 | 20 | 5 | $0.0012 |")) != NULL);
    CHECK(str_find(text, S("| Background | 1 | 50 | 0 | 10 | 0 | unknown |")) != NULL);
    CHECK(str_find(text, S("Model: `deepseek-flash`")) != NULL);
    CHECK(str_find(text, S("Context: ~1234 / 1000000 tokens (0.1%)")) != NULL);
    CHECK(str_find(text, S("Suggestions")) == NULL); /* zero-usage rows are left out */

    usage_totals none = {0};
    usage_report(&none, "unknown-model", 0, 0, &out);
    CHECK(str_find(buf_str(&out), S("No model requests yet.")) != NULL);
    CHECK(str_find(buf_str(&out), S("Context: ~0 tokens")) != NULL);
    buf_free(&out);
}

int main(void) {
    RUN(adds_and_totals);
    RUN(formats_balance);
    RUN(formats_report);
    return TEST_EXIT();
}
