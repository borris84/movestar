#include "appauth.h"

#include "json.h"
#include "secret.h"
#include "childproc.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

void mv_wipe(void *p, size_t n) {
    volatile unsigned char *v = p;
    while (n--) *v++ = 0;
}

const char *mv_auth_status_text(mv_auth_status_t s) {
    switch (s) {
    case MV_AUTH_OK: return "Login OK";
    case MV_AUTH_NO_CALLSIGN: return "No call sign set";
    case MV_AUTH_BAD_CALLSIGN: return "Call sign is invalid";
    case MV_AUTH_NO_PASSWORD: return "No password set";
    case MV_AUTH_PASSWORD_TOO_LONG: return "Password over 64 characters";
    case MV_AUTH_NO_CLIENT_ID: return "Cannot save client ID";
    case MV_AUTH_REJECTED: return "Login rejected";
    case MV_AUTH_RATE_LIMITED: return "Rate limited";
    case MV_AUTH_HTTP_ERROR: return "Server error";
    case MV_AUTH_BAD_RESPONSE: return "Unexpected reply";
    case MV_AUTH_TLS_ERROR: return "Certificate check failed";
    case MV_AUTH_NETWORK_ERROR: return "Network error";
    case MV_AUTH_TIMEOUT: return "Timed out";
    case MV_AUTH_NO_CURL: return "Cannot run curl";
    case MV_AUTH_CANCELLED: return "Cancelled";
    case MV_AUTH_PASSWORD_UNREADABLE: return "Enter the password again";
    }
    return "Unknown";
}

int mv_uuid_valid(const char *s) {
    for (int i = 0; i < MV_UUID_LEN; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (s[i] != '-') return 0;
        } else if (!isxdigit((unsigned char)s[i])) {
            return 0;
        }
    }
    return s[MV_UUID_LEN] == '\0' && s[14] == '4' && strchr("89abAB", s[19]) != NULL;
}

/* Read a small file. Returns its length, or -1 if absent, unreadable or larger
 * than cap - 1. */
static long read_small_file(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    size_t len = 0;
    while (len < cap) {
        ssize_t n = read(fd, buf + len, cap - len);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            close(fd);
            return -1;
        }
        if (n == 0) break;
        len += (size_t)n;
    }
    close(fd);
    if (len >= cap) return -1;
    buf[len] = '\0';
    return (long)len;
}

static void trim_newline(char *s) {
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r')) s[--n] = '\0';
}

static int make_uuid(char out[MV_UUID_LEN + 1]) {
    unsigned char b[16];
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return 0;
    ssize_t n = read(fd, b, sizeof(b));
    close(fd);
    if (n != (ssize_t)sizeof(b)) return 0;
    b[6] = (unsigned char)((b[6] & 0x0F) | 0x40);
    b[8] = (unsigned char)((b[8] & 0x3F) | 0x80);
    snprintf(out, MV_UUID_LEN + 1,
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11],
             b[12], b[13], b[14], b[15]);
    return 1;
}

int mv_appauth_client_id(const char *state_dir, char out[MV_UUID_LEN + 1]) {
    char path[512], tmp[520], buf[64];
    if (snprintf(path, sizeof(path), "%s/client_id", state_dir) >= (int)sizeof(path))
        return 0;

    if (read_small_file(path, buf, sizeof(buf)) > 0) {
        trim_newline(buf);
        if (mv_uuid_valid(buf)) {
            memcpy(out, buf, MV_UUID_LEN + 1);
            return 1;
        }
    }

    if (!make_uuid(out)) return 0;
    if (mkdir(state_dir, 0700) != 0 && errno != EEXIST) return 0;
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return 0;
    int ok = write(fd, out, MV_UUID_LEN) == MV_UUID_LEN && fsync(fd) == 0;
    ok = close(fd) == 0 && ok;
    return ok && rename(tmp, path) == 0;
}

static size_t utf8_length(const char *s) {
    size_t n = 0;
    for (; *s; s++)
        if (((unsigned char)*s & 0xC0) != 0x80) n++;
    return n;
}

static int callsign_valid(const char *s) {
    size_t n = strlen(s);
    if (n < 1 || n > 64) return 0;
    for (; *s; s++)
        if (!isalnum((unsigned char)*s) || (unsigned char)*s > 127) return 0;
    return 1;
}

mv_auth_status_t mv_appauth_build_request(const char *callsign, const char *password,
                                          const char *client_id, unsigned request_id,
                                          char *body, size_t body_cap) {
    if (!callsign || !callsign[0]) return MV_AUTH_NO_CALLSIGN;
    if (!callsign_valid(callsign)) return MV_AUTH_BAD_CALLSIGN;
    if (!password || !password[0]) return MV_AUTH_NO_PASSWORD;
    if (utf8_length(password) > 64) return MV_AUTH_PASSWORD_TOO_LONG;
    if (!client_id || !mv_uuid_valid(client_id)) return MV_AUTH_NO_CLIENT_ID;

    char esc[64 * 4 * 6 + 1];
    if (mv_json_escape(password, esc, sizeof(esc)) < 0) return MV_AUTH_PASSWORD_TOO_LONG;
    int n = snprintf(body, body_cap,
                     "{\"username\":\"%s\",\"password\":\"%s\","
                     "\"client-id\":\"%s\",\"request-id\":\"movestar-%u\"}",
                     callsign, esc, client_id, request_id);
    mv_wipe(esc, sizeof(esc));
    return (n > 0 && (size_t)n < body_cap) ? MV_AUTH_OK : MV_AUTH_PASSWORD_TOO_LONG;
}

