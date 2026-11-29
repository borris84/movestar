/* Uses a shell script standing in for curl. No network, no real credentials. */
#include "appauth.h"
#include "check.h"
#include "json.h"

#include <sys/stat.h>
#include <unistd.h>

#define TOKEN "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
#define CID "123e4567-e89b-42d3-a456-426614174000"
#define PASSWORD "pa\"ss\\word 1;=$(x)"

static char dir[] = "/tmp/mvtestXXXXXX";

static const char *in_dir(const char *name) {
    static char p[4][256];
    static int i;
    i = (i + 1) % 4;
    snprintf(p[i], sizeof(p[i]), "%s/%s", dir, name);
    return p[i];
}

static void write_file(const char *path, const char *text, int mode) {
    FILE *f = fopen(path, "w");
    CHECK(f);
    fputs(text, f);
    fclose(f);
    CHECK(chmod(path, (mode_t)mode) == 0);
}

static void slurp(const char *path, char *buf, size_t cap) {
    FILE *f = fopen(path, "r");
    CHECK(f);
    size_t n = fread(buf, 1, cap - 1, f);
    buf[n] = '\0';
    fclose(f);
}

static mv_auth_status_t parse(int http, const char *body, char *token) {
    return mv_appauth_parse_response(http, body, strlen(body), token);
}

static mv_auth_result_t fake_request(const char *reply_script, char *token) {
    char script[2048];
    snprintf(script, sizeof(script),
             "#!/bin/sh\nprintf '%%s\\n' \"$@\" > '%s'\ncat > '%s'\n%s\n",
             in_dir("args"), in_dir("stdin"), reply_script);
    write_file(in_dir("curl"), script, 0700);
    mv_auth_config_t cfg = {in_dir("curl"), "/some/cacert.pem",
                            "https://example.invalid/v1/appauth/request"};
    return mv_appauth_request(&cfg, "N0CALL", PASSWORD, CID, 7, token, NULL);
}

