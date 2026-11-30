#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <pthread.h>
#include <signal.h>
#include <sqlite3.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAX_REQUEST 65536
#define MAX_SESSIONS 4096
#define MAX_TOKEN 96
#define MAX_ID 80
#define MAX_REGION 80
#define MAX_NAME 120
#define PBKDF2_ITERATIONS 180000

typedef struct {
    char token[MAX_TOKEN];
    char voter[MAX_ID];
    time_t expires;
} Session;
typedef struct {
    int fd;
} Client;
static sqlite3 *db;
static pthread_mutex_t db_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t session_lock = PTHREAD_MUTEX_INITIALIZER;
static Session sessions[MAX_SESSIONS];
static size_t active_sessions, peak_sessions, active_requests, peak_requests;
static volatile sig_atomic_t stopping;
static int listen_fd = -1;
static char admin_token[256];
static const char *schema =
    "PRAGMA foreign_keys=ON;"
    "CREATE TABLE IF NOT EXISTS polls(id INTEGER PRIMARY KEY AUTOINCREMENT,name TEXT NOT "
    "NULL,opens_at INTEGER NOT NULL,closes_at INTEGER NOT NULL,created_at INTEGER NOT NULL);"
    "CREATE TABLE IF NOT EXISTS voters(id TEXT PRIMARY KEY,age INTEGER NOT NULL CHECK(age BETWEEN "
    "0 AND 120),region TEXT NOT NULL,salt BLOB NOT NULL,password_hash BLOB NOT NULL,created_at "
    "INTEGER NOT NULL);"
    "CREATE TABLE IF NOT EXISTS candidates(id TEXT PRIMARY KEY,poll_id INTEGER NOT NULL REFERENCES "
    "polls(id),name TEXT NOT NULL,region TEXT NOT NULL,created_at INTEGER NOT NULL);"
    "CREATE TABLE IF NOT EXISTS participation(poll_id INTEGER NOT NULL REFERENCES "
    "polls(id),voter_id TEXT NOT NULL REFERENCES voters(id),cast_at INTEGER NOT NULL,PRIMARY "
    "KEY(poll_id,voter_id));"
    "CREATE TABLE IF NOT EXISTS ballots(receipt TEXT PRIMARY KEY,poll_id INTEGER NOT NULL "
    "REFERENCES polls(id),candidate_id TEXT NOT NULL REFERENCES candidates(id),cast_at INTEGER NOT "
    "NULL);"
    "CREATE TABLE IF NOT EXISTS audit(id INTEGER PRIMARY KEY AUTOINCREMENT,at INTEGER NOT "
    "NULL,event TEXT NOT NULL,subject TEXT NOT NULL,detail TEXT NOT NULL);";

