#include "app/update.h"

#include "yyjson.h"

#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

int update_version_cmp(const char *a, const char *b) {
    a = a ? a : "";
    b = b ? b : "";
    if (*a == 'v' || *a == 'V') a++;
    if (*b == 'v' || *b == 'V') b++;
    for (int i = 0; i < 3; i++) {
        char *ea = NULL, *eb = NULL;
        long x = strtol(a, &ea, 10);
        long y = strtol(b, &eb, 10);
        if (x != y) return x < y ? -1 : 1;
        a = ea;
        b = eb;
        if (*a == '.') a++;
        if (*b == '.') b++;
    }
    return 0;
}

bool update_is_newer(const char *latest, const char *current) {
    return latest && *latest && current && update_version_cmp(latest, current) > 0;
}

bool update_parse_tag(str json, char *out, size_t size) {
    if (out && size) out[0] = '\0';
    if (!out || !size) return false;
    yyjson_doc *doc = yyjson_read(json.p, json.n, 0);
    if (!doc) return false;
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *v = yyjson_is_obj(root) ? yyjson_obj_get(root, "tag_name") : NULL;
    const char *tag = v && yyjson_is_str(v) ? yyjson_get_str(v) : NULL;
    bool ok = tag && *tag;
    if (ok) snprintf(out, size, "%s", tag);
    yyjson_doc_free(doc);
    return ok;
}

/* ---- cache ------------------------------------------------------------------ */

static bool cache_path(buf *out) {
    buf_clear(out);
    const char *xdg = getenv("XDG_CACHE_HOME");
    const char *home = getenv("HOME");
    if (xdg && *xdg)
        buf_printf(out, "%s/dsk/update-check", xdg);
    else if (home && *home)
        buf_printf(out, "%s/.cache/dsk/update-check", home);
    else
        return false;
    return true;
}

static void make_parents(const char *file) {
    const char *slash = strrchr(file, '/');
    if (!slash || slash == file) return;
    buf dir = {0};
    buf_append(&dir, file, (size_t)(slash - file));
    for (size_t i = 1; i < dir.len; i++) {
        if (dir.data[i] != '/') continue;
        dir.data[i] = '\0';
        (void)mkdir(dir.data, 0700);
        dir.data[i] = '/';
    }
    (void)mkdir(dir.data, 0700);
    buf_free(&dir);
}

bool update_cache_read(char *tag, size_t size, long long *checked_at) {
    if (tag && size) tag[0] = '\0';
    if (checked_at) *checked_at = 0;
    buf path = {0};
    bool ok = false;
    if (cache_path(&path)) {
        FILE *f = fopen(path.data, "r");
        if (f) {
            long long when = 0;
            char got[128] = "";
            if (fscanf(f, "%lld %127s", &when, got) == 2) {
                if (strcmp(got, "-") == 0) got[0] = '\0';
                if (tag && size) snprintf(tag, size, "%s", got);
                if (checked_at) *checked_at = when;
                ok = true;
            }
            fclose(f);
        }
    }
    buf_free(&path);
    return ok;
}

void update_cache_write(const char *tag) {
    buf path = {0};
    if (!cache_path(&path)) {
        buf_free(&path);
        return;
    }
    make_parents(path.data);
    int fd = open(path.data, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        FILE *f = fdopen(fd, "w");
        if (f) {
            fprintf(f, "%lld %s\n", (long long)time(NULL), tag && *tag ? tag : "-");
            fclose(f);
        } else {
            close(fd);
        }
    }
    buf_free(&path);
}

/* ---- GitHub ----------------------------------------------------------------- */

static size_t write_body(char *data, size_t size, size_t n, void *ud) {
    buf_append((buf *)ud, data, size * n);
    return size * n;
}

