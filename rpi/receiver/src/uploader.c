#define _POSIX_C_SOURCE 200809L
#include "upload_storage.h"

#include <curl/curl.h>
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RESPONSE_LIMIT 4096

typedef struct {
    char *data;
    size_t length;
    size_t capacity;
} buffer_t;

typedef struct {
    char url[2048];
    char token[1024];
    char database[2048];
} config_t;

static char *trim(char *s)
{
    while (isspace((unsigned char)*s))
        ++s;
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1]))
        *--end = 0;
    return s;
}

static int config_load(const char *path, config_t *cfg)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "open config %s: %s\n", path, strerror(errno));
        return -1;
    }
    char *line = NULL;
    size_t size = 0;
    int result = -1, line_number = 0;
    while (getline(&line, &size, f) >= 0) {
        ++line_number;
        char *key = trim(line);
        if (!*key || *key == '#') continue;
        char *equals = strchr(key, '=');
        if (!equals) goto invalid;
        *equals++ = 0;
        key = trim(key);
        char *value = trim(equals);
        /* Simple KEY=value format; no shell expansion or inline comments. */
        char *dest = NULL;
        size_t capacity = 0;
        if (!strcmp(key, "BACKEND_URL")) {
            dest = cfg->url;
            capacity = sizeof(cfg->url);
        } else if (!strcmp(key, "COLLECTOR_TOKEN")) {
            dest = cfg->token;
            capacity = sizeof(cfg->token);
        } else if (!strcmp(key, "DATABASE_PATH")) {
            dest = cfg->database;
            capacity = sizeof(cfg->database);
        } else goto invalid;
        if (*dest || !*value || strlen(value) >= capacity || strchr(value, '\r') || strchr(value, '\n')) goto invalid;
        memcpy(dest, value, strlen(value) + 1);
    }
    if (ferror(f)) {
        fprintf(stderr, "read config %s failed\n", path);
        goto done;
    }
    if (!cfg->url[0] || !cfg->token[0] || !cfg->database[0] ||
        (!strncmp(cfg->url, "https://", 8) && !cfg->url[8]) ||
        (!strncmp(cfg->url, "http://", 7) && !cfg->url[7]) ||
        (strncmp(cfg->url, "https://", 8) && strncmp(cfg->url, "http://", 7)) ||
        strpbrk(cfg->url, " \t\r\n?#") || cfg->url[strlen(cfg->url) - 1] == '/' ||
        strpbrk(cfg->token, " \t\r\n")) {
        fprintf(stderr, "config requires BACKEND_URL (http(s)://host:port, no trailing slash), COLLECTOR_TOKEN, DATABASE_PATH\n");
        goto done;
    }
    result = 0;
    goto done;
invalid:
    fprintf(stderr, "%s:%d: invalid or duplicate KEY=value\n", path, line_number);
done:
    free(line);
    fclose(f);
    return result;
}

static int append(buffer_t *b, const char *s)
{
    size_t n = strlen(s);
    if (n > SIZE_MAX - b->length - 1) return -1;
    if (b->length + n + 1 > b->capacity) {
        size_t new_capacity = b->capacity ? b->capacity : 256;
        while (new_capacity < b->length + n + 1) {
            if (new_capacity > SIZE_MAX / 2) {
                new_capacity = b->length + n + 1;
                break;
            }
            new_capacity *= 2;
        }
        char *tmp = realloc(b->data, new_capacity);
        if (!tmp) return -1;
        b->data = tmp;
        b->capacity = new_capacity;
    }
    memcpy(b->data + b->length, s, n + 1);
    b->length += n;
    return 0;
}

static int json_string(buffer_t *b, const char *s)
{
    if (append(b, "\"") < 0) return -1;
    for (; *s; ++s) {
        char esc[7];
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            snprintf(esc, sizeof(esc), "\\%c", c);
        } else if (c < 32) {
            snprintf(esc, sizeof(esc), "\\u%04x", c);
        } else {
            esc[0] = (char)c;
            esc[1] = 0;
        }
        if (append(b, esc) < 0) return -1;
    }
    return append(b, "\"");
}