static int sql_exec(const char *s) {
    char *err = NULL;
    int rc = sqlite3_exec(db, s, NULL, NULL, &err);
    if (rc != SQLITE_OK) {
        fprintf(stderr, "sqlite: %s\n", err ? err : "error");
        sqlite3_free(err);
    }
    return rc;
}
static void audit_event(const char *event, const char *subject, const char *detail) {
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, "INSERT INTO audit(at,event,subject,detail) VALUES(?,?,?,?)", -1,
                           &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, (sqlite3_int64)time(NULL));
        sqlite3_bind_text(st, 2, event, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, subject ? subject : "-", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 4, detail ? detail : "-", -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) != SQLITE_DONE)
            fprintf(stderr, "audit insert failed: %s\n", sqlite3_errmsg(db));
    } else
        fprintf(stderr, "audit prepare failed: %s\n", sqlite3_errmsg(db));
    sqlite3_finalize(st);
}
static int valid_text(const char *s, size_t max) {
    size_t n = s ? strlen(s) : 0;
    if (!n || n >= max)
        return 0;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)s[i] < 32)
            return 0;
    return 1;
}
static void json_string(char *out, size_t cap, const char *s) {
    size_t j = 0;
    if (!cap)
        return;
    out[j++] = '"';
    for (size_t i = 0; s && s[i] && j + 7 < cap; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') {
            out[j++] = '\\';
            out[j++] = (char)c;
        } else if (c < 32) {
            int n = snprintf(out + j, cap - j, "\\u%04x", c);
            if (n > 0)
                j += (size_t)n;
        } else
            out[j++] = (char)c;
    }
    if (j + 2 <= cap) {
        out[j++] = '"';
        out[j] = '\0';
    } else
        out[cap - 1] = '\0';
}
static int json_field(const char *body, const char *key, char *out, size_t cap) {
    char needle[128];
    snprintf(needle, sizeof needle, "\"%s\"", key);
    const char *p = strstr(body, needle);
    if (!p)
        return 0;
    p = strchr(p + strlen(needle), ':');
    if (!p)
        return 0;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
        p++;
    if (*p != '"')
        return 0;
    p++;
    size_t n = 0;
    while (*p && *p != '"' && n + 1 < cap) {
        if (*p == '\\' && p[1])
            p++;
        out[n++] = *p++;
    }
    if (*p != '"')
        return 0;
    out[n] = '\0';
    return 1;
}
static long json_number(const char *body, const char *key, long fallback) {
    char needle[128];
    snprintf(needle, sizeof needle, "\"%s\"", key);
    const char *p = strstr(body, needle);
    if (!p)
        return fallback;
    p = strchr(p + strlen(needle), ':');
    if (!p)
        return fallback;
    p++;
    while (*p == ' ' || *p == '\t')
        p++;
    char *end = NULL;
    errno = 0;
    long v = strtol(p, &end, 10);
    return errno || end == p ? fallback : v;
}
static int pbkdf(const char *password, const unsigned char *salt, unsigned char out[32]) {
    return PKCS5_PBKDF2_HMAC(password, (int)strlen(password), salt, 16, PBKDF2_ITERATIONS,
                             EVP_sha256(), 32, out) == 1
               ? 0
               : -1;
}
static void hex_encode(const unsigned char *src, size_t n, char *dst) {
    static const char h[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        dst[2 * i] = h[src[i] >> 4];
        dst[2 * i + 1] = h[src[i] & 15];
    }
    dst[2 * n] = '\0';
}
static int region_equal(const char *a, const char *b) {
    while (*a && *b) {
        while (*a == ' ' || *a == '\t')
            a++;
        while (*b == ' ' || *b == '\t')
            b++;
        unsigned char x = (unsigned char)*a++, y = (unsigned char)*b++;
        if (x >= 'A' && x <= 'Z')
            x = (unsigned char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z')
            y = (unsigned char)(y - 'A' + 'a');
        if (x != y)
            return 0;
    }
    while (*a == ' ' || *a == '\t')
        a++;
    while (*b == ' ' || *b == '\t')
        b++;
    return *a == 0 && *b == 0;
}
static void send_response(int fd, int status, const char *type, const char *body) {
    char head[512];
    size_t n = strlen(body);
    int k = snprintf(head, sizeof head,
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: "
                     "no-store\r\nConnection: close\r\nX-Content-Type-Options: nosniff\r\n\r\n",
                     status,
                     status == 200   ? "OK"
                     : status == 201 ? "Created"
                     : status == 400 ? "Bad Request"
                     : status == 401 ? "Unauthorized"
                     : status == 403 ? "Forbidden"
                     : status == 404 ? "Not Found"
                     : status == 409 ? "Conflict"
                     : status == 413 ? "Payload Too Large"
                     : status == 500 ? "Internal Server Error"
                                     : "Service Unavailable",
                     type, n);
    if (k > 0)
        send(fd, head, (size_t)k, MSG_NOSIGNAL);
    size_t off = 0;
    while (off < n) {
        ssize_t w = send(fd, body + off, n - off, MSG_NOSIGNAL);
        if (w <= 0)
            break;
        off += (size_t)w;
    }
}
static void reply_json(int fd, int status, const char *json) {
    send_response(fd, status, "application/json; charset=utf-8", json);
}
static void error_json(int fd, int status, const char *msg) {
    char q[512], out[640];
    json_string(q, sizeof q, msg);
    snprintf(out, sizeof out, "{\"error\":%s}", q);
    reply_json(fd, status, out);
}
static int parse_request(int fd, char *method, size_t mcap, char *path, size_t pcap, char *body,
                         size_t bcap, char *headers, size_t hcap) {
    size_t used = 0, header_end = 0;
    while (used + 1 < bcap) {
        ssize_t n = recv(fd, body + used, bcap - used - 1, 0);
        if (n <= 0)
            return -1;
        used += (size_t)n;
        body[used] = '\0';
        char *sep = strstr(body, "\r\n\r\n");
        if (sep) {
            header_end = (size_t)(sep - body) + 4;
            break;
        }
        if (used > 8192)
            return -1;
    }
    if (!header_end)
        return -1;
    char *line_end = strstr(body, "\r\n");
    if (!line_end)
        return -1;
    *line_end = '\0';
    char target[1024], version[32];
    if (sscanf(body, "%15s %1023s %31s", method, target, version) != 3)
        return -1;
    snprintf(path, pcap, "%s", target);
    snprintf(headers, hcap, "%s", line_end + 2);
    char *he = strstr(headers, "\r\n\r\n");
    if (he)
        *he = '\0';
    else {
        size_t hl = strlen(headers);
        if (hl >= 2)
            headers[hl - 2] = '\0';
    }
    size_t content_length = 0;
    char *cl = strcasestr(headers, "Content-Length:");
    if (cl) {
        content_length = (size_t)strtoul(cl + 15, NULL, 10);
        if (content_length > MAX_REQUEST)
            return -2;
    }
    size_t body_have = used - header_end;
    if (content_length >= bcap)
        return -2;
    while (body_have < content_length) {
        ssize_t n = recv(fd, body + used, bcap - used - 1, 0);
        if (n <= 0)
            return -1;
        used += (size_t)n;
        body_have += (size_t)n;
        body[used] = '\0';
    }
    memmove(body, body + header_end, content_length);
    body[content_length] = '\0';
    return 0;
}
static int header_value(const char *headers, const char *name, char *out, size_t cap) {
    size_t n = strlen(name);
    const char *p = headers;
    while (p && *p) {
        const char *e = strstr(p, "\r\n");
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len > n && strncasecmp(p, name, n) == 0 && p[n] == ':') {
            p += n + 1;
            while (*p == ' ')
                p++;
            size_t v = len - (size_t)(p - (e ? e - len : p));
            (void)v;
            size_t l = e ? (size_t)(e - p) : strlen(p);
            while (l && p[l - 1] == ' ')
                l--;
            if (l >= cap)
                l = cap - 1;
            memcpy(out, p, l);
            out[l] = 0;
            return 1;
        }
        if (!e)
            break;
        p = e + 2;
    }
    return 0;
}
static int get_session(const char *headers, char *voter, size_t cap) {
    char auth[256];
    if (!header_value(headers, "Authorization", auth, sizeof auth) || strncmp(auth, "Bearer ", 7))
        return 0;
    const char *token = auth + 7;
    time_t now = time(NULL);
    int found = 0;
    pthread_mutex_lock(&session_lock);
    for (size_t i = 0; i < MAX_SESSIONS; i++)
        if (sessions[i].token[0]) {
            if (sessions[i].expires <= now) {
                sessions[i].token[0] = 0;
                if (active_sessions)
                    active_sessions--;
            } else if (!strcmp(sessions[i].token, token)) {
                snprintf(voter, cap, "%s", sessions[i].voter);
                sessions[i].expires = now + 28800;
                found = 1;
                break;
            }
        }
    pthread_mutex_unlock(&session_lock);
    return found;
}
static int admin_ok(const char *headers) {
    char value[512];
    return admin_token[0] && header_value(headers, "X-Admin-Token", value, sizeof value) &&
           strlen(value) == strlen(admin_token) &&
           CRYPTO_memcmp(value, admin_token, strlen(admin_token)) == 0;
}
static int session_add(const char *voter, char *token, size_t cap) {
    unsigned char raw[32];
    if (RAND_bytes(raw, sizeof raw) != 1)
        return -1;
    hex_encode(raw, sizeof raw, token);
    token[cap - 1] = '\0';
    pthread_mutex_lock(&session_lock);
    size_t slot = MAX_SESSIONS;
    for (size_t i = 0; i < MAX_SESSIONS; i++)
        if (!sessions[i].token[0]) {
            slot = i;
            break;
        }
    if (slot < MAX_SESSIONS) {
        snprintf(sessions[slot].token, sizeof sessions[slot].token, "%s", token);
        snprintf(sessions[slot].voter, sizeof sessions[slot].voter, "%s", voter);
        sessions[slot].expires = time(NULL) + 28800;
        active_sessions++;
        if (active_sessions > peak_sessions)
            peak_sessions = active_sessions;
    } else
        token[0] = 0;
    pthread_mutex_unlock(&session_lock);
    return token[0] ? 0 : -1;
}
static int sql_int(const char *q, int bind, long value) {
    sqlite3_stmt *st = NULL;
    int out = 0;
    if (sqlite3_prepare_v2(db, q, -1, &st, NULL) == SQLITE_OK) {
        if (bind)
            sqlite3_bind_int64(st, 1, value);
        if (sqlite3_step(st) == SQLITE_ROW)
            out = sqlite3_column_int(st, 0);
    }
    sqlite3_finalize(st);
    return out;
}
static int poll_id_from_path(const char *path) {
    const char *p = strstr(path, "poll_id=");
    return p ? atoi(p + 8) : 1;
}
static void dashboard(int fd, int poll_id) {
    char out[60000];
    size_t off = 0;
    time_t now = time(NULL);
    pthread_mutex_lock(&db_lock);
    sqlite3_stmt *p = NULL;
    if (sqlite3_prepare_v2(db, "SELECT id,name,opens_at,closes_at FROM polls WHERE id=?", -1, &p,
                           NULL) != SQLITE_OK) {
        pthread_mutex_unlock(&db_lock);
        error_json(fd, 503, "Database error");
        return;
    }
    sqlite3_bind_int(p, 1, poll_id);
    if (sqlite3_step(p) != SQLITE_ROW) {
        sqlite3_finalize(p);
        pthread_mutex_unlock(&db_lock);
        error_json(fd, 404, "Poll not found");
        return;
    }
    char poll_name[256];
    snprintf(poll_name, sizeof poll_name, "%s", sqlite3_column_text(p, 1));
    long long opens = sqlite3_column_int64(p, 2), closes = sqlite3_column_int64(p, 3);
    sqlite3_finalize(p);
    int total_polls = sql_int("SELECT COUNT(*) FROM polls", 0, 0),
        active_polls =
            sql_int("SELECT COUNT(*) FROM polls WHERE opens_at<=? AND closes_at>=?", 0, 0);
    sqlite3_stmt *ap = NULL;
    if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM polls WHERE opens_at<=? AND closes_at>=?", -1,
                           &ap, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(ap, 1, now);
        sqlite3_bind_int64(ap, 2, now);
        if (sqlite3_step(ap) == SQLITE_ROW)
            active_polls = sqlite3_column_int(ap, 0);
    }
    sqlite3_finalize(ap);
    int closed = sql_int("SELECT COUNT(*) FROM polls WHERE closes_at<?", 1, now),
        voters = sql_int("SELECT COUNT(*) FROM voters", 0, 0);
    sqlite3_stmt *st = NULL;
    int ballots = 0, eligible = 0;
    if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM ballots WHERE poll_id=?", -1, &st, NULL) ==
        SQLITE_OK) {
        sqlite3_bind_int(st, 1, poll_id);
        if (sqlite3_step(st) == SQLITE_ROW)
            ballots = sqlite3_column_int(st, 0);
    }
    sqlite3_finalize(st);
    if (sqlite3_prepare_v2(db,
                           "SELECT COUNT(*) FROM voters v WHERE EXISTS(SELECT 1 FROM candidates c "
                           "WHERE c.poll_id=? AND lower(trim(c.region))=lower(trim(v.region)))",
                           -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int(st, 1, poll_id);
        if (sqlite3_step(st) == SQLITE_ROW)
            eligible = sqlite3_column_int(st, 0);
    }
    sqlite3_finalize(st);
    int n = snprintf(out, sizeof out, "{\"poll\":{\"id\":%d,\"name\":", poll_id);
    off = (size_t)n;
    char q[512];
    json_string(q, sizeof q, poll_name);
    n = snprintf(out + off, sizeof out - off,
                 "%s,\"opens_at\":%lld,\"closes_at\":%lld},\"total_polls\":%d,\"active_polls\":%d,"
                 "\"closed_polls\":%d,\"total_candidates\":",
                 q, opens, closes, total_polls, active_polls, closed);
    off += (size_t)n;
    int candidate_count = 0;
    sqlite3_stmt *c = NULL;
    if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM candidates WHERE poll_id=?", -1, &c, NULL) ==
        SQLITE_OK) {
        sqlite3_bind_int(c, 1, poll_id);
        if (sqlite3_step(c) == SQLITE_ROW)
            candidate_count = sqlite3_column_int(c, 0);
    }
    sqlite3_finalize(c);
    n = snprintf(
        out + off, sizeof out - off,
        "%d,\"total_registered_voters\":%d,\"total_votes_cast\":%d,\"turnout_percent\":%.2f,",
        candidate_count, voters, ballots, eligible ? 100.0 * ballots / eligible : 0);
    off += (size_t)n;
    pthread_mutex_lock(&session_lock);
    size_t curr = active_sessions, peak = peak_sessions, reqpeak = peak_requests;
    pthread_mutex_unlock(&session_lock);
    n = snprintf(out + off, sizeof out - off,
                 "\"current_concurrent_voters\":%zu,\"peak_concurrent_voters\":%zu,\"peak_"
                 "concurrent_requests\":%zu,\"candidates\":[",
                 curr, peak, reqpeak);
    off += (size_t)n;
    int first = 1;
    sqlite3_stmt *cs = NULL;
    const char *cq = "SELECT c.id,c.name,c.region,COUNT(b.receipt) votes FROM candidates c LEFT "
                     "JOIN ballots b ON b.candidate_id=c.id AND b.poll_id=c.poll_id WHERE "
                     "c.poll_id=? GROUP BY c.id ORDER BY votes DESC,c.id";
    sqlite3_prepare_v2(db, cq, -1, &cs, NULL);
    sqlite3_bind_int(cs, 1, poll_id);
    int rank = 0;
    char winner[256] = "", runner[256] = "";
    long winner_votes = 0, runner_votes = 0;
    while (sqlite3_step(cs) == SQLITE_ROW) {
        const char *id = (const char *)sqlite3_column_text(cs, 0),
                   *name = (const char *)sqlite3_column_text(cs, 1),
                   *region = (const char *)sqlite3_column_text(cs, 2);
        int votes = sqlite3_column_int(cs, 3);
        char qi[256], qn[512], qr[256];
        json_string(qi, sizeof qi, id);
        json_string(qn, sizeof qn, name);
        json_string(qr, sizeof qr, region);
        n = snprintf(out + off, sizeof out - off,
                     "%s{\"id\":%s,\"name\":%s,\"region\":%s,\"votes\":%d}", first ? "" : ",", qi,
                     qn, qr, votes);
        if (n < 0 || (size_t)n >= sizeof out - off)
            break;
        off += (size_t)n;
        first = 0;
        if (rank == 0) {
            snprintf(winner, sizeof winner, "%s", name);
            winner_votes = votes;
        } else if (rank == 1) {
            snprintf(runner, sizeof runner, "%s", name);
            runner_votes = votes;
        }
        rank++;
    }
    sqlite3_finalize(cs);
    n = snprintf(out + off, sizeof out - off, "],\"region_statistics\":[");
    off += (size_t)n;
    first = 1;
    sqlite3_stmt *rs = NULL;
    const char *rq =
        "SELECT r.region,r.registered,r.voted,COALESCE(x.votes,0),COALESCE(x.candidates,0) FROM "
        "(SELECT v.region,COUNT(DISTINCT v.id) registered,COUNT(DISTINCT p.voter_id) voted FROM "
        "voters v LEFT JOIN participation p ON p.voter_id=v.id AND p.poll_id=? GROUP BY v.region) "
        "r LEFT JOIN (SELECT c.region,COUNT(DISTINCT c.id) candidates,COUNT(b.receipt) votes FROM "
        "candidates c LEFT JOIN ballots b ON b.candidate_id=c.id AND b.poll_id=c.poll_id WHERE "
        "c.poll_id=? GROUP BY c.region) x ON lower(trim(x.region))=lower(trim(r.region)) ORDER BY "
        "r.region";
    sqlite3_prepare_v2(db, rq, -1, &rs, NULL);
    sqlite3_bind_int(rs, 1, poll_id);
    sqlite3_bind_int(rs, 2, poll_id);
    while (sqlite3_step(rs) == SQLITE_ROW) {
        const char *region = (const char *)sqlite3_column_text(rs, 0);
        int reg = sqlite3_column_int(rs, 1), voted = sqlite3_column_int(rs, 2),
            rv = sqlite3_column_int(rs, 3), cand = sqlite3_column_int(rs, 4);
        char qr[256];
        json_string(qr, sizeof qr, region);
        n = snprintf(out + off, sizeof out - off,
                     "%s{\"region\":%s,\"registered_voters\":%d,\"voters_voted\":%d,\"turnout_"
                     "percent\":%.2f,\"vote_count\":%d,\"candidate_count\":%d}",
                     first ? "" : ",", qr, reg, voted, reg ? 100.0 * voted / reg : 0, rv, cand);
        if (n < 0 || (size_t)n >= sizeof out - off)
            break;
        off += (size_t)n;
        first = 0;
    }
    sqlite3_finalize(rs);
    int results = now > closes;
    n = snprintf(out + off, sizeof out - off,
                 "],\"results_available\":%s,\"winner\":", results ? "true" : "false");
    off += (size_t)n;
    if (results && winner[0]) {
        char qw[512];
        json_string(qw, sizeof qw, winner);
        n = snprintf(out + off, sizeof out - off, "{\"name\":%s,\"votes\":%ld}", qw, winner_votes);
    } else
        n = snprintf(out + off, sizeof out - off, "null");
    off += (size_t)n;
    n = snprintf(out + off, sizeof out - off, ",\"runner_up\":");
    off += (size_t)n;
    if (results && runner[0]) {
        char qr[512];
        json_string(qr, sizeof qr, runner);
        n = snprintf(out + off, sizeof out - off, "{\"name\":%s,\"votes\":%ld}", qr, runner_votes);
    } else
        n = snprintf(out + off, sizeof out - off, "null");
    off += (size_t)n;
    n = snprintf(out + off, sizeof out - off, "}");
    off += (size_t)n;
    pthread_mutex_unlock(&db_lock);
    reply_json(fd, 200, out);
}
static void serve_api(int fd, const char *method, const char *path, const char *headers,
                      const char *body) {
    char voter[MAX_ID], id[MAX_ID], region[MAX_REGION], name[MAX_NAME], password[256],
        pollname[MAX_NAME], out[2048], token[80];
    int pollid = poll_id_from_path(path);
    if (!strcmp(method, "GET") && !strncmp(path, "/api/dashboard", 14)) {
        dashboard(fd, pollid);
        return;
    }
    if (!strcmp(method, "GET") && !strncmp(path, "/api/candidates", 15)) {
        char result[16000];
        size_t off = 0;
        off += (size_t)snprintf(result + off, sizeof result - off, "{\"candidates\":[");
        int first = 1;
        pthread_mutex_lock(&db_lock);
        sqlite3_stmt *st = NULL;
        sqlite3_prepare_v2(db, "SELECT id,name,region FROM candidates WHERE poll_id=? ORDER BY id",
                           -1, &st, NULL);
        sqlite3_bind_int(st, 1, pollid);
        while (sqlite3_step(st) == SQLITE_ROW) {
            char a[256], b[512], c[256];
            json_string(a, sizeof a, (const char *)sqlite3_column_text(st, 0));
            json_string(b, sizeof b, (const char *)sqlite3_column_text(st, 1));
            json_string(c, sizeof c, (const char *)sqlite3_column_text(st, 2));
            off += (size_t)snprintf(result + off, sizeof result - off,
                                    "%s{\"id\":%s,\"name\":%s,\"region\":%s}", first ? "" : ",", a,
                                    b, c);
            first = 0;
        }
        sqlite3_finalize(st);
        pthread_mutex_unlock(&db_lock);
        snprintf(result + off, sizeof result - off, "]}");
        reply_json(fd, 200, result);
        return;
    }
    if (strcmp(method, "POST")) {
        error_json(fd, 400, "POST required");
        return;
    }
    if (!strcmp(path, "/api/register")) {
        if (!json_field(body, "voter_id", id, sizeof id) ||
            !json_field(body, "region", region, sizeof region) ||
            !json_field(body, "password", password, sizeof password)) {
            error_json(fd, 400, "Required fields: voter_id, region, password, age");
            return;
        }
        long age = json_number(body, "age", -1);
        if (!valid_text(id, sizeof id) || !valid_text(region, sizeof region) ||
            strlen(password) < 8 || age < 0 || age > 120) {
            error_json(fd, 400,
                       "Use a synthetic demo voter ID, region, age 0-120, and password at least 8 "
                       "characters");
            return;
        }
        if (strlen(id) == 12) {
            int numeric = 1;
            for (size_t i = 0; i < 12; i++)
                if (id[i] < '0' || id[i] > '9')
                    numeric = 0;
            if (numeric) {
                error_json(
                    fd, 400,
                    "Do not enter Aadhaar or real identity numbers; use DEMO-ID-0001 style IDs");
                return;
            }
        }
        unsigned char salt[16], hash[32];
        if (RAND_bytes(salt, sizeof salt) != 1 || pbkdf(password, salt, hash)) {
            error_json(fd, 500, "Credential setup failed");
            return;
        }
        pthread_mutex_lock(&db_lock);
        sqlite3_stmt *st = NULL;
        sqlite3_prepare_v2(
            db,
            "INSERT INTO voters(id,age,region,salt,password_hash,created_at) VALUES(?,?,?,?,?,?)",
            -1, &st, NULL);
        sqlite3_bind_text(st, 1, id, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 2, age);
        sqlite3_bind_text(st, 3, region, -1, SQLITE_TRANSIENT);
        sqlite3_bind_blob(st, 4, salt, 16, SQLITE_TRANSIENT);
        sqlite3_bind_blob(st, 5, hash, 32, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 6, time(NULL));
        int rc = sqlite3_step(st);
        sqlite3_finalize(st);
        if (rc == SQLITE_DONE)
            audit_event("registration", id, "synthetic identity; self asserted");
        pthread_mutex_unlock(&db_lock);
        if (rc != SQLITE_DONE) {
            error_json(fd, 409, "Voter ID already registered or database error");
            return;
        }
        snprintf(out, sizeof out,
                 "{\"registered\":true,\"eligible_by_age\":%s,\"identity_verified\":false}",
                 age >= 18 ? "true" : "false");
        reply_json(fd, 201, out);
        return;
    }
    if (!strcmp(path, "/api/login")) {
        if (!json_field(body, "voter_id", id, sizeof id) ||
            !json_field(body, "password", password, sizeof password)) {
            error_json(fd, 400, "voter_id and password required");
            return;
        }
        pthread_mutex_lock(&db_lock);
        sqlite3_stmt *st = NULL;
        sqlite3_prepare_v2(db, "SELECT age,salt,password_hash FROM voters WHERE id=?", -1, &st,
                           NULL);
        sqlite3_bind_text(st, 1, id, -1, SQLITE_TRANSIENT);
        int rc = sqlite3_step(st), age = -1, ok = 0;
        if (rc == SQLITE_ROW) {
            age = sqlite3_column_int(st, 0);
            const unsigned char *salt = sqlite3_column_blob(st, 1),
                                *expected = sqlite3_column_blob(st, 2);
            int saltlen = sqlite3_column_bytes(st, 1), hashlen = sqlite3_column_bytes(st, 2);
            unsigned char got[32];
            if (saltlen == 16 && hashlen == 32 && !pbkdf(password, salt, got) &&
                CRYPTO_memcmp(got, expected, 32) == 0)
                ok = 1;
        }
        sqlite3_finalize(st);
        if (!ok || age < 18) {
            audit_event("login_failed", id, "invalid credential or underage");
            pthread_mutex_unlock(&db_lock);
            error_json(fd, 401, "Invalid credentials or voter is under 18");
            return;
        }
        audit_event("login_success", id, "-");
        pthread_mutex_unlock(&db_lock);
        if (session_add(id, token, sizeof token)) {
            error_json(fd, 503, "Session capacity reached");
            return;
        }
        char qt[256];
        json_string(qt, sizeof qt, token);
        snprintf(out, sizeof out, "{\"token\":%s,\"voter_id\":\"%s\"}", qt, id);
        reply_json(fd, 200, out);
        return;
    }
    if (!strcmp(path, "/api/admin/polls")) {
        if (!admin_ok(headers)) {
            error_json(fd, 403, "Admin token required");
            return;
        }
        if (!json_field(body, "name", pollname, sizeof pollname)) {
            error_json(fd, 400, "Poll name required");
            return;
        }
        long opens = json_number(body, "opens_at", 0), closes = json_number(body, "closes_at", 0);
        if (closes <= opens) {
            error_json(fd, 400, "Close must be after open");
            return;
        }
        pthread_mutex_lock(&db_lock);
        sqlite3_stmt *st = NULL;
        sqlite3_prepare_v2(db,
                           "INSERT INTO polls(name,opens_at,closes_at,created_at) VALUES(?,?,?,?)",
                           -1, &st, NULL);
        sqlite3_bind_text(st, 1, pollname, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 2, opens);
        sqlite3_bind_int64(st, 3, closes);
        sqlite3_bind_int64(st, 4, time(NULL));
        int rc = sqlite3_step(st);
        int new_id = (int)sqlite3_last_insert_rowid(db);
        sqlite3_finalize(st);
        if (rc == SQLITE_DONE)
            audit_event("poll_created", "admin", pollname);
        pthread_mutex_unlock(&db_lock);
        if (rc != SQLITE_DONE) {
            error_json(fd, 500, "Could not create poll");
            return;
        }
        snprintf(out, sizeof out, "{\"poll_id\":%d}", new_id);
        reply_json(fd, 201, out);
        return;
    }
    if (!strcmp(path, "/api/admin/candidates")) {
        if (!admin_ok(headers)) {
            error_json(fd, 403, "Admin token required");
            return;
        }
        if (!json_field(body, "id", id, sizeof id) ||
            !json_field(body, "name", name, sizeof name) ||
            !json_field(body, "region", region, sizeof region)) {
            error_json(fd, 400, "id, name, region required");
            return;
        }
        pollid = (int)json_number(body, "poll_id", 1);
        pthread_mutex_lock(&db_lock);
        sqlite3_stmt *st = NULL;
        sqlite3_prepare_v2(
            db, "INSERT INTO candidates(id,poll_id,name,region,created_at) VALUES(?,?,?,?,?)", -1,
            &st, NULL);
        sqlite3_bind_text(st, 1, id, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 2, pollid);
        sqlite3_bind_text(st, 3, name, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 4, region, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 5, time(NULL));
        int rc = sqlite3_step(st);
        sqlite3_finalize(st);
        if (rc == SQLITE_DONE)
            audit_event("candidate_created", "admin", id);
        pthread_mutex_unlock(&db_lock);
        if (rc != SQLITE_DONE) {
            error_json(fd, 409, "Duplicate candidate ID or unknown poll");
            return;
        }
        reply_json(fd, 201, "{\"created\":true}");
        return;
    }
    if (!strcmp(path, "/api/vote")) {
        if (!get_session(headers, voter, sizeof voter)) {
            error_json(fd, 401, "Login required");
            return;
        }
        if (!json_field(body, "candidate_id", id, sizeof id)) {
            error_json(fd, 400, "candidate_id required");
            return;
        }
        pollid = (int)json_number(body, "poll_id", 1);
        pthread_mutex_lock(&db_lock);
        sql_exec("BEGIN IMMEDIATE");
        sqlite3_stmt *st = NULL;
        long long opens = 0, closes = 0;
        sqlite3_prepare_v2(db, "SELECT opens_at,closes_at FROM polls WHERE id=?", -1, &st, NULL);
        sqlite3_bind_int(st, 1, pollid);
        int rc = sqlite3_step(st);
        if (rc == SQLITE_ROW) {
            opens = sqlite3_column_int64(st, 0);
            closes = sqlite3_column_int64(st, 1);
        }
        sqlite3_finalize(st);
        if (rc != SQLITE_ROW) {
            sql_exec("ROLLBACK");
            pthread_mutex_unlock(&db_lock);
            error_json(fd, 404, "Poll not found");
            return;
        }
        if (time(NULL) < opens || time(NULL) > closes) {
            sql_exec("ROLLBACK");
            audit_event("vote_rejected", voter, "poll window closed");
            pthread_mutex_unlock(&db_lock);
            error_json(fd, 409, "Poll is not open");
            return;
        }
        char voter_region[MAX_REGION] = "";
        int age = 0;
        sqlite3_prepare_v2(db, "SELECT age,region FROM voters WHERE id=?", -1, &st, NULL);
        sqlite3_bind_text(st, 1, voter, -1, SQLITE_TRANSIENT);
        rc = sqlite3_step(st);
        if (rc == SQLITE_ROW) {
            age = sqlite3_column_int(st, 0);
            snprintf(voter_region, sizeof voter_region, "%s", sqlite3_column_text(st, 1));
        }
        sqlite3_finalize(st);
        if (rc != SQLITE_ROW || age < 18) {
            sql_exec("ROLLBACK");
            pthread_mutex_unlock(&db_lock);
            error_json(fd, 403, "Voter is not eligible");
            return;
        }
        char cand_region[MAX_REGION] = "";
        sqlite3_prepare_v2(db, "SELECT region FROM candidates WHERE id=? AND poll_id=?", -1, &st,
                           NULL);
        sqlite3_bind_text(st, 1, id, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 2, pollid);
        rc = sqlite3_step(st);
        if (rc == SQLITE_ROW)
            snprintf(cand_region, sizeof cand_region, "%s", sqlite3_column_text(st, 0));
        sqlite3_finalize(st);
        if (rc != SQLITE_ROW) {
            sql_exec("ROLLBACK");
            pthread_mutex_unlock(&db_lock);
            error_json(fd, 404, "Unknown candidate for this poll");
            return;
        }
        if (!region_equal(voter_region, cand_region)) {
            sql_exec("ROLLBACK");
            audit_event("vote_rejected", voter, "region mismatch");
            pthread_mutex_unlock(&db_lock);
            error_json(fd, 403, "Candidate is outside your assigned region");
            return;
        }
        unsigned char raw[18];
        char receipt[40];
        if (RAND_bytes(raw, sizeof raw) != 1) {
            sql_exec("ROLLBACK");
            pthread_mutex_unlock(&db_lock);
            error_json(fd, 500, "Secure receipt generation failed");
            return;
        }
        hex_encode(raw, sizeof raw, receipt);
        sqlite3_prepare_v2(db, "INSERT INTO participation(poll_id,voter_id,cast_at) VALUES(?,?,?)",
                           -1, &st, NULL);
        sqlite3_bind_int(st, 1, pollid);
        sqlite3_bind_text(st, 2, voter, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 3, time(NULL));
        rc = sqlite3_step(st);
        sqlite3_finalize(st);
        if (rc != SQLITE_DONE) {
            sql_exec("ROLLBACK");
            audit_event("vote_rejected", voter, "duplicate ballot");
            pthread_mutex_unlock(&db_lock);
            error_json(fd, 409, "Only one vote per poll is allowed");
            return;
        }
        sqlite3_prepare_v2(
            db, "INSERT INTO ballots(receipt,poll_id,candidate_id,cast_at) VALUES(?,?,?,?)", -1,
            &st, NULL);
        sqlite3_bind_text(st, 1, receipt, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 2, pollid);
        sqlite3_bind_text(st, 3, id, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 4, time(NULL));
        rc = sqlite3_step(st);
        sqlite3_finalize(st);
        if (rc != SQLITE_DONE) {
            sql_exec("ROLLBACK");
            pthread_mutex_unlock(&db_lock);
            error_json(fd, 500, "Ballot storage failed");
            return;
        }
        audit_event("vote_cast", voter, "ballot accepted; choice not recorded in audit");
        if (sql_exec("COMMIT") != SQLITE_OK) {
            sql_exec("ROLLBACK");
            pthread_mutex_unlock(&db_lock);
            error_json(fd, 500, "Vote transaction could not be committed");
            return;
        }
        pthread_mutex_unlock(&db_lock);
        snprintf(out, sizeof out, "{\"accepted\":true,\"receipt\":\"%s\"}", receipt);
        reply_json(fd, 201, out);
        return;
    }
    if (!strcmp(path, "/api/logout")) {
        char auth[256];
        if (header_value(headers, "Authorization", auth, sizeof auth) &&
            !strncmp(auth, "Bearer ", 7)) {
            pthread_mutex_lock(&session_lock);
            for (size_t i = 0; i < MAX_SESSIONS; i++)
                if (!strcmp(sessions[i].token, auth + 7)) {
                    sessions[i].token[0] = 0;
                    if (active_sessions)
                        active_sessions--;
                    break;
                }
            pthread_mutex_unlock(&session_lock);
        }
        reply_json(fd, 200, "{\"logged_out\":true}");
        return;
    }
    error_json(fd, 404, "Unknown API endpoint");
}
static void handle_client(int fd) {
    char method[16], path[1024], body[MAX_REQUEST + 1], headers[8192];
    int rc = parse_request(fd, method, sizeof method, path, sizeof path, body, sizeof body, headers,
                           sizeof headers);
    if (rc == -2) {
        error_json(fd, 413, "Request too large");
        return;
    }
    if (rc < 0) {
        error_json(fd, 400, "Malformed HTTP request");
        return;
    }
    if (!strcmp(method, "GET") && (!strcmp(path, "/") || !strncmp(path, "/?", 2))) {
        FILE *f = fopen("web/index.html", "rb");
        if (!f) {
            error_json(fd, 500, "web/index.html missing; run server from repository root");
            return;
        }
        char html[30000];
        size_t n = fread(html, 1, sizeof html - 1, f);
        fclose(f);
        html[n] = 0;
        send_response(fd, 200, "text/html; charset=utf-8", html);
        return;
    }
    if (!strncmp(path, "/api/", 5)) {
        serve_api(fd, method, path, headers, body);
        return;
    }
    error_json(fd, 404, "Not found");
}
static void *client_thread(void *arg) {
    Client *c = arg;
    int fd = c->fd;
    free(c);
    pthread_mutex_lock(&session_lock);
    active_requests++;
    if (active_requests > peak_requests)
        peak_requests = active_requests;
    pthread_mutex_unlock(&session_lock);
    handle_client(fd);
    close(fd);
    pthread_mutex_lock(&session_lock);
    if (active_requests)
        active_requests--;
    pthread_mutex_unlock(&session_lock);
    return NULL;
}
static void stop_server(int sig) {
    (void)sig;
    stopping = 1;
    if (listen_fd >= 0)
        close(listen_fd);
}
static int init_database(const char *path) {
    if (sqlite3_open(path, &db) != SQLITE_OK) {
        fprintf(stderr, "sqlite open: %s\n", sqlite3_errmsg(db));
        return -1;
    }
    sqlite3_busy_timeout(db, 10000);
    if (sql_exec("PRAGMA journal_mode=WAL;") || sql_exec("PRAGMA synchronous=FULL;") ||
        sql_exec(schema))
        return -1;
    sqlite3_stmt *st = NULL;
    sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM polls", -1, &st, NULL);
    int count = sqlite3_step(st) == SQLITE_ROW ? sqlite3_column_int(st, 0) : 0;
    sqlite3_finalize(st);
    if (!count) {
        long now = time(NULL);
        sqlite3_prepare_v2(db,
                           "INSERT INTO polls(name,opens_at,closes_at,created_at) VALUES('Demo "
                           "General Poll',?,?,?)",
                           -1, &st, NULL);
        sqlite3_bind_int64(st, 1, now - 60);
        sqlite3_bind_int64(st, 2, now + 86400);
        sqlite3_bind_int64(st, 3, now);
        sqlite3_step(st);
        sqlite3_finalize(st);
        const char *seed[][3] = {{"C001", "Aarav Sharma", "North"}, {"C002", "Meera Nair", "North"},
                                 {"C003", "Rohan Gupta", "South"},  {"C004", "Isha Verma", "South"},
                                 {"C005", "Karan Singh", "East"},   {"C006", "Ananya Das", "West"}};
        for (size_t i = 0; i < 6; i++) {
            sqlite3_prepare_v2(
                db, "INSERT INTO candidates(id,poll_id,name,region,created_at) VALUES(?,1,?,?,?)",
                -1, &st, NULL);
            sqlite3_bind_text(st, 1, seed[i][0], -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 2, seed[i][1], -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 3, seed[i][2], -1, SQLITE_STATIC);
            sqlite3_bind_int64(st, 4, now);
            sqlite3_step(st);
            sqlite3_finalize(st);
        }
    }
    return 0;
}
int main(int argc, char **argv) {
    int port = argc > 1 ? atoi(argv[1]) : 8080;
    if (port < 1 || port > 65535) {
        fprintf(stderr, "invalid port\n");
        return 2;
    }
    const char *dbpath = getenv("VOTING_DB");
    if (!dbpath || !*dbpath)
        dbpath = "data/voting_demo.sqlite3";
    mkdir("data", 0700);
    const char *at = getenv("VOTING_ADMIN_TOKEN");
    if (!at || strlen(at) < 32 || strlen(at) >= sizeof admin_token) {
        fprintf(
            stderr,
            "VOTING_ADMIN_TOKEN must be set to a secret of 32-255 characters; refusing to start\n");
        return 2;
    }
    snprintf(admin_token, sizeof admin_token, "%s", at);
    if (init_database(dbpath))
        return 1;
    signal(SIGINT, stop_server);
    signal(SIGTERM, stop_server);
    signal(SIGPIPE, SIG_IGN);
    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("socket");
        return 1;
    }
    int yes = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    const char *bind_env = getenv("VOTING_BIND_ADDRESS");
    if (!bind_env || !*bind_env)
        bind_env = "127.0.0.1";
    if (inet_pton(AF_INET, bind_env, &a.sin_addr) != 1) {
        fprintf(stderr, "invalid VOTING_BIND_ADDRESS\\n");
        close(listen_fd);
        sqlite3_close(db);
        return 2;
    }
    a.sin_port = htons((unsigned short)port);
    if (bind(listen_fd, (struct sockaddr *)&a, sizeof a) || listen(listen_fd, 128)) {
        perror("bind/listen");
        close(listen_fd);
        return 1;
    }
    fprintf(stderr, "C voting demo HTTP server on port %d; DB=%s\n", port, dbpath);
    while (!stopping) {
        int fd = accept(listen_fd, NULL, NULL);
        if (fd < 0) {
            if (stopping || errno == EINTR)
                break;
            perror("accept");
            continue;
        }
        Client *c = malloc(sizeof *c);
        if (!c) {
            close(fd);
            continue;
        }
        c->fd = fd;
        pthread_t t;
        if (pthread_create(&t, NULL, client_thread, c)) {
            close(fd);
            free(c);
        } else
            pthread_detach(t);
    }
    sqlite3_close(db);
    return 0;
}
