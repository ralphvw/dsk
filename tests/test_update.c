#include "app/update.h"
#include "test.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void compares_versions(void) {
    CHECK_EQ(update_version_cmp("v0.2.0", "0.1.0"), 1);
    CHECK_EQ(update_version_cmp("0.1.0", "v0.1.0"), 0);
    CHECK_EQ(update_version_cmp("v0.10.0", "v0.9.9"), 1);
    CHECK_EQ(update_version_cmp("1.0.0", "0.99.99"), 1);
    CHECK_EQ(update_version_cmp("v0.1.0", "v0.1.1"), -1);
    CHECK_EQ(update_version_cmp("0.2", "0.2.0"), 0);
    CHECK_EQ(update_version_cmp("", "0.0.1"), -1);
    CHECK(update_is_newer("v0.2.0", "0.1.0"));
    CHECK(!update_is_newer("v0.1.0", "0.1.0"));
    CHECK(!update_is_newer("v0.1.0", "0.2.0"));
    CHECK(!update_is_newer("", "0.1.0"));
    CHECK(!update_is_newer(NULL, "0.1.0"));
}

static void parses_tags(void) {
    char tag[32];
    CHECK(update_parse_tag(S("{\"tag_name\": \"v0.2.0\", \"name\": \"dsk v0.2.0\"}"), tag,
                           sizeof(tag)));
    CHECK_STR(str_from(tag), "v0.2.0");
    CHECK(update_parse_tag(S("{\"tag_name\":\"v1.2.3\"}"), tag, sizeof(tag)));
    CHECK_STR(str_from(tag), "v1.2.3");
    CHECK(!update_parse_tag(S("{\"message\": \"Not Found\"}"), tag, sizeof(tag)));
    CHECK_STR(str_from(tag), "");
    CHECK(!update_parse_tag(S("not json"), tag, sizeof(tag)));
    CHECK(!update_parse_tag(S("[]"), tag, sizeof(tag)));
    CHECK(!update_parse_tag(S("{\"tag_name\": 5}"), tag, sizeof(tag)));
}

static void caches_the_last_check(void) {
    char tmpl[] = "/tmp/dsk-update-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return;
    setenv("XDG_CACHE_HOME", dir, 1);

    char tag[32] = "";
    long long checked = 0;
    CHECK(!update_cache_read(tag, sizeof(tag), &checked)); /* nothing yet */

    update_cache_write("v0.2.0");
    CHECK(update_cache_read(tag, sizeof(tag), &checked));
    CHECK_STR(str_from(tag), "v0.2.0");
    CHECK(checked > 0);

    char path[PATH_MAX];
    struct stat st;
    snprintf(path, sizeof(path), "%s/dsk/update-check", dir);
    CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);
    snprintf(path, sizeof(path), "%s/dsk", dir);
    CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0700);

    update_cache_write("");
    CHECK(update_cache_read(tag, sizeof(tag), &checked));
    CHECK_STR(str_from(tag), "");
    CHECK(checked > 0);

    unsetenv("XDG_CACHE_HOME");
    snprintf(path, sizeof(path), "%s/dsk/update-check", dir);
    unlink(path);
    snprintf(path, sizeof(path), "%s/dsk", dir);
    rmdir(path);
    rmdir(dir);
}

int main(void) {
    RUN(compares_versions);
    RUN(parses_tags);
    RUN(caches_the_last_check);
    return TEST_EXIT();
}