static bool blocking_get(const char *url, long timeout_s, buf *body, long *status, buf *err) {
    static bool ready;
    if (!ready) {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
            buf_puts(err, "couldn't start curl");
            return false;
        }
        ready = true;
    }
    CURL *e = curl_easy_init();
    if (!e) {
        buf_puts(err, "couldn't start curl");
        return false;
    }
    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, "User-Agent: dsk/" DSK_VERSION);
    headers = curl_slist_append(headers, "Accept: application/vnd.github+json");
    char auth[512];
    const char *token = getenv("GITHUB_TOKEN");
    if (!token || !*token) token = getenv("GH_TOKEN");
    if (token && *token && strlen(token) < sizeof(auth) - 32) {
        snprintf(auth, sizeof(auth), "Authorization: Bearer %s", token);
        headers = curl_slist_append(headers, auth);
    }
    curl_easy_setopt(e, CURLOPT_URL, url);
    curl_easy_setopt(e, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(e, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(e, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(e, CURLOPT_TIMEOUT, timeout_s);
    curl_easy_setopt(e, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, write_body);
    curl_easy_setopt(e, CURLOPT_WRITEDATA, body);
    curl_easy_setopt(e, CURLOPT_USERAGENT, "dsk/" DSK_VERSION);
    CURLcode res = curl_easy_perform(e);
    long code = 0;
    curl_easy_getinfo(e, CURLINFO_RESPONSE_CODE, &code);
    if (status) *status = code;
    bool ok = res == CURLE_OK;
    if (!ok) buf_printf(err, "%s", curl_easy_strerror(res));
    curl_slist_free_all(headers);
    curl_easy_cleanup(e);
    return ok;
}

bool update_latest_blocking(char *tag, size_t size, buf *err) {
    if (tag && size) tag[0] = '\0';
    buf_clear(err);
    buf body = {0};
    long status = 0;
    bool ok = false;
    if (!blocking_get(UPDATE_API_URL, 10, &body, &status, err)) {
        buf_free(&body);
        return false;
    }
    if (status == 404) {
        ok = true; /* no releases yet, or a private repository without a token */
    } else if (status != 200) {
        buf_printf(err, "GitHub returned HTTP %ld", status);
    } else if (!update_parse_tag(buf_str(&body), tag, size)) {
        buf_puts(err, "unexpected response from GitHub");
    } else {
        ok = true;
    }
    buf_free(&body);
    return ok;
}

/* ---- dsk update ------------------------------------------------------------- */

static bool executable_prefix(const char *argv0, buf *out, buf *err) {
    char exe[4096];
    bool have = false;
#if defined(__APPLE__)
    uint32_t size = sizeof(exe);
    if (_NSGetExecutablePath(exe, &size) == 0) have = true;
#elif defined(__linux__)
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        have = true;
    }
#endif
    if (!have && argv0 && *argv0) snprintf(exe, sizeof(exe), "%s", argv0);
    char resolved[PATH_MAX];
    if (realpath(exe, resolved)) snprintf(exe, sizeof(exe), "%s", resolved);
    static const char suffix[] = "/bin/dsk";
    size_t len = strlen(exe), slen = sizeof(suffix) - 1;
    if (len < slen || strcmp(exe + len - slen, suffix) != 0) {
        buf_puts(err, "needs an installed copy (PREFIX/bin/dsk); "
                      "in a checkout run ./install.sh instead");
        return false;
    }
    buf_clear(out);
    if (len == slen)
        buf_puts(out, "/");
    else
        buf_append(out, exe, len - slen);
    return true;
}

int update_run(const char *argv0) {
    buf err = {0};
    buf prefix = {0};
    if (!executable_prefix(argv0, &prefix, &err)) {
        fprintf(stderr, "dsk update: %.*s\n", (int)err.len, err.data);
        buf_free(&err);
        buf_free(&prefix);
        return 1;
    }
    char latest[64] = "";
    if (!update_latest_blocking(latest, sizeof(latest), &err)) {
        fprintf(stderr, "dsk update: couldn't check for a newer release: %.*s\n", (int)err.len,
                err.data);
        buf_free(&err);
        buf_free(&prefix);
        return 1;
    }
    if (!latest[0]) {
        fputs("dsk update: no releases found (if the repository is private, set GITHUB_TOKEN)\n",
              stderr);
        buf_free(&err);
        buf_free(&prefix);
        return 1;
    }
    if (!update_is_newer(latest, DSK_VERSION)) {
        printf("dsk %s is up to date (latest release: %s)\n", DSK_VERSION, latest);
        buf_free(&err);
        buf_free(&prefix);
        return 0;
    }
    printf("updating dsk %s to %s in %s/bin\n", DSK_VERSION, latest,
           strcmp(prefix.data, "/") == 0 ? "" : prefix.data);
    fflush(stdout);

    buf script = {0};
    long status = 0;
    if (!blocking_get(UPDATE_INSTALLER_URL, 30, &script, &status, &err) || status != 200) {
        if (!err.len) buf_printf(&err, "HTTP %ld", status);
        fprintf(stderr,
                "dsk update: couldn't download the installer: %.*s "
                "(if the repository is private, set GITHUB_TOKEN)\n",
                (int)err.len, err.data);
        buf_free(&script);
        buf_free(&err);
        buf_free(&prefix);
        return 1;
    }

    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    buf file = {0};
    buf_printf(&file, "%s/dsk-installer.XXXXXX", tmp);
    int fd = mkstemp(file.data);
    if (fd < 0) {
        fprintf(stderr, "dsk update: couldn't create a temporary file: %s\n", strerror(errno));
        buf_free(&file);
        buf_free(&script);
        buf_free(&err);
        buf_free(&prefix);
        return 1;
    }
    bool wrote = true;
    for (size_t off = 0; off < script.len;) {
        ssize_t n = write(fd, script.data + off, script.len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            wrote = false;
            break;
        }
        if (n == 0) {
            wrote = false;
            break;
        }
        off += (size_t)n;
    }
    if (close(fd) != 0) wrote = false;
    if (!wrote) {
        unlink(file.data);
        fputs("dsk update: couldn't write the installer to disk\n", stderr);
        buf_free(&file);
        buf_free(&script);
        buf_free(&err);
        buf_free(&prefix);
        return 1;
    }

    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "dsk update: couldn't start the installer: %s\n", strerror(errno));
        unlink(file.data);
        buf_free(&file);
        buf_free(&script);
        buf_free(&err);
        buf_free(&prefix);
        return 1;
    }
    if (pid == 0) {
        setenv("DSK_REF", latest, 1);
        execlp("sh", "sh", file.data, "--prefix", prefix.data, (char *)NULL);
        _exit(127);
    }
    int st = 0;
    pid_t w;
    do {
        w = waitpid(pid, &st, 0);
    } while (w < 0 && errno == EINTR);
    unlink(file.data);
    int rc = w == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : 1;
    if (rc != 0) fputs("dsk update: the installer failed\n", stderr);
    buf_free(&file);
    buf_free(&script);
    buf_free(&err);
    buf_free(&prefix);
    return rc;
}
