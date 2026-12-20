/* Minimal HTTPS/1.1 client over POSIX sockets + libSceLibreSsl3.sprx.
 * Supports GET, POST, PATCH, custom headers, Content-Length, and chunked responses.
 */
#ifndef HTTPS_CLIENT_H
#define HTTPS_CLIENT_H

#include <stddef.h>
#include <stdint.h>

/* Connect TCP to host:port with IPv4-first resolution and UDP DNS fallback
 * (1.1.1.1 -> 8.8.8.8) if PS5 DNS sinkholes the host to 0.0.0.0/127.x.
 */
int https_connect_tcp(const char *host, uint16_t port);

typedef struct https_resp {
    int    status;
    char  *body;
    size_t body_len;
} https_resp_t;

/* Perform an HTTPS request.
 * `extra_headers` may be NULL or CRLF-terminated lines (e.g. "Client-Id: abc\r\nAuthorization: Bearer ...\r\n").
 * `content_type` may be NULL when `body` is NULL.
 * On return == 0, caller must free(resp->body). Returns -1 on transport/TLS failure.
 */
int https_request(const char *method,
                  const char *host,
                  const char *path,
                  const char *extra_headers,
                  const char *content_type,
                  const char *body,
                  https_resp_t *resp);

void https_resp_free(https_resp_t *resp);

#endif