static size_t receive(
    char *ptr,
    size_t size,
    size_t nmemb,
    void *userdata)
{
    buffer_t *response = userdata;
    if (size && nmemb > RESPONSE_LIMIT / size) return 0;
    size_t length = size * nmemb;
    if (response->length + length > RESPONSE_LIMIT) return 0;
    char chunk[RESPONSE_LIMIT + 1];
    memcpy(chunk, ptr, length);
    chunk[length] = 0;
    return append(response, chunk) == 0 ? length : 0;
}

static int post(
    CURL *curl,
    const config_t *cfg,
    const char *endpoint,
    const char *body,
    buffer_t *response)
{
    char url[sizeof(cfg->url) + 64];
    if (snprintf(url, sizeof(url), "%s%s", cfg->url, endpoint) >= (int)sizeof(url)) return -1;
    response->length = 0;
    if (response->data)
        response->data[0] = 0;
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, response);
    CURLcode rc = curl_easy_perform(curl);
    if (rc != CURLE_OK) {
        fprintf(stderr, "POST %s: %s\n", endpoint, curl_easy_strerror(rc));
        return -1;
    }
    long status = 0;
    if (curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status) != CURLE_OK || status != 200) {
        fprintf(
            stderr,
            "POST %s: HTTP %ld: %s\n",
            endpoint,
            status,
            response->data ? response->data : "(empty response)");
        return -1;
    }
    return 0;
}

/* The backend returns compact JSON with these exact keys; reject missing/extra fields. */
static int device_accepted(const char *response, const char *uuid)
{
    char expected[64];
    snprintf(expected, sizeof(expected), "{\"uuid\":\"%s\"}", uuid);
    return response && strcmp(response, expected) == 0;
}

static int batch_accepted(const char *response, size_t expected)
{
    unsigned int accepted, inserted;
    int consumed = 0;
    if (!response || sscanf(
            response,
            "{\"accepted\":%u,\"inserted\":%u}%n",
            &accepted,
            &inserted,
            &consumed) != 2 || !consumed || response[consumed]) return 0;
    return accepted == expected && inserted <= accepted;
}

static int send_devices(
    CURL *curl,
    const config_t *cfg,
    upload_storage_t *storage,
    const char *collector_id,
    buffer_t *response)
{
    upload_device_t *devices = NULL;
    size_t count = 0;
    if (upload_storage_devices(storage, &devices, &count) < 0) return -1;
    int result = -1;
    for (size_t i = 0; i < count; ++i) {
        const upload_device_t *d = &devices[i];
        buffer_t body = {0};
        char head[256];
        snprintf(
            head,
            sizeof(head),
            "{\"collector_id\":\"%s\",\"uuid\":\"%s\",\"channel_code\":%d,\"rolling_id\":%d,\"label\":",
            collector_id,
            d->uuid,
            d->channel_code,
            d->rolling_id);
        int ok = append(&body, head);
        if (ok == 0)
            ok = d->label ? json_string(&body, d->label) : append(&body, "null");
        if (ok == 0)
            ok = append(&body, "}");
        if (ok == 0)
            ok = post(
                curl,
                cfg,
                "/api/collector/devices",
                body.data,
                response);
        free(body.data);
        if (ok < 0 || !device_accepted(response->data, d->uuid)) {
            fprintf(stderr, "device registration failed for %s\n", d->uuid);
            goto done;
        }
    }
    result = 0;
done:
    upload_storage_free_devices(devices, count);
    return result;
}

