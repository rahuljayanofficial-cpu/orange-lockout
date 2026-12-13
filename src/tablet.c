/*
 * tablet.c - the technicians' tablet service: a small HTTP server on the QNX
 * target, running as user 3006, the only user the lock service accepts lock
 * changes from. Technicians use its page from a tablet on the workshop network.
 *
 *   tablet                      serve the page and its API on port 8080
 *   tablet get <path>           client: GET from the local server, print the body
 *   tablet post <path> <form>   client: POST "name=..&pin=..", log the answer
 *
 *   GET  /            the page (web/index.html)
 *   GET  /api/state   contactor state, locks, counts, latest events (JSON)
 *   POST /api/lock    name, pin: place a lock
 *   POST /api/unlock  name, pin: remove a lock
 *
 * PINs are passed to the lock service and never logged.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "hv.h"

#define PORT 8080
#ifndef WEB_PAGE
#define WEB_PAGE "/data/hv/web/index.html"
#endif

static int lockfd = -1;
static char out[24576];
static size_t olen;

/* One request to the lock service; a connection left from a dead one is replaced once. */
static int lockd_call(int dcmd, void *buf, size_t n)
{
    int r = EBADF;
    for (int attempt = 0; attempt < 2; attempt++) {
        if (lockfd < 0 && (lockfd = open(PATH_LOCK, O_RDWR)) < 0)
            return errno;
        r = devctl(lockfd, dcmd, buf, n, NULL);
        if (r == EOK)
            return r;
        close(lockfd);
        lockfd = -1;
    }
    return r;
}

static void put(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out + olen, sizeof(out) - olen, fmt, ap);
    va_end(ap);
    if (n > 0)
        olen = olen + (size_t)n < sizeof(out) ? olen + (size_t)n : sizeof(out) - 1;
}

static void put_str(const char *s)
{
    put("\"");
    for (; *s; s++) {
        if (*s == '"' || *s == '\\')
            put("\\%c", *s);
        else if ((unsigned char)*s >= 0x20)
            put("%c", *s);
    }
    put("\"");
}

static void state_json(void)
{
    static hvl_view_t v;
    char st[160] = "";
    int fd = open(PATH_STATUS, O_RDONLY); /* the driver's own word on the contactors */
    if (fd >= 0) {
        ssize_t n = read(fd, st, sizeof(st) - 1);
        st[n > 0 ? n : 0] = '\0';
        close(fd);
    }
    const char *p = strstr(st, "insulation=");
    int ins = p ? atoi(p + 11) : -1;
    memset(&v, 0, sizeof(v));
    int r = lockd_call(DCMD_HVL_VIEW, &v, sizeof(v));

    olen = 0;
    put("{\"driver\":%s,\"contactors\":\"%s\",\"insulation\":%d,\"min\":%d,\"lockService\":%s",
        st[0] ? "true" : "false", strstr(st, "contactors=CLOSED") ? "CLOSED" : "OPEN", ins,
        INSULATION_MIN, r == EOK ? "true" : "false");
    put(",\"pinTries\":%d,\"pinPause\":%d", PIN_TRIES, PIN_COOLDOWN_S);
    if (r != EOK) {
        put(",\"locks\":[],\"events\":[]}");
        return;
    }
    put(",\"counts\":{\"refusedLocked\":%d,\"refusedInsulation\":%d,\"granted\":%d,"
        "\"wrongPins\":%d,\"cooldownRefusals\":%d}",
        v.refused_locked, v.refused_insulation, v.granted, v.wrong_pins, v.cooldown_refusals);
    put(",\"locks\":[");
    for (int i = 0; i < v.locks && i < MAX_LOCKS; i++) {
        put("%s{\"tech\":", i ? "," : "");
        put_str(v.holder[i]);
        put(",\"since\":%d,\"cooldown\":%d}", v.since[i], v.cooldown_left[i]);
    }
    put("],\"events\":[");
    for (int i = 0; i < v.nevents && i < NEVENTS; i++) {
        hvl_event_t *e = &v.ev[i];
        put("%s{\"t\":%d%03d,\"who\":", i ? "," : "", e->t, e->ms);
        put_str(e->who);
        put(",\"what\":");
        put_str(e->what);
        put(",\"result\":");
        put_str(e->result);
        put(",\"reason\":");
        put_str(e->reason);
        put("}");
    }
    put("]}");
}

