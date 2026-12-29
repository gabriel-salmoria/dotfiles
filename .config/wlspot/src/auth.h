#ifndef WLSPOT_AUTH_H
#define WLSPOT_AUTH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct Auth Auth;

Auth *auth_create(void);
void auth_destroy(Auth *a);

bool auth_has_client_id(const Auth *a);
bool auth_has_token(const Auth *a);
const char *auth_client_id(const Auth *a);

/* Thread-safe: returns valid access_token, refreshing via refresh_token if expired. */
bool auth_get_token(Auth *a, char *out, size_t out_sz, char *err, size_t err_sz);

/* Forces an immediate refresh (e.g. after HTTP 401). */
bool auth_force_refresh(Auth *a, char *out, size_t out_sz, char *err, size_t err_sz);

/* Runs standalone OAuth2 PKCE browser login on configured redirect_uri (blocking; call on worker). */
bool auth_pkce_login(Auth *a, char *err, size_t err_sz);

/* Updates client_id in ~/.config/wlspot/config.toml. */
bool auth_set_client_id(Auth *a, const char *client_id);

#endif
