#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

int bambu_mjpeg(const char *, const char *, const char *, size_t,
                bool (*)(void *), void *, void (*)(void *,uint8_t **,size_t *,size_t));
#include "esp_err.h"

typedef struct {
    int status;
    char *body; /* caller frees; NULL on failure */
    size_t length;
} bambu_https_response_t;

esp_err_t bambu_https_cover(const char *url, bambu_https_response_t *out);

/* Fixed Bambu China API host. No redirects. */
esp_err_t bambu_https_cn(const char *path, const char *json,
                         const char *bearer, bambu_https_response_t *out);

/* A user-configured Bambuddy server: base_url is http(s)://host[:port][/prefix].
 * Sends "X-API-Key", never follows redirects, and returns any HTTP status with its body
 * (so 401/403 details reach the UI). https:// verifies the certificate against the public CA bundle. */
void bambu_http_drop_idle(void);
esp_err_t bambu_http_request(const char *base_url, const char *method, const char *path,
                             const char *api_key, const char *json, size_t body_limit,
                             int timeout_ms, bambu_https_response_t *out);
