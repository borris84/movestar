/* ASL002 App Authentication: request a one-time token.
 * https://github.com/AllStarLink/Standards/blob/main/ASL002-App_Authentication.md
 *
 * Blocking; never call from the audio callback. */
#ifndef MV_APPAUTH_H
#define MV_APPAUTH_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>

#define MV_APPAUTH_URL "https://api.allstarlink.org/v1/appauth/request"
#define MV_CURL_PATH "/data/UserData/schwung/bin/curl"
#define MV_UUID_LEN 36
#define MV_TOKEN_HEX_LEN 64

typedef enum {
    MV_AUTH_OK = 0,
    MV_AUTH_NO_CALLSIGN,
    MV_AUTH_BAD_CALLSIGN,
    MV_AUTH_NO_PASSWORD,
    MV_AUTH_PASSWORD_TOO_LONG,
    MV_AUTH_NO_CLIENT_ID,
    MV_AUTH_REJECTED,      /* server answered status:false */
    MV_AUTH_RATE_LIMITED,  /* HTTP 429 */
    MV_AUTH_HTTP_ERROR,    /* any other non-200 */
    MV_AUTH_BAD_RESPONSE,
    MV_AUTH_TLS_ERROR,     /* certificate could not be verified */
    MV_AUTH_NETWORK_ERROR,
    MV_AUTH_TIMEOUT,
    MV_AUTH_NO_CURL,
    MV_AUTH_CANCELLED,
    MV_AUTH_PASSWORD_UNREADABLE /* saved on another device, or damaged */
} mv_auth_status_t;

typedef struct {
    mv_auth_status_t status;
    int http_status;
    int curl_exit;
    int elapsed_ms;
} mv_auth_result_t;

typedef struct {
    const char *curl_path;
    const char *ca_path;
    const char *url;
} mv_auth_config_t;

const char *mv_auth_status_text(mv_auth_status_t status);

int mv_uuid_valid(const char *s);

/* Read <state_dir>/client_id, creating it (UUIDv4) on first use. It is then
 * kept for the life of the installation, as ASL002 requires. */
int mv_appauth_client_id(const char *state_dir, char out[MV_UUID_LEN + 1]);

/* Build the request body. Returns MV_AUTH_OK or the reason it is invalid. */
mv_auth_status_t mv_appauth_build_request(const char *callsign, const char *password,
                                          const char *client_id, unsigned request_id,
                                          char *body, size_t body_cap);

/* Interpret an HTTP status and body. On MV_AUTH_OK, token receives the hex
 * digest; otherwise it is emptied. */
mv_auth_status_t mv_appauth_parse_response(int http_status, const char *body, size_t len,
                                           char token[MV_TOKEN_HEX_LEN + 1]);

/* One request, no retries. The password travels to curl on stdin only and the
 * server certificate is always verified against cfg->ca_path. */
mv_auth_result_t mv_appauth_request(const mv_auth_config_t *cfg,
                                    const char *callsign, const char *password,
                                    const char *client_id, unsigned request_id,
                                    char token[MV_TOKEN_HEX_LEN + 1],
                                    const atomic_bool *cancel);

/* Load the credentials stored for this module: <module_dir>/config.json
 * "callsign" and <module_dir>/secrets/password.txt, sealed or not (secret.h). */
mv_auth_status_t mv_appauth_load_credentials(const char *module_dir,
                                             char *callsign, size_t callsign_cap,
                                             char *password, size_t password_cap);

/* Overwrite memory that held a secret. */
void mv_wipe(void *p, size_t n);

#endif
