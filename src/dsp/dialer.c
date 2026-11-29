#include "dialer.h"

#include "appauth.h"
#include "resolve.h"

#include <stdio.h>
#include <string.h>

int mv_dial_prepare(const char *module_dir, const char *node, const atomic_bool *cancel,
                    mv_dial_info_t *out, char *err, size_t err_cap,
                    void (*log)(const char *msg)) {
    static unsigned request_id = 0;
    char callsign[80], password[300], client_id[MV_UUID_LEN + 1];
    char state_dir[560], ca_path[560], line[200];
    memset(out, 0, sizeof(*out));

    mv_auth_status_t st = mv_appauth_load_credentials(module_dir, callsign, sizeof(callsign),
                                                      password, sizeof(password));
    snprintf(state_dir, sizeof(state_dir), "%s/state", module_dir);
    snprintf(ca_path, sizeof(ca_path), "%s/certs/cacert.pem", module_dir);
    if (st == MV_AUTH_OK && strlen(callsign) >= sizeof(out->callsign)) st = MV_AUTH_BAD_CALLSIGN;
    if (st == MV_AUTH_OK && !mv_appauth_client_id(state_dir, client_id))
        st = MV_AUTH_NO_CLIENT_ID;
    if (st != MV_AUTH_OK) {
        snprintf(err, err_cap, "%s", mv_auth_status_text(st));
        mv_wipe(password, sizeof(password));
        return 0;
    }

    /* look the node up first: no token is spent on a node that cannot be found */
    mv_endpoint_t ep;
    if (!mv_resolve_node(node, &ep, err, err_cap)) {
        mv_wipe(password, sizeof(password));
        return 0;
    }
    snprintf(line, sizeof(line), "node %s is %s port %u", node, ep.address, ep.port);
    log(line);

    mv_auth_config_t cfg = {MV_CURL_PATH, ca_path, MV_APPAUTH_URL};
    mv_auth_result_t r = mv_appauth_request(&cfg, callsign, password, client_id, ++request_id,
                                            out->token, cancel);
    mv_wipe(password, sizeof(password));
    snprintf(line, sizeof(line), "login: %s, HTTP %d, %d ms, curl exit %d",
             mv_auth_status_text(r.status), r.http_status, r.elapsed_ms, r.curl_exit);
    log(line);
    if (r.status != MV_AUTH_OK) {
        snprintf(err, err_cap, "%s", mv_auth_status_text(r.status));
        return 0;
    }
    memcpy(out->address, ep.address, sizeof(out->address));
    out->port = ep.port;
    memcpy(out->callsign, callsign, strlen(callsign) + 1);
    return 1;
}