static int send_batch(
    CURL *curl,
    const config_t *cfg,
    upload_storage_t *storage,
    const char *collector_id,
    const upload_reading_t *rows,
    size_t count,
    buffer_t *response)
{
    buffer_t body = {0};
    char part[512];
    snprintf(part, sizeof(part), "{\"collector_id\":\"%s\",\"readings\":[", collector_id);
    int rc = append(&body, part);
    for (size_t i = 0; rc == 0 && i < count; ++i) {
        const upload_reading_t *r = &rows[i];
        snprintf(
            part,
            sizeof(part),
            "%s{\"id\":%lld,\"device_uuid\":\"%s\",\"timestamp_ms\":%lld,"
            "\"temperature_tenths\":%d,\"humidity_percent\":%d,\"lowbattery\":%s,"
            "\"raw_flags\":%d,\"payload_hex\":\"%s\"}",
            i ? "," : "",
            (long long)r->id,
            r->device_uuid,
            (long long)r->timestamp_ms,
            r->temperature_tenths,
            r->humidity_percent,
            r->lowbattery ? "true" : "false",
            r->raw_flags,
            r->payload_hex);
        rc = append(&body, part);
    }
    if (rc == 0)
        rc = append(&body, "]}");
    if (rc == 0)
        rc = post(
            curl,
            cfg,
            "/api/collector/readings",
            body.data,
            response);
    free(body.data);
    if (rc < 0 || !batch_accepted(response->data, count)) {
        fprintf(stderr, "batch acknowledgement missing or invalid; local rows remain pending\n");
        return -1;
    }
    if (upload_storage_purge(storage, rows, count) < 0) return -1;
    printf("acknowledged and purged %zu readings\n", count);
    return 0;
}

static void usage(FILE *stream, const char *name)
{
    fprintf(stream,
            "Usage: %s [CONFIG_FILE]\n"
            "Upload pending readings from the receiver's SQLite database.\n"
            "\n"
            "CONFIG_FILE defaults to .conf in the current directory and must contain:\n"
            "  BACKEND_URL      Backend URL (http(s)://host:port, no trailing slash)\n"
            "  COLLECTOR_TOKEN  Bearer token matching the backend\n"
            "  DATABASE_PATH    Path to the existing receiver SQLite database\n"
            "\n"
            "Use plain KEY=value lines without quotes or inline comments.\n"
            "--help shows this message. Failed uploads remain pending for retry.\n",
            name);
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--help")) {
        usage(stdout, argv[0]);
        return 0;
    }
    if (argc > 2) {
        usage(stderr, argv[0]);
        return 1;
    }
    config_t cfg = {0};
    if (config_load(argc == 2 ? argv[1] : ".conf", &cfg) < 0) return 1;
    upload_storage_t storage;
    if (upload_storage_open(&storage, cfg.database) < 0) {
        fprintf(stderr, "database: %s\n", storage.error);
        upload_storage_close(&storage);
        return 1;
    }
    int result = 1;
    char collector_id[37];
    if (upload_storage_collector_id(&storage, collector_id) < 0) goto database_error;
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) goto done;
    CURL *curl = curl_easy_init();
    if (!curl) {
        curl_global_cleanup();
        goto done;
    }
    char auth[sizeof(cfg.token) + 32];
    snprintf(auth, sizeof(auth), "Authorization: Bearer %s", cfg.token);
    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    if (!headers) goto cleanup;
    struct curl_slist *with_auth = curl_slist_append(headers, auth);
    if (!with_auth) goto cleanup;
    headers = with_auth;
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_NOPROXY, "*"); /* Never send the bearer token through a proxy. */
    buffer_t response = {0};
    if (send_devices(curl, &cfg, &storage, collector_id, &response) == 0) {
        upload_reading_t rows[UPLOAD_BATCH_SIZE];
        size_t count;
        while (upload_storage_pending(&storage, rows, &count) == 0) {
            if (!count) {
                result = 0;
                break;
            }
            if (send_batch(
                    curl,
                    &cfg,
                    &storage,
                    collector_id,
                    rows,
                    count,
                    &response) < 0) break;
        }
    }
    free(response.data);
cleanup:
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    curl_global_cleanup();
    if (result == 0) goto done;
database_error:
    if (storage.error[0])
        fprintf(stderr, "database: %s\n", storage.error);
done:
    upload_storage_close(&storage);
    return result;
}