mv_auth_status_t mv_appauth_parse_response(int http_status, const char *body, size_t len,
                                           char token[MV_TOKEN_HEX_LEN + 1]) {
    token[0] = '\0';
    if (http_status == 429) return MV_AUTH_RATE_LIMITED;
    if (http_status != 200) return MV_AUTH_HTTP_ERROR;

    mv_json_type_t status = mv_json_get(body, len, "status", NULL, 0);
    if (status == MV_JSON_FALSE) return MV_AUTH_REJECTED;
    if (status != MV_JSON_TRUE) return MV_AUTH_BAD_RESPONSE;

    char value[MV_TOKEN_HEX_LEN + 1];
    mv_auth_status_t out = MV_AUTH_BAD_RESPONSE;
    if (mv_json_get(body, len, "auth-token", value, sizeof(value)) == MV_JSON_STRING &&
        strlen(value) == MV_TOKEN_HEX_LEN &&
        strspn(value, "0123456789abcdefABCDEF") == MV_TOKEN_HEX_LEN) {
        memcpy(token, value, sizeof(value));
        out = MV_AUTH_OK;
    }
    mv_wipe(value, sizeof(value));
    return out;
}

static int elapsed_since(const struct timespec *t0) {
    struct timespec t1;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    return (int)((t1.tv_sec - t0->tv_sec) * 1000 + (t1.tv_nsec - t0->tv_nsec) / 1000000);
}

mv_auth_result_t mv_appauth_request(const mv_auth_config_t *cfg,
                                    const char *callsign, const char *password,
                                    const char *client_id, unsigned request_id,
                                    char token[MV_TOKEN_HEX_LEN + 1],
                                    const atomic_bool *cancel) {
    mv_auth_result_t res = {MV_AUTH_BAD_RESPONSE, 0, -1, 0};
    char body[2048], reply[4096];
    token[0] = '\0';

    res.status = mv_appauth_build_request(callsign, password, client_id, request_id,
                                          body, sizeof(body));
    if (res.status != MV_AUTH_OK) return res;

    if (access(cfg->curl_path, X_OK) != 0) {
        mv_wipe(body, sizeof(body));
        res.status = MV_AUTH_NO_CURL;
        return res;
    }

    /* -q must come first: it stops curl reading any .curlrc, which could turn
     * certificate checking off. No -k, and no redirect following, so the
     * password only ever goes to the verified host named in cfg->url. */
    const char *args[] = {
        "curl", "-q", "--silent",
        "--cacert", cfg->ca_path,
        "--proto", "=https",
        "--connect-timeout", "5",
        "--max-time", "15",
        "--header", "Content-Type: application/json",
        "--data-binary", "@-",
        "--write-out", "\n%{http_code}",
        cfg->url, NULL,
    };

    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    mv_spawn_result_t sp = mv_spawn(cfg->curl_path, (char *const *)args,
                                    body, strlen(body), reply, sizeof(reply),
                                    20000, cancel);
    res.elapsed_ms = elapsed_since(&t0);
    res.curl_exit = sp.exit_code;
    mv_wipe(body, sizeof(body));

    char *split = strrchr(reply, '\n');
    if (split) res.http_status = atoi(split + 1);

    if (sp.status == MV_SPAWN_CANCELLED) res.status = MV_AUTH_CANCELLED;
    else if (sp.status == MV_SPAWN_TIMEOUT || sp.exit_code == 28) res.status = MV_AUTH_TIMEOUT;
    else if (sp.status != MV_SPAWN_EXITED) res.status = MV_AUTH_NO_CURL;
    else if (sp.exit_code == 35 || sp.exit_code == 51 || sp.exit_code == 58 ||
             sp.exit_code == 60 || sp.exit_code == 77)
        res.status = MV_AUTH_TLS_ERROR;
    else if (sp.exit_code > 0 || res.http_status == 0) res.status = MV_AUTH_NETWORK_ERROR;
    else if (sp.truncated || !split) res.status = MV_AUTH_BAD_RESPONSE;
    else
        res.status = mv_appauth_parse_response(res.http_status, reply,
                                               (size_t)(split - reply), token);

    mv_wipe(reply, sizeof(reply));
    return res;
}

mv_auth_status_t mv_appauth_load_credentials(const char *module_dir,
                                             char *callsign, size_t callsign_cap,
                                             char *password, size_t password_cap) {
    char path[512], config[8192];
    callsign[0] = '\0';
    password[0] = '\0';

    snprintf(path, sizeof(path), "%s/config.json", module_dir);
    long n = read_small_file(path, config, sizeof(config));
    if (n < 0 ||
        mv_json_get(config, (size_t)n, "callsign", callsign, callsign_cap) != MV_JSON_STRING ||
        !callsign[0])
        return MV_AUTH_NO_CALLSIGN;
    if (!callsign_valid(callsign)) return MV_AUTH_BAD_CALLSIGN;
    for (char *p = callsign; *p; p++) *p = (char)toupper((unsigned char)*p);

    char secret[MV_SECRET_FILE_MAX + 1];
    snprintf(path, sizeof(path), "%s/secrets/password.txt", module_dir);
    n = read_small_file(path, secret, sizeof(secret));
    if (n <= 0) return MV_AUTH_NO_PASSWORD;
    mv_secret_status_t kept = mv_secret_open(secret, (size_t)n, password, password_cap);
    mv_wipe(secret, sizeof(secret));
    switch (kept) {
    case MV_SECRET_OK: return MV_AUTH_OK;
    case MV_SECRET_NONE: return MV_AUTH_NO_PASSWORD;
    case MV_SECRET_TOO_LONG: return MV_AUTH_PASSWORD_TOO_LONG;
    case MV_SECRET_UNREADABLE: break;
    }
    return MV_AUTH_PASSWORD_UNREADABLE;
}
