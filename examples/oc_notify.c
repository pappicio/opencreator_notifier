/* oc_notify(): send a notification through OpenCreator Notifier.
 * Same call on the Creator and on the SBC. photo: 1 = attach a camera snapshot. macro: Klipper macro to run, or NULL.
 * Returns 1 if queued, 0 otherwise (notifier missing, old, disabled...). */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static void oc_esc(char *o, size_t sz, const char *s)
{
    size_t n = 0;
    for (; s && *s && n + 7 < sz; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { o[n++] = '\\'; o[n++] = (char)c; }
        else if (c < 0x20) n += (size_t)sprintf(o + n, "\\u%04x", c);
        else o[n++] = (char)c;
    }
    o[n] = '\0';
}

int oc_notify(const char *source, const char *message, int photo, const char *macro)
{
    char s[80], g[80], m[2100], body[2400], req[2700], res[1024];
    struct sockaddr_in a;
    struct timeval tv = {12, 0};
    size_t n = 0, off = 0, len;
    ssize_t r;
    int fd = socket(AF_INET, SOCK_STREAM, 0);

    if (fd < 0) return 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(8888);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    oc_esc(s, sizeof(s), source);
    oc_esc(m, sizeof(m), message);
    oc_esc(g, sizeof(g), macro);
    snprintf(body, sizeof(body), "{\"source\":\"%s\",\"message\":\"%s\",\"photo\":%s,\"macro\":\"%s\"}", s, m,
             photo ? "true" : "false", g);
    len = (size_t)snprintf(req, sizeof(req), "POST /api/plugin-event HTTP/1.0\r\nHost: 127.0.0.1:8888\r\n"
                           "Content-Type: application/json\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0) {
        while (off < len && (r = send(fd, req + off, len - off, MSG_NOSIGNAL)) > 0) off += (size_t)r;
        while (n + 1 < sizeof(res) && (r = recv(fd, res + n, sizeof(res) - 1 - n, 0)) > 0) n += (size_t)r;
    }
    close(fd);
    res[n] = '\0';
    return strstr(res, "\"accepted\": true") || strstr(res, "\"accepted\":true");
}