int main(void) {
    CHECK(mkdtemp(dir));
    char token[MV_TOKEN_HEX_LEN + 1], buf[4096], value[256];

    /* client id: created once, then stable; corrupt files are replaced */
    char a[MV_UUID_LEN + 1], b[MV_UUID_LEN + 1];
    CHECK(mv_appauth_client_id(in_dir("state"), a));
    CHECK(mv_uuid_valid(a));
    CHECK(mv_appauth_client_id(in_dir("state"), b) && strcmp(a, b) == 0);
    write_file(in_dir("state/client_id"), "garbage", 0600);
    CHECK(mv_appauth_client_id(in_dir("state"), b) && mv_uuid_valid(b));
    CHECK(!mv_uuid_valid("123e4567-e89b-12d3-a456-426614174000")); /* not v4 */
    CHECK(!mv_uuid_valid(CID "0"));

    /* request building */
    CHECK(mv_appauth_build_request("N0CALL", PASSWORD, CID, 1, buf, sizeof(buf)) == MV_AUTH_OK);
    CHECK(mv_json_get(buf, strlen(buf), "password", value, sizeof(value)) == MV_JSON_STRING);
    CHECK(strcmp(value, PASSWORD) == 0);
    CHECK(mv_json_get(buf, strlen(buf), "client-id", value, sizeof(value)) == MV_JSON_STRING);
    CHECK(strcmp(value, CID) == 0);
    CHECK(mv_appauth_build_request("", "x", CID, 1, buf, sizeof(buf)) == MV_AUTH_NO_CALLSIGN);
    CHECK(mv_appauth_build_request("N0\"CALL", "x", CID, 1, buf, sizeof(buf)) ==
          MV_AUTH_BAD_CALLSIGN);
    CHECK(mv_appauth_build_request("N0CALL", "", CID, 1, buf, sizeof(buf)) == MV_AUTH_NO_PASSWORD);
    char long_pw[80];
    memset(long_pw, 'a', 65);
    long_pw[65] = '\0';
    CHECK(mv_appauth_build_request("N0CALL", long_pw, CID, 1, buf, sizeof(buf)) ==
          MV_AUTH_PASSWORD_TOO_LONG);
    long_pw[64] = '\0';
    CHECK(mv_appauth_build_request("N0CALL", long_pw, CID, 1, buf, sizeof(buf)) == MV_AUTH_OK);

    /* response parsing */
    CHECK(parse(200, "{\"status\":true,\"auth-token\":\"" TOKEN "\"}", token) == MV_AUTH_OK);
    CHECK(strcmp(token, TOKEN) == 0);
    CHECK(parse(200, " {\"request-id\":\"x\",\"auth-token\":null,\"status\":false} ", token) ==
          MV_AUTH_REJECTED);
    CHECK(token[0] == '\0');
    CHECK(parse(429, "{\"status\":false,\"auth-token\":null}", token) == MV_AUTH_RATE_LIMITED);
    CHECK(parse(500, "{\"status\":true,\"auth-token\":\"" TOKEN "\"}", token) ==
          MV_AUTH_HTTP_ERROR);
    const char *bad[] = {
        "", "OHYES", "{", "[]", "{\"status\":\"true\"}", "{\"status\":true}",
        "{\"status\":true,\"auth-token\":null}",
        "{\"status\":true,\"auth-token\":\"abc\"}",
        "{\"status\":true,\"auth-token\":\"" TOKEN "0\"}",
        "{\"status\":true,\"auth-token\":\"" TOKEN "\"} trailing",
        "{\"x\":{\"status\":true,\"auth-token\":\"" TOKEN "\"}}",
        ("{\"status\":true,\"auth-token\":\"zz23456789abcdef0123456789abcdef"
         "0123456789abcdef0123456789abcdef\"}"),
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK(parse(200, bad[i], token) == MV_AUTH_BAD_RESPONSE);
        CHECK(token[0] == '\0');
    }
    /* deeply nested input is refused, not recursed into without limit */
    static char deep[100000];
    memset(deep, '[', sizeof(deep) - 1);
    memcpy(deep, "{\"a\":", 5);
    CHECK(parse(200, deep, token) == MV_AUTH_BAD_RESPONSE);

    /* the curl call */
    mv_auth_result_t r = fake_request(
        "printf '{\"status\":true,\"auth-token\":\"" TOKEN "\"}\\n200'", token);
    CHECK(r.status == MV_AUTH_OK && r.http_status == 200 && strcmp(token, TOKEN) == 0);
    slurp(in_dir("args"), buf, sizeof(buf));
    CHECK(strncmp(buf, "-q\n", 3) == 0); /* first: ignore any curlrc */
    CHECK(strstr(buf, "--cacert\n/some/cacert.pem\n"));
    CHECK(strstr(buf, "--proto\n=https\n"));
    CHECK(!strstr(buf, "\n-k\n") && !strstr(buf, "--insecure") && !strstr(buf, "--location"));
    CHECK(!strstr(buf, "pa\"ss") && !strstr(buf, "N0CALL")); /* nothing secret in argv */
    slurp(in_dir("stdin"), buf, sizeof(buf));
    CHECK(mv_json_get(buf, strlen(buf), "password", value, sizeof(value)) == MV_JSON_STRING);
    CHECK(strcmp(value, PASSWORD) == 0);

    r = fake_request("printf '{\"status\":false,\"auth-token\":null}\\n200'", token);
    CHECK(r.status == MV_AUTH_REJECTED && token[0] == '\0');
    r = fake_request("printf '{\"status\":false,\"auth-token\":null}\\n429'", token);
    CHECK(r.status == MV_AUTH_RATE_LIMITED);
    r = fake_request("printf '\\n000'; exit 60", token);
    CHECK(r.status == MV_AUTH_TLS_ERROR);
    r = fake_request("printf '\\n000'; exit 6", token);
    CHECK(r.status == MV_AUTH_NETWORK_ERROR);
    r = fake_request("exit 28", token);
    CHECK(r.status == MV_AUTH_TIMEOUT);
    r = fake_request("printf 'no status line'", token);
    CHECK(r.status != MV_AUTH_OK);

    mv_auth_config_t missing = {"/nonexistent/curl", "x", "https://x"};
    r = mv_appauth_request(&missing, "N0CALL", "pw", CID, 1, token, NULL);
    CHECK(r.status == MV_AUTH_NO_CURL);

    /* credentials as Schwung Manager stores them */
    char call[80], pw[300];
    CHECK(mv_appauth_load_credentials(dir, call, sizeof(call), pw, sizeof(pw)) ==
          MV_AUTH_NO_CALLSIGN);
    write_file(in_dir("config.json"), "{\n  \"callsign\": \"n0call\"\n}\n", 0600);
    CHECK(mv_appauth_load_credentials(dir, call, sizeof(call), pw, sizeof(pw)) ==
          MV_AUTH_NO_PASSWORD);
    CHECK(mkdir(in_dir("secrets"), 0700) == 0);
    write_file(in_dir("secrets/password.txt"), "  spaced pw \n", 0600);
    CHECK(mv_appauth_load_credentials(dir, call, sizeof(call), pw, sizeof(pw)) == MV_AUTH_OK);
    CHECK(strcmp(call, "N0CALL") == 0 && strcmp(pw, "  spaced pw ") == 0);

    char cmd[300];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    CHECK(system(cmd) == 0);
    puts("ok");
    return 0;
}