/* Value of one field of an x-www-form-urlencoded body. */
static void form_get(const char *body, const char *key, char *dst, size_t n)
{
    size_t klen = strlen(key);
    dst[0] = '\0';
    for (const char *p = body; p && *p;) {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            p += klen + 1;
            size_t j = 0;
            while (*p && *p != '&' && j + 1 < n) {
                if (*p == '+') {
                    dst[j++] = ' ';
                    p++;
                } else if (*p == '%' && p[1] && p[2]) {
                    char h[3] = { p[1], p[2], 0 };
                    dst[j++] = (char)strtol(h, NULL, 16);
                    p += 3;
                } else {
                    dst[j++] = *p++;
                }
            }
            dst[j] = '\0';
            return;
        }
        p = strchr(p, '&');
        if (p)
            p++;
    }
}

static void send_all(int c, const char *b, size_t n)
{
    while (n) {
        ssize_t w = write(c, b, n);
        if (w <= 0)
            return;
        b += w;
        n -= (size_t)w;
    }
}

static void respond(int c, const char *status, const char *type, const char *body, size_t n)
{
    char h[256];
    int k = snprintf(h, sizeof(h),
                     "HTTP/1.0 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                     status, type, n);
    send_all(c, h, (size_t)k);
    send_all(c, body, n);
}

static void handle(int c)
{
    static char req[8192];
    static char page[65536];
    size_t n = 0, clen = 0;
    char *body = NULL;
    while (n < sizeof(req) - 1) {
        ssize_t r = read(c, req + n, sizeof(req) - 1 - n);
        if (r <= 0)
            break;
        n += (size_t)r;
        req[n] = '\0';
        if (!body && (body = strstr(req, "\r\n\r\n")) != NULL) {
            body += 4;
            char *cl = strstr(req, "Content-Length:");
            if (!cl)
                cl = strstr(req, "content-length:");
            if (cl)
                clen = strtoul(cl + 15, NULL, 10);
        }
        if (body && (size_t)(req + n - body) >= clen)
            break;
    }
    req[n] = '\0';
    if (!body) {
        respond(c, "400 Bad Request", "text/plain", "bad request\n", 12);
        return;
    }
    char method[8] = "", path[64] = "";
    sscanf(req, "%7s %63s", method, path);
    path[strcspn(path, "?")] = '\0';   /* the page may carry options, e.g. ?zoom=1.45 */

    if (strcmp(method, "GET") == 0 && (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0)) {
        int fd = open(WEB_PAGE, O_RDONLY);
        ssize_t k = fd >= 0 ? read(fd, page, sizeof(page)) : -1;
        if (fd >= 0)
            close(fd);
        if (k <= 0)
            respond(c, "500 Internal Server Error", "text/plain", "page missing\n", 13);
        else
            respond(c, "200 OK", "text/html; charset=utf-8", page, (size_t)k);
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/state") == 0) {
        state_json();
        respond(c, "200 OK", "application/json", out, olen);
    } else if (strcmp(method, "POST") == 0 &&
               (strcmp(path, "/api/lock") == 0 || strcmp(path, "/api/unlock") == 0)) {
        int lock = strcmp(path, "/api/lock") == 0;
        hvl_msg_t m;
        memset(&m, 0, sizeof(m));
        form_get(body, "name", m.req.tech, sizeof(m.req.tech));
        form_get(body, "pin", m.req.pin, sizeof(m.req.pin));
        char tech[16];
        snprintf(tech, sizeof(tech), "%s", m.req.tech);
        int r = lockd_call(lock ? DCMD_HVL_LOCK : DCMD_HVL_UNLOCK, &m, sizeof(m));
        olen = 0;
        if (r != EOK) {
            put("{\"ok\":false,\"reason\":\"no answer from the lock service, try again\"}");
            LOG("tablet", "EV=http_%s tech=%s result=NO_ANSWER errno=%d", lock ? "lock" : "unlock",
                tech, r);
        } else {
            put("{\"ok\":%s,\"locks\":%d,\"reason\":", m.rep.granted ? "true" : "false", m.rep.locks);
            put_str(m.rep.reason);
            put("}");
            LOG("tablet", "EV=http_%s tech=%s result=%s reason=\"%s\"", lock ? "lock" : "unlock",
                tech, m.rep.granted ? "DONE" : "REFUSED", m.rep.reason);
        }
        respond(c, "200 OK", "application/json", out, olen);
    } else {
        respond(c, "404 Not Found", "text/plain", "not found\n", 10);
    }
}

static int serve(void)
{
    signal(SIGPIPE, SIG_IGN); /* a browser closing early must not kill the service */
    int s = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(PORT);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(s, 8) != 0) {
        LOG("tablet", "EV=fatal listen port=%d errno=%d(%s)", PORT, errno, strerror(errno));
        return 1;
    }
    LOG("tablet", "EV=start pid=%d uid=%d(%s) port=%d", getpid(), (int)getuid(),
        uid_name(getuid()), PORT);
    for (;;) {
        int c = accept(s, NULL, NULL);
        if (c < 0) {
            if (errno != EINTR)
                usleep(100000);
            continue;
        }
        struct timeval tv = { 2, 0 };
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        handle(c);
        close(c);
    }
}

