#define _POSIX_C_SOURCE 200809L
#include "voting_common.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    char id[64], name[96], region[64];
    unsigned long votes;
} Candidate;
typedef struct {
    char id[64], name[96], region[64], verification_ref[64];
    int age;
    bool verified, voted;
} Voter;
typedef struct {
    int fd;
    char peer_ip[INET6_ADDRSTRLEN];
} Client;
static Candidate candidates[MAX_CANDIDATES];
static Voter voters[MAX_VOTERS];
static size_t candidate_count, voter_count;
static pthread_mutex_t state_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned long total_votes, active_clients, peak_clients;
static time_t poll_open, poll_close;
static char data_dir[512] = "data", voter_path[600], vote_path[600], audit_path[600],
            candidate_path[600];
static char admin_token[256];
static int admin_enabled;
static volatile sig_atomic_t stopping;
static int listen_fd = -1;
static __thread char current_peer_ip[INET6_ADDRSTRLEN] = "unknown";

static void audit(const char *event, const char *id, const char *detail) {
    char line[768], stamp[32];
    time_t now = time(NULL);
    struct tm tmv;
    gmtime_r(&now, &tmv);
    strftime(stamp, sizeof stamp, "%Y-%m-%dT%H:%M:%SZ", &tmv);
    int n = snprintf(line, sizeof line, "%s event=%s voter=%s ip=%s detail=%s\n", stamp, event,
                     id ? id : "-", current_peer_ip[0] ? current_peer_ip : "unknown",
                     detail ? detail : "-");
    int fd = open(audit_path, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (fd >= 0) {
        if (n > 0 && (size_t)n < sizeof line) {
            (void)write(fd, line, (size_t)n);
            (void)fsync(fd);
        }
        close(fd);
    }
}
static int safe_field(const char *s, size_t max) {
    size_t n = s ? strlen(s) : 0;
    if (!n || n >= max)
        return 0;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') ||
              (s[i] >= '0' && s[i] <= '9') || s[i] == '_' || s[i] == '-' || s[i] == '.'))
            return 0;
    return 1;
}
static int safe_name(const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (!n || n >= 96)
        return 0;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') ||
              (s[i] >= '0' && s[i] <= '9') || s[i] == ' ' || s[i] == '_' || s[i] == '-' ||
              s[i] == '.' || s[i] == '\''))
            return 0;
    return 1;
}
static int no_extra(char *save) {
    char *copy = save;
    return strtok_r(NULL, " \t\r\n", &copy) == NULL;
}
static int constant_time_equal(const char *a, const char *b) {
    size_t na = strlen(a), nb = strlen(b), n = na > nb ? na : nb;
    unsigned int diff = (unsigned int)(na ^ nb);
    for (size_t i = 0; i < n; i++) {
        unsigned char x = i < na ? (unsigned char)a[i] : 0, y = i < nb ? (unsigned char)b[i] : 0;
        diff |= (unsigned int)(x ^ y);
    }
    return diff == 0;
}
static int find_voter(const char *id) {
    for (size_t i = 0; i < voter_count; i++)
        if (!strcmp(voters[i].id, id))
            return (int)i;
    return -1;
}
static int find_candidate(const char *id) {
    for (size_t i = 0; i < candidate_count; i++)
        if (!strcmp(candidates[i].id, id))
            return (int)i;
    return -1;
}
static int save_candidates(void) {
    char tmp[640];
    snprintf(tmp, sizeof tmp, "%s.tmp", candidate_path);
    FILE *f = fopen(tmp, "w");
    if (!f)
        return -1;
    int ok = 1;
    for (size_t i = 0; i < candidate_count; i++)
        if (fprintf(f, "%s|%s|%s\n", candidates[i].id, candidates[i].name, candidates[i].region) <
            0) {
            ok = 0;
            break;
        }
    if (fflush(f) || fsync(fileno(f)))
        ok = 0;
    if (fclose(f))
        ok = 0;
    if (!ok || rename(tmp, candidate_path)) {
        unlink(tmp);
        return -1;
    }
    return 0;
}
static void add_initial(const char *id, const char *name, const char *region) {
    if (candidate_count >= MAX_CANDIDATES)
        return;
    Candidate *c = &candidates[candidate_count++];
    snprintf(c->id, sizeof c->id, "%s", id);
    snprintf(c->name, sizeof c->name, "%s", name);
    snprintf(c->region, sizeof c->region, "%s", region);
    c->votes = 0;
}
static int load_candidates(void) {
    FILE *f = fopen(candidate_path, "r");
    if (!f) {
        if (errno != ENOENT)
            return -1;
        add_initial("C001", "Aarav Sharma", "North");
        add_initial("C002", "Meera Nair", "North");
        add_initial("C003", "Rohan Gupta", "South");
        add_initial("C004", "Isha Verma", "South");
        add_initial("C005", "Karan Singh", "East");
        add_initial("C006", "Ananya Das", "West");
        return save_candidates();
    }
    char line[256];
    while (fgets(line, sizeof line, f) && candidate_count < MAX_CANDIDATES) {
        line[strcspn(line, "\r\n")] = 0;
        char *a = strchr(line, '|');
        if (!a)
            continue;
        *a++ = 0;
        char *b = strchr(a, '|');
        if (!b)
            continue;
        *b++ = 0;
        if (!safe_field(line, 64) || !safe_name(a) || !safe_field(b, 64) ||
            find_candidate(line) >= 0)
            continue;
        add_initial(line, a, b);
    }
    fclose(f);
    return 0;
}
static int repair_incomplete_tail(const char *path) {
    int fd = open(path, O_RDWR);
    if (fd < 0)
        return errno == ENOENT ? 0 : -1;
    off_t end = lseek(fd, 0, SEEK_END);
    if (end < 0) {
        close(fd);
        return -1;
    }
    if (end == 0) {
        close(fd);
        return 0;
    }
    char ch;
    if (pread(fd, &ch, 1, end - 1) != 1) {
        close(fd);
        return -1;
    }
    if (ch == '\n') {
        close(fd);
        return 0;
    }
    off_t pos = end;
    while (pos > 0) {
        pos--;
        if (pread(fd, &ch, 1, pos) != 1) {
            close(fd);
            return -1;
        }
        if (ch == '\n') {
            int rc = ftruncate(fd, pos + 1) || fsync(fd);
            close(fd);
            return rc ? -1 : 1;
        }
    }
    int rc = ftruncate(fd, 0) || fsync(fd);
    close(fd);
    return rc ? -1 : 1;
}
static void load_voters(void) {
    FILE *f = fopen(voter_path, "r");
    if (!f)
        return;
    char line[320];
    while (voter_count < MAX_VOTERS && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *save = NULL;
        char *first = strtok_r(line, ",", &save);
        char *id = NULL, *age_s = NULL, *region = NULL, *name = NULL, *verification = NULL;
        if (first && !strcmp(first, "V1")) {
            id = strtok_r(NULL, ",", &save);
            age_s = strtok_r(NULL, ",", &save);
            region = strtok_r(NULL, ",", &save);
            name = strtok_r(NULL, ",", &save);
            verification = strtok_r(NULL, ",", &save);
            if (!id || !age_s || !region || !name || !verification || strtok_r(NULL, ",", &save))
                continue;
        } else {
            id = first;
            age_s = strtok_r(NULL, ",", &save);
            region = strtok_r(NULL, ",", &save);
            if (!id || !age_s || !region || strtok_r(NULL, ",", &save))
                continue;
        }
        char *end = NULL;
        long age = age_s ? strtol(age_s, &end, 10) : -1;
        if (!id || !region || !age_s || !end || *end || !safe_field(id, 64) ||
            !safe_field(region, 64) || age < 0 || age > 120 || find_voter(id) >= 0)
            continue;
        Voter *v = &voters[voter_count++];
        snprintf(v->id, 64, "%s", id);
        snprintf(v->region, 64, "%s", region);
        snprintf(v->name, 96, "%s", name && safe_name(name) ? name : id);
        snprintf(v->verification_ref, 64, "%s",
                 verification && safe_field(verification, 64) ? verification : "LEGACY-DEMO");
        v->age = (int)age;
        v->verified = true;
        v->voted = false;
    }
    fclose(f);
}
static int write_all(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        off += (size_t)n;
    }
    return 0;
}
static int persist_voter(const Voter *v) {
    int fd = open(voter_path, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (fd < 0)
        return -1;
    off_t start = lseek(fd, 0, SEEK_END);
    char line[320];
    int n = snprintf(line, sizeof line, "V1,%s,%d,%s,%s,%s\n", v->id, v->age, v->region, v->name,
                     v->verification_ref);
    int ok = start >= 0 && n > 0 && (size_t)n < sizeof line &&
             write_all(fd, line, (size_t)n) == 0 && fsync(fd) == 0;
    if (!ok && start >= 0) {
        (void)ftruncate(fd, start);
        (void)fsync(fd);
    }
    close(fd);
    return ok ? 0 : -1;
}
static int make_receipt(char out[33]) {
    static const char hex[] = "0123456789abcdef";
    unsigned char raw[16];
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0)
        return -1;
    size_t got = 0;
    while (got < sizeof raw) {
        ssize_t n = read(fd, raw + got, sizeof raw - got);
        if (n <= 0) {
            close(fd);
            return -1;
        }
        got += (size_t)n;
    }
    close(fd);
    for (size_t i = 0; i < sizeof raw; i++) {
        out[i * 2] = hex[raw[i] >> 4];
        out[i * 2 + 1] = hex[raw[i] & 15];
    }
    out[32] = 0;
    return 0;
}
static int record_vote(const char *voter, const char *candidate, const char *request_id,
                       const char *receipt) {
    int fd = open(vote_path, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (fd < 0)
        return -1;
    off_t start = lseek(fd, 0, SEEK_END);
    char line[320];
    int n = snprintf(line, sizeof line, "V1,%s,%s,%s,%s,%lld\n", voter, candidate,
                     request_id ? request_id : "-", receipt, (long long)time(NULL));
    int ok = start >= 0 && n > 0 && (size_t)n < sizeof line &&
             write_all(fd, line, (size_t)n) == 0 && fsync(fd) == 0;
    if (!ok && start >= 0) {
        (void)ftruncate(fd, start);
        (void)fsync(fd);
    }
    close(fd);
    return ok ? 0 : -1;
}
/* 1=same request already committed, 2=request ID reused for another vote, 0=not seen. */
static int lookup_request(const char *request_id, const char *voter, const char *candidate,
                          char receipt_out[33]) {
    if (!request_id)
        return 0;
    FILE *f = fopen(vote_path, "r");
    if (!f)
        return 0;
    char line[320], version[3], v[64], c[64], r[96], receipt[33];
    long long stamp;
    int result = 0;
    while (fgets(line, sizeof line, f)) {
        int n = sscanf(line, "%2[^,],%63[^,],%63[^,],%95[^,],%32[0-9a-f],%lld", version, v, c, r,
                       receipt, &stamp);
        if (n == 6 && !strcmp(version, "V1") && !strcmp(r, request_id)) {
            result = (!strcmp(v, voter) && !strcmp(c, candidate)) ? 1 : 2;
            if (result == 1)
                snprintf(receipt_out, 33, "%s", receipt);
            break;
        }
    }
    fclose(f);
    return result;
}
static int verify_receipt(const char *receipt, long long *cast_at) {
    FILE *f = fopen(vote_path, "r");
    if (!f)
        return 0;
    char line[320], version[3], v[64], c[64], r[96], stored[33];
    long long stamp = 0;
    int found = 0;
    while (fgets(line, sizeof line, f)) {
        int n = sscanf(line, "%2[^,],%63[^,],%63[^,],%95[^,],%32[0-9a-f],%lld", version, v, c, r,
                       stored, &stamp);
        if (n == 6 && !strcmp(version, "V1") && !strcmp(stored, receipt)) {
            *cast_at = stamp;
            found = 1;
            break;
        }
    }
    fclose(f);
    return found;
}
/* 1=same request already committed, 2=request ID reused for another vote, 0=not seen. */
static void load_votes(void) {
    FILE *f = fopen(vote_path, "r");
    if (!f)
        return;
    char line[320], version[3], voter[64], candidate[64], request_id[96], receipt[33];
    long long stamp;
    while (fgets(line, sizeof line, f)) {
        int vi = -1, ci = -1;
        if (!strncmp(line, "V1,", 3)) {
            if (sscanf(line, "%2[^,],%63[^,],%63[^,],%95[^,],%32[0-9a-f],%lld", version, voter,
                       candidate, request_id, receipt, &stamp) != 6 ||
                strcmp(version, "V1"))
                continue;
        } else if (sscanf(line, "%63[^,],%63[^,]", voter, candidate) != 2)
            continue;
        vi = find_voter(voter);
        ci = find_candidate(candidate);
        if (vi >= 0 && ci >= 0 && !voters[vi].voted) {
            voters[vi].voted = true;
            candidates[ci].votes++;
            total_votes++;
        }
    }
    fclose(f);
}
static int send_line(int fd, const char *s) {
    size_t n = strlen(s), off = 0;
    while (off < n) {
        ssize_t r = send(fd, s + off, n - off, 0);
        if (r <= 0)
            return -1;
        off += (size_t)r;
    }
    return 0;
}
static int sendf(int fd, const char *fmt, ...) {
    char out[RESPONSE_SIZE];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(out, sizeof out, fmt, ap);
    va_end(ap);
    return send_line(fd, out);
}
static int poll_active(time_t now) { return now >= poll_open && now <= poll_close; }
static void candidate_command(int fd, char *save, int is_admin) {
    if (!is_admin) {
        send_line(fd, "ERROR Admin authentication required\n");
        return;
    }
    char *action = strtok_r(NULL, " \t\r\n", &save);
    if (!action) {
        send_line(fd, "ERROR Usage: CANDIDATE ADD <id> <region> <name> | CANDIDATE REMOVE <id>\n");
        return;
    }
    pthread_mutex_lock(&state_lock);
    if (!strcmp(action, "ADD")) {
        char *id = strtok_r(NULL, " \t\r\n", &save), *region = strtok_r(NULL, " \t\r\n", &save),
             *name = save;
        while (name && (*name == ' ' || *name == '\t'))
            name++;
        if (name) {
            name[strcspn(name, "\r\n")] = 0;
        }
        if (!id || !region || !name || !safe_field(id, 64) || !safe_field(region, 64) ||
            !safe_name(name))
            send_line(fd, "ERROR Invalid candidate fields; use letters, numbers, spaces, _ - . or "
                          "apostrophe\n");
        else if (candidate_count >= MAX_CANDIDATES)
            send_line(fd, "ERROR Candidate limit reached\n");
        else if (find_candidate(id) >= 0)
            send_line(fd, "ERROR Candidate ID already exists\n");
        else {
            Candidate c = {0};
            snprintf(c.id, sizeof c.id, "%s", id);
            snprintf(c.region, sizeof c.region, "%s", region);
            snprintf(c.name, sizeof c.name, "%s", name);
            candidates[candidate_count++] = c;
            if (save_candidates()) {
                candidate_count--;
                send_line(fd, "ERROR Could not save candidate roster\n");
            } else {
                audit("candidate_added", id, region);
                send_line(fd, "OK Candidate added\n");
            }
        }
    } else if (!strcmp(action, "REMOVE")) {
        char *id = strtok_r(NULL, " \t\r\n", &save);
        int i = id ? find_candidate(id) : -1;
        if (!id)
            send_line(fd, "ERROR Usage: CANDIDATE REMOVE <id>\n");
        else if (i < 0)
            send_line(fd, "ERROR Candidate not found\n");
        else if (candidates[i].votes > 0)
            send_line(fd, "ERROR Cannot remove a candidate with recorded votes\n");
        else {
            Candidate old = candidates[i];
            for (size_t j = (size_t)i; j + 1 < candidate_count; j++)
                candidates[j] = candidates[j + 1];
            candidate_count--;
            if (save_candidates()) {
                candidates[candidate_count++] = old;
                send_line(fd, "ERROR Could not save candidate roster\n");
            } else {
                audit("candidate_removed", id, old.name);
                send_line(fd, "OK Candidate removed\n");
            }
        }
    } else
        send_line(fd, "ERROR Use CANDIDATE ADD or CANDIDATE REMOVE\n");
    pthread_mutex_unlock(&state_lock);
}
static void command(int fd, char *line, int *authenticated, int *auth_index, int *is_admin) {
    char *save = NULL, *cmd = strtok_r(line, " \t\r\n", &save);
    if (!cmd) {
        send_line(fd, "ERROR Empty command\n");
        return;
    }
    if (!strcmp(cmd, "QUIT")) {
        send_line(fd, "OK Bye\n");
        shutdown(fd, SHUT_RDWR);
        return;
    }
    if (!strcmp(cmd, "ADMIN")) {
        char *token = strtok_r(NULL, " \t\r\n", &save);
        if (!admin_enabled)
            send_line(fd, "ERROR Admin operations are disabled; configure VOTING_ADMIN_TOKEN\n");
        else if (token && constant_time_equal(token, admin_token)) {
            *is_admin = 1;
            audit("admin_login", "admin", "success");
            send_line(fd, "OK Admin authenticated\n");
        } else {
            audit("admin_login", "admin", "failed");
            send_line(fd, "ERROR Admin authentication failed\n");
        }
        return;
    }
    if (!strcmp(cmd, "CANDIDATE")) {
        candidate_command(fd, save, *is_admin);
        return;
    }
    if (!strcmp(cmd, "REGISTER")) {
        char *id = strtok_r(NULL, " \t\r\n", &save), *age_s = strtok_r(NULL, " \t\r\n", &save),
             *region = strtok_r(NULL, " \t\r\n", &save), *name = strtok_r(NULL, " \t\r\n", &save),
             *verification = strtok_r(NULL, " \t\r\n", &save), *end = NULL;
        long age = age_s ? strtol(age_s, &end, 10) : -1;
        char expected[80] = "";
        if (id)
            snprintf(expected, sizeof expected, "DEMO-%s", id);
        pthread_mutex_lock(&state_lock);
        if (!id || !age_s || !region || !safe_field(id, 64) || !safe_field(region, 64) || !end ||
            *end || age < 0 || age > 120 || !no_extra(save) || !name || !verification ||
            !safe_name(name) || !safe_field(verification, 64) || strcmp(verification, expected))
            send_line(fd,
                      "ERROR Invalid registration fields, extra data, or demo verification code\n");
        else if (voter_count >= MAX_VOTERS)
            send_line(fd, "ERROR Voter registry full\n");
        else if (find_voter(id) >= 0)
            send_line(fd, "ERROR Voter already registered\n");
        else {
            Voter v = {0};
            snprintf(v.id, 64, "%s", id);
            snprintf(v.region, 64, "%s", region);
            snprintf(v.name, 96, "%s", name ? name : id);
            snprintf(v.verification_ref, 64, "%s", verification ? verification : "LEGACY-DEMO");
            v.age = (int)age;
            v.verified = true;
            if (persist_voter(&v))
                send_line(fd, "ERROR Could not persist registration\n");
            else {
                voters[voter_count++] = v;
                *auth_index = (int)voter_count - 1;
                *authenticated = 1;
                audit("register", id, region);
                send_line(fd, "OK Registered and authenticated\n");
            }
        }
        pthread_mutex_unlock(&state_lock);
        return;
    }
    if (!strcmp(cmd, "AUTH")) {
        char *id = strtok_r(NULL, " \t\r\n", &save), *age_s = strtok_r(NULL, " \t\r\n", &save),
             *region = strtok_r(NULL, " \t\r\n", &save),
             *verification = strtok_r(NULL, " \t\r\n", &save), *end = NULL;
        long age = age_s ? strtol(age_s, &end, 10) : -1;
        pthread_mutex_lock(&state_lock);
        int i = id ? find_voter(id) : -1;
        if (!id || !age_s || !region || !end || *end || !no_extra(save) || i < 0 ||
            age != (i >= 0 ? voters[i].age : -2) ||
            strcmp(region, i >= 0 ? voters[i].region : "") ||
            (!verification || (i >= 0 && strcmp(verification, voters[i].verification_ref)))) {
            audit("login_failed", id, "identity_fields_mismatch_or_extra_data");
            send_line(fd, "ERROR Identity, verification, or extra data mismatch\n");
        } else if (age < 18) {
            audit("login_failed", id, "underage");
            send_line(fd, "ERROR Voter must be at least 18\n");
        } else {
            *authenticated = 1;
            *auth_index = i;
            audit("login_success", id, "-");
            send_line(fd, "OK Authenticated\n");
        }
        pthread_mutex_unlock(&state_lock);
        return;
    }
    if (!strcmp(cmd, "MYVOTE")) {
        if (!*authenticated || *auth_index < 0)
            send_line(fd, "ERROR Authenticate first\n");
        else {
            pthread_mutex_lock(&state_lock);
            sendf(fd, "RESULT participation=%s\n",
                  voters[*auth_index].voted ? "RECORDED" : "NOT_RECORDED");
            pthread_mutex_unlock(&state_lock);
        }
        return;
    }
    if (!strcmp(cmd, "VERIFY")) {
        char *receipt = strtok_r(NULL, " \t\r\n", &save);
        if (!receipt || !safe_field(receipt, 33) || strlen(receipt) != 32 || !no_extra(save))
            send_line(fd, "ERROR Invalid receipt or extra data\n");
        else {
            long long cast_at = 0;
            if (verify_receipt(receipt, &cast_at)) {
                audit("receipt_verified", "-", receipt);
                sendf(fd, "RESULT receipt_status=RECORDED cast_at=%lld\n", cast_at);
            } else {
                audit("receipt_check_failed", "-", "not_found");
                send_line(fd, "RESULT receipt_status=NOT_FOUND\n");
            }
        }
        return;
    }
    if (!strcmp(cmd, "CANDIDATES")) {
        pthread_mutex_lock(&state_lock);
        sendf(fd, "RESULT TOTAL_CANDIDATES=%zu\n", candidate_count);
        for (size_t i = 0; i < candidate_count; i++)
            sendf(fd, "CANDIDATE id=%s|name=%s|region=%s|votes=%lu\n", candidates[i].id,
                  candidates[i].name, candidates[i].region, candidates[i].votes);
        pthread_mutex_unlock(&state_lock);
        return;
    }
    if (!strcmp(cmd, "STATUS")) {
        pthread_mutex_lock(&state_lock);
        sendf(fd,
              "RESULT "
              "POLL_ACTIVE=%d|OPEN=%lld|CLOSE=%lld|TOTAL_VOTES_CAST=%lu|CURRENT_CONCURRENT_VOTERS=%"
              "lu|PEAK_CONCURRENT_VOTERS=%lu\n",
              poll_active(time(NULL)), (long long)poll_open, (long long)poll_close, total_votes,
              active_clients, peak_clients);
        pthread_mutex_unlock(&state_lock);
        return;
    }
    if (!strcmp(cmd, "VOTE")) {
        char *cid = strtok_r(NULL, " \t\r\n", &save);
        char *request_id = strtok_r(NULL, " \t\r\n", &save);
        char receipt[33] = "";
        pthread_mutex_lock(&state_lock);
        if (!*authenticated || *auth_index < 0 || !cid)
            send_line(fd, "ERROR Authenticate before voting\n");
        else if (!no_extra(save) || (request_id && !safe_field(request_id, 96)))
            send_line(fd, "ERROR Invalid request ID or unexpected extra data\n");
        else {
            Voter *v = &voters[*auth_index];
            int ci = find_candidate(cid);
            int prior = (ci >= 0) ? lookup_request(request_id, v->id, cid, receipt) : 0;
            if (prior == 1) {
                sendf(fd, "OK Vote already recorded REQUEST_ID=%s RECEIPT=%s\n", request_id,
                      receipt);
            } else if (prior == 2)
                send_line(fd, "ERROR Request ID was already used for a different vote\n");
            else if (!poll_active(time(NULL)))
                send_line(fd, "ERROR Poll is not currently open\n");
            else if (v->age < 18 || !v->verified)
                send_line(fd, "ERROR Ineligible or unverified voter\n");
            else if (v->voted)
                send_line(fd, "ERROR Duplicate vote rejected\n");
            else if (ci < 0)
                send_line(fd, "ERROR Unknown candidate\n");
            else if (strcmp(v->region, candidates[ci].region))
                send_line(fd, "ERROR Candidate is outside your assigned constituency\n");
            else if (make_receipt(receipt))
                send_line(fd, "ERROR Secure receipt generation failed\n");
            else if (record_vote(v->id, cid, request_id, receipt))
                send_line(fd, "ERROR Vote could not be durably recorded\n");
            else {
                v->voted = true;
                candidates[ci].votes++;
                total_votes++;
                audit("vote", v->id, request_id ? request_id : receipt);
                sendf(fd, "OK Vote recorded RECEIPT=%s\n", receipt);
            }
        }
        pthread_mutex_unlock(&state_lock);
        return;
    }
    if (!strcmp(cmd, "STATS") || !strcmp(cmd, "DASHBOARD") || !strcmp(cmd, "REPORT")) {
        pthread_mutex_lock(&state_lock);
        size_t regions = 0;
        char seen[MAX_VOTERS][64];
        for (size_t i = 0; i < voter_count; i++) {
            size_t j = 0;
            for (; j < regions; j++)
                if (!strcmp(seen[j], voters[i].region))
                    break;
            if (j == regions && regions < MAX_VOTERS)
                snprintf(seen[regions++], 64, "%s", voters[i].region);
        }
        int active = poll_active(time(NULL));
        sendf(fd,
              "RESULT "
              "TOTAL_POLLS=1|ACTIVE_POLLS=%d|CLOSED_POLLS=%d|TOTAL_REGISTERED_VOTERS=%zu|TOTAL_"
              "VOTES_CAST=%lu|TURNOUT_PERCENT=%.2f|CURRENT_CONCURRENT_VOTERS=%lu|PEAK_CONCURRENT_"
              "VOTERS=%lu|TOTAL_CANDIDATES=%zu|TOTAL_REGIONS=%zu\n",
              active, !active, voter_count, total_votes,
              voter_count ? 100.0 * (double)total_votes / voter_count : 0.0, active_clients,
              peak_clients, candidate_count, regions);
        for (size_t i = 0; i < candidate_count; i++)
            sendf(fd, "CANDIDATE id=%s|name=%s|region=%s|votes=%lu\n", candidates[i].id,
                  candidates[i].name, candidates[i].region, candidates[i].votes);
        for (size_t r = 0; r < regions; r++) {
            unsigned long rv = 0;
            size_t eligible = 0;
            for (size_t i = 0; i < voter_count; i++)
                if (!strcmp(voters[i].region, seen[r])) {
                    eligible++;
                    if (voters[i].voted)
                        rv++;
                }
            sendf(fd, "REGION name=%s|registered=%zu|votes=%lu|turnout_percent=%.2f\n", seen[r],
                  eligible, rv, eligible ? 100.0 * (double)rv / eligible : 0.0);
        }
        if (!active) {
            int first = -1, second = -1;
            for (size_t i = 0; i < candidate_count; i++)
                if (first < 0 || candidates[i].votes > candidates[first].votes) {
                    second = first;
                    first = (int)i;
                } else if (second < 0 || candidates[i].votes > candidates[second].votes)
                    second = (int)i;
            if (first >= 0)
                sendf(fd, "WINNER id=%s|name=%s|votes=%lu\n", candidates[first].id,
                      candidates[first].name, candidates[first].votes);
            if (second >= 0)
                sendf(fd, "RUNNER_UP id=%s|name=%s|votes=%lu\n", candidates[second].id,
                      candidates[second].name, candidates[second].votes);
            for (size_t i = 0; i < candidate_count; i++)
                if ((int)i != first && (int)i != second)
                    sendf(fd, "LOSER id=%s|name=%s|votes=%lu\n", candidates[i].id,
                          candidates[i].name, candidates[i].votes);
        } else
            send_line(fd, "RESULTS_PENDING Poll has not closed\n");
        pthread_mutex_unlock(&state_lock);
        return;
    }
    send_line(fd, "ERROR Unknown command\n");
}
static void *client_thread(void *arg) {
    Client *c = arg;
    int fd = c->fd;
    struct timeval timeout = {.tv_sec = 15, .tv_usec = 0};
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
    char peer_ip[INET6_ADDRSTRLEN];
    snprintf(peer_ip, sizeof peer_ip, "%s", c->peer_ip);
    free(c);
    snprintf(current_peer_ip, sizeof current_peer_ip, "%s", peer_ip);
    audit("client_connected", "-", peer_ip);
    char input[BUFFER_SIZE];
    size_t used = 0;
    int authenticated = 0, auth_index = -1, is_admin = 0;
    while (!stopping) {
        char ch;
        ssize_t n = recv(fd, &ch, 1, 0);
        if (n <= 0)
            break;
        if (ch == '\n') {
            input[used] = '\0';
            command(fd, input, &authenticated, &auth_index, &is_admin);
            used = 0;
            continue;
        }
        if (ch != '\r') {
            if (used + 1 >= sizeof input) {
                send_line(fd, "ERROR Command too long\n");
                break;
            }
            input[used++] = ch;
        }
    }
    audit("client_disconnected", "-", peer_ip);
    close(fd);
    pthread_mutex_lock(&state_lock);
    if (active_clients)
        active_clients--;
    pthread_mutex_unlock(&state_lock);
    return NULL;
}
static void on_signal(int sig) {
    (void)sig;
    stopping = 1;
    if (listen_fd >= 0)
        close(listen_fd);
}
int main(int argc, char **argv) {
    int port = argc > 1 ? atoi(argv[1]) : 8080;
    if (port < 1 || port > 65535) {
        fprintf(stderr, "invalid port\n");
        return 2;
    }
    time_t now = time(NULL);
    poll_open = argc > 2 ? (time_t)atoll(argv[2]) : now - 60;
    poll_close = argc > 3 ? (time_t)atoll(argv[3]) : now + 86400;
    if (poll_open <= 0 || poll_close <= poll_open) {
        fprintf(stderr, "invalid poll window: close must be after open\n");
        return 2;
    }
    const char *env = getenv("VOTING_DATA_DIR");
    if (env && *env)
        snprintf(data_dir, sizeof data_dir, "%s", env);
    const char *admin_env = getenv("VOTING_ADMIN_TOKEN");
    if (admin_env && *admin_env && strlen(admin_env) < sizeof admin_token) {
        snprintf(admin_token, sizeof admin_token, "%s", admin_env);
        admin_enabled = 1;
    }
    if (mkdir(data_dir, 0700) < 0 && errno != EEXIST) {
        perror("mkdir data dir");
        return 1;
    }
    snprintf(voter_path, sizeof voter_path, "%s/voters.csv", data_dir);
    snprintf(vote_path, sizeof vote_path, "%s/votes.csv", data_dir);
    snprintf(audit_path, sizeof audit_path, "%s/audit.log", data_dir);
    snprintf(candidate_path, sizeof candidate_path, "%s/candidates.txt", data_dir);
    if (load_candidates()) {
        perror("load candidates");
        return 1;
    }
    if (repair_incomplete_tail(voter_path) < 0 || repair_incomplete_tail(vote_path) < 0) {
        perror("repair data tail");
        return 1;
    }
    load_voters();
    load_votes();
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);
    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("socket");
        return 1;
    }
    int yes = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    const char *bind_env = getenv("VOTING_BIND_ADDRESS");
    if (!bind_env || !*bind_env)
        bind_env = "127.0.0.1";
    if (inet_pton(AF_INET, bind_env, &addr.sin_addr) != 1) {
        fprintf(stderr, "invalid VOTING_BIND_ADDRESS\\n");
        close(listen_fd);
        return 2;
    }
    addr.sin_port = htons((unsigned short)port);
    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof addr) < 0 ||
        listen(listen_fd, SERVER_BACKLOG) < 0) {
        perror("bind/listen");
        close(listen_fd);
        return 1;
    }
    fprintf(stderr, "Voting demo listening on %d; poll [%lld,%lld]\n", port, (long long)poll_open,
            (long long)poll_close);
    while (!stopping) {
        struct sockaddr_storage peer_addr;
        socklen_t peer_len = sizeof peer_addr;
        int fd = accept(listen_fd, (struct sockaddr *)&peer_addr, &peer_len);
        if (fd < 0) {
            if (errno == EINTR || stopping)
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
        if (peer_addr.ss_family == AF_INET) {
            struct sockaddr_in *p = (struct sockaddr_in *)&peer_addr;
            if (!inet_ntop(AF_INET, &p->sin_addr, c->peer_ip, sizeof c->peer_ip))
                snprintf(c->peer_ip, sizeof c->peer_ip, "unknown");
        } else if (peer_addr.ss_family == AF_INET6) {
            struct sockaddr_in6 *p = (struct sockaddr_in6 *)&peer_addr;
            if (!inet_ntop(AF_INET6, &p->sin6_addr, c->peer_ip, sizeof c->peer_ip))
                snprintf(c->peer_ip, sizeof c->peer_ip, "unknown");
        } else
            snprintf(c->peer_ip, sizeof c->peer_ip, "unknown");
        pthread_mutex_lock(&state_lock);
        active_clients++;
        if (active_clients > peak_clients)
            peak_clients = active_clients;
        pthread_mutex_unlock(&state_lock);
        pthread_t thread;
        if (pthread_create(&thread, NULL, client_thread, c)) {
            pthread_mutex_lock(&state_lock);
            active_clients--;
            pthread_mutex_unlock(&state_lock);
            close(fd);
            free(c);
        } else
            pthread_detach(thread);
    }
    return 0;
}