static int client(const char *method, const char *path, const char *form)
{
    char tech[32] = "-";
    if (form)
        form_get(form, "name", tech, sizeof(tech));
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(PORT);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (s < 0 || connect(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        if (form)
            LOG("tablet-client", "EV=%s path=%s tech=%s result=NO_ANSWER errno=%d", method, path,
                tech, errno);
        return 2;
    }
    char req[512];
    int k = form ? snprintf(req, sizeof(req),
                            "POST %s HTTP/1.0\r\nHost: tablet\r\n"
                            "Content-Type: application/x-www-form-urlencoded\r\n"
                            "Content-Length: %zu\r\n\r\n%s",
                            path, strlen(form), form)
                 : snprintf(req, sizeof(req), "GET %s HTTP/1.0\r\nHost: tablet\r\n\r\n", path);
    send_all(s, req, (size_t)k);
    size_t n = 0;
    for (;;) {
        ssize_t r = read(s, out + n, sizeof(out) - 1 - n);
        if (r <= 0)
            break;
        n += (size_t)r;
        if (n >= sizeof(out) - 1)
            break;
    }
    out[n] = '\0';
    close(s);
    char *body = strstr(out, "\r\n\r\n");
    body = body ? body + 4 : out;
    if (!form) {
        fputs(body, stdout);
        return strncmp(out, "HTTP/1.0 200", 12) == 0 ? 0 : 1;
    }
    LOG("tablet-client", "EV=%s path=%s tech=%s answer=%s", method, path, tech, body);
    return strstr(body, "\"ok\":true") ? 0 : 1;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc == 3 && strcmp(argv[1], "get") == 0)
        return client("GET", argv[2], NULL);
    if (argc == 4 && strcmp(argv[1], "post") == 0)
        return client("POST", argv[2], argv[3]);
    if (argc != 1) {
        fprintf(stderr, "usage: tablet | tablet get <path> | tablet post <path> <form>\n");
        return 2;
    }
    if (setgid(GID_HV) != 0 || setuid(UID_TABLET) != 0) {
        LOG("tablet", "EV=fatal setuid errno=%d(%s)", errno, strerror(errno));
        return 1;
    }
    return serve();
}
