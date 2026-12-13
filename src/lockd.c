/*
 * lockd.c - the lock service, a QNX resource manager at /dev/hv/lock.
 *
 * Technicians place and remove their own locks through the tablet service.
 * Anyone in the car may ask to close the high-voltage contactors; while any
 * lock is on, every such request is refused. After the last lock comes off,
 * the contactors close only if the insulation reading is safe.
 *
 * The lock service is the only process the contactor driver obeys. Locks are
 * written to storage (fsync, then an atomic rename) before a lock is confirmed,
 * so a restarted lock service holds exactly the locks its predecessor held.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/stat.h>
#include <unistd.h>

#include "hv.h"

#define WHO "lockd"
#ifndef LOCK_DIR
#define LOCK_DIR "/data/hvlock"
#endif
#define LOCK_DB  LOCK_DIR "/locks.db"
#define LOCK_TMP LOCK_DIR "/locks.db.tmp"

typedef struct {
    char tech[16];
    uint64_t salt;
    uint64_t hash; /* the PIN is never stored */
    long long placed;
    int tries;                /* wrong PINs in a row */
    long long cooldown_until; /* refuses every unlock until then */
} lock_t;

static lock_t locks[MAX_LOCKS];
static int nlocks;
static int cfd = -1; /* our controller connection to the contactor driver */

/* Counts since this lock service started, and the latest events, for the tablet page. */
static int n_refused_locked, n_refused_insulation, n_granted, n_wrong_pins, n_cooldown;
static hvl_event_t events[NEVENTS];
static int ev_next, ev_count;

static void add_event(uid_t who, const char *what, const char *result, const char *reason)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    hvl_event_t *e = &events[ev_next];
    e->t = (int32_t)ts.tv_sec;
    e->ms = (int32_t)(ts.tv_nsec / 1000000L);
    snprintf(e->who, sizeof(e->who), "%s", uid_name(who));
    snprintf(e->what, sizeof(e->what), "%s", what);
    snprintf(e->result, sizeof(e->result), "%s", result);
    snprintf(e->reason, sizeof(e->reason), "%s", reason);
    ev_next = (ev_next + 1) % NEVENTS;
    if (ev_count < NEVENTS)
        ev_count++;
}
static iofunc_attr_t a_lock;
static resmgr_connect_funcs_t cfuncs;
static resmgr_io_funcs_t iofuncs;

static uint64_t pin_hash(uint64_t salt, const char *pin)
{
    uint64_t h = 1469598103934665603ULL;
    for (int i = 0; i < 8; i++) {
        h ^= (salt >> (8 * i)) & 0xff;
        h *= 1099511628211ULL;
    }
    for (const unsigned char *p = (const unsigned char *)pin; *p; p++) {
        h ^= *p;
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t new_salt(void)
{
    uint64_t s = 0;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        if (read(fd, &s, sizeof(s)) != (ssize_t)sizeof(s))
            s = 0;
        close(fd);
    }
    if (s == 0)
        s = ((uint64_t)time(NULL) << 20) ^ (uint64_t)getpid();
    return s;
}

static int find_lock(const char *tech)
{
    for (int i = 0; i < nlocks; i++)
        if (strcmp(locks[i].tech, tech) == 0)
            return i;
    return -1;
}

static void lock_names(char *out, size_t n)
{
    out[0] = '\0';
    for (int i = 0; i < nlocks; i++) {
        strncat(out, locks[i].tech, n - strlen(out) - 1);
        if (i + 1 < nlocks)
            strncat(out, ",", n - strlen(out) - 1);
    }
    if (nlocks == 0)
        strncat(out, "-", n - 1);
}

/* Write all locks to a temp file, fsync it, then rename it over the database. */
static int save_locks(void)
{
    int fd = open(LOCK_TMP, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0)
        return errno;
    char line[128];
    for (int i = 0; i < nlocks; i++) {
        int n = snprintf(line, sizeof(line), "%s %016llx %016llx %lld %d %lld\n", locks[i].tech,
                         (unsigned long long)locks[i].salt, (unsigned long long)locks[i].hash,
                         locks[i].placed, locks[i].tries, locks[i].cooldown_until);
        if (write(fd, line, (size_t)n) != n) {
            int e = errno;
            close(fd);
            return e ? e : EIO;
        }
    }
    if (fsync(fd) != 0) {
        int e = errno;
        close(fd);
        return e;
    }
    close(fd);
    if (rename(LOCK_TMP, LOCK_DB) != 0)
        return errno;
    return EOK;
}

static void load_locks(void)
{
    FILE *f = fopen(LOCK_DB, "r");
    nlocks = 0;
    if (!f)
        return;
    char tech[64];
    unsigned long long salt, hash;
    long long placed, until;
    int tries;
    while (nlocks < MAX_LOCKS &&
           fscanf(f, "%63s %llx %llx %lld %d %lld", tech, &salt, &hash, &placed, &tries, &until) == 6) {
        snprintf(locks[nlocks].tech, sizeof(locks[nlocks].tech), "%s", tech);
        locks[nlocks].salt = salt;
        locks[nlocks].hash = hash;
        locks[nlocks].placed = placed;
        locks[nlocks].tries = tries;
        locks[nlocks].cooldown_until = until;
        nlocks++;
    }
    fclose(f);
}

/* Send one command to the contactor driver over our controller connection.
 * A connection left over from a driver that has died is replaced once. */
static int contactor(int dcmd, hv_status_t *s)
{
    int r = EOK;
    for (int attempt = 0; attempt < 2; attempt++) {
        memset(s, 0, sizeof(*s));
        if (cfd < 0) {
            cfd = open(PATH_CONTACTOR, O_RDWR);
            if (cfd < 0)
                return errno;
            hv_status_t o;
            if (nlocks > 0) /* a fresh driver: with locks on, make sure power stays off */
                devctl(cfd, DCMD_HV_OPEN, &o, sizeof(o), NULL);
            else
                devctl(cfd, DCMD_HV_STATUS, &o, sizeof(o), NULL);
            LOG(WHO, "EV=driver_connected locks=%d contactors=%s", nlocks, state_name(o.state));
        }
        r = devctl(cfd, dcmd, s, sizeof(*s), NULL);
        if (r == EOK || r == EAGAIN)
            return r;
        close(cfd);
        cfd = -1;
        LOG(WHO, "EV=driver_lost errno=%d(%s)", r, strerror(r));
    }
    return r;
}

static void sender(resmgr_context_t *ctp, pid_t *pid, uid_t *euid)
{
    struct _client_info *info = NULL;
    *pid = 0;
    *euid = (uid_t)-1;
    if (iofunc_client_info_ext(ctp, 0, &info, 0) == EOK && info) {
        *pid = info->pid;
        *euid = info->cred.euid;
        iofunc_client_info_ext_free(&info);
    }
}

static int valid_name(const char *s)
{
    size_t n = strlen(s);
    if (n < 2 || n > 15)
        return 0;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '-'))
            return 0;
    return 1;
}

static int valid_pin(const char *s)
{
    size_t n = strlen(s);
    if (n < 4 || n > 15)
        return 0;
    for (; *s; s++)
        if (*s < '0' || *s > '9')
            return 0;
    return 1;
}

#define REPLY(g, ...)                                                          \
    do {                                                                       \
        rep->granted = (g);                                                    \
        snprintf(rep->reason, sizeof(rep->reason), __VA_ARGS__);               \
    } while (0)

static void do_lock(const hvl_req_t *q, pid_t pid, uid_t euid, hvl_reply_t *rep)
{
    hv_status_t s;
    if (euid != UID_TABLET) {
        REPLY(0, "only the technicians' tablet service may place locks");
        LOG(WHO, "EV=lock tech=%s by_pid=%d by_uid=%d(%s) result=REFUSED reason=wrong-sender",
            q->tech, pid, (int)euid, uid_name(euid));
        return;
    }
    if (!valid_name(q->tech) || !valid_pin(q->pin)) {
        REPLY(0, "a name (a-z, 0-9) and a PIN of 4 to 15 digits are needed");
        LOG(WHO, "EV=lock tech=%s by_pid=%d result=REFUSED reason=malformed", q->tech, pid);
        return;
    }
    if (find_lock(q->tech) >= 0) {
        REPLY(0, "%s already holds a lock", q->tech);
        LOG(WHO, "EV=lock tech=%s by_pid=%d result=REFUSED reason=already-locked", q->tech, pid);
        return;
    }
    if (nlocks >= MAX_LOCKS) {
        REPLY(0, "all %d lock slots are in use", MAX_LOCKS);
        LOG(WHO, "EV=lock tech=%s by_pid=%d result=REFUSED reason=full", q->tech, pid);
        return;
    }
    /* Power goes off first; the lock only counts once the contactors are open. */
    int r = contactor(DCMD_HV_OPEN, &s);
    if (r != EOK || s.state != HV_OPEN) {
        REPLY(0, "the contactors did not open (errno %d); no lock placed", r);
        LOG(WHO, "EV=lock tech=%s by_pid=%d result=REFUSED reason=contactor-error-%d", q->tech,
            pid, r);
        return;
    }
    lock_t *l = &locks[nlocks];
    memset(l, 0, sizeof(*l));
    snprintf(l->tech, sizeof(l->tech), "%s", q->tech);
    l->salt = new_salt();
    l->hash = pin_hash(l->salt, q->pin);
    l->placed = (long long)time(NULL);
    nlocks++;
    r = save_locks();
    if (r != EOK) {
        nlocks--;
        REPLY(0, "the lock could not be stored (errno %d); no lock placed", r);
        LOG(WHO, "EV=lock tech=%s by_pid=%d result=REFUSED reason=storage-error-%d", q->tech,
            pid, r);
        return;
    }
    rep->state = s.state;
    REPLY(1, "lock placed by %s; %d lock(s) on; contactors %s", q->tech, nlocks,
          state_name(s.state));
    LOG(WHO, "EV=lock tech=%s by_pid=%d by_uid=%d(%s) result=OK locks=%d contactors=%s", q->tech,
        pid, (int)euid, uid_name(euid), nlocks, state_name(s.state));
}

static void do_unlock(const hvl_req_t *q, pid_t pid, uid_t euid, hvl_reply_t *rep)
{
    if (euid != UID_TABLET) {
        REPLY(0, "only the technicians' tablet service may remove locks");
        LOG(WHO, "EV=unlock tech=%s by_pid=%d by_uid=%d(%s) result=REFUSED reason=wrong-sender locks=%d",
            q->tech, pid, (int)euid, uid_name(euid), nlocks);
        return;
    }
    int i = find_lock(q->tech);
    if (i < 0) {
        REPLY(0, "%s holds no lock", q->tech);
        LOG(WHO, "EV=unlock tech=%s by_pid=%d result=REFUSED reason=no-such-lock locks=%d",
            q->tech, pid, nlocks);
        return;
    }
    lock_t *l = &locks[i];
    long long now = (long long)time(NULL);
    if (l->cooldown_until > now) {
        n_cooldown++;
        REPLY(0, "too many wrong PINs: no unlocks for %lld s", l->cooldown_until - now);
        LOG(WHO, "EV=unlock tech=%s by_pid=%d result=REFUSED reason=too-many-wrong-pins cooldown_left=%lld locks=%d",
            q->tech, pid, l->cooldown_until - now, nlocks);
        return;
    }
    if (pin_hash(l->salt, q->pin) != l->hash) {
        n_wrong_pins++;
        if (++l->tries >= PIN_TRIES) {
            l->tries = 0;
            l->cooldown_until = now + PIN_COOLDOWN_S;
        }
        save_locks(); /* a restart must not reset the count */
        if (l->cooldown_until > now)
            REPLY(0, "wrong PIN: %s's lock refuses unlocks for %d s", q->tech, PIN_COOLDOWN_S);
        else
            REPLY(0, "that PIN does not open %s's lock (%d of %d)", q->tech, l->tries, PIN_TRIES);
        LOG(WHO, "EV=unlock tech=%s by_pid=%d result=REFUSED reason=pin-mismatch tries=%d cooldown=%s locks=%d",
            q->tech, pid, l->tries, l->cooldown_until > now ? "started" : "no", nlocks);
        return;
    }
    l->tries = 0;
    lock_t saved = locks[i];
    locks[i] = locks[nlocks - 1];
    nlocks--;
    int r = save_locks();
    if (r != EOK) {
        locks[nlocks++] = saved; /* keep the lock if the removal can't be stored */
        REPLY(0, "the removal could not be stored (errno %d); lock kept", r);
        LOG(WHO, "EV=unlock tech=%s by_pid=%d result=REFUSED reason=storage-error-%d locks=%d",
            q->tech, pid, r, nlocks);
        return;
    }
    char names[MAX_LOCKS * 16 + 8];
    lock_names(names, sizeof(names));
    if (nlocks == 0)
        REPLY(1, "lock of %s removed; no locks left", q->tech);
    else
        REPLY(1, "lock of %s removed; still locked by %s", q->tech, names);
    LOG(WHO, "EV=unlock tech=%s by_pid=%d result=OK locks=%d holders=%s", q->tech, pid, nlocks,
        names);
}

static void do_close(const hvl_req_t *q, pid_t pid, uid_t euid, hvl_reply_t *rep)
{
    hv_status_t s;
    char names[MAX_LOCKS * 16 + 8];
    lock_names(names, sizeof(names));
    if (nlocks > 0) {
        n_refused_locked++;
        REPLY(0, "%d lock(s) on (%s): power stays off", nlocks, names);
        rep->state = HV_OPEN;
        LOG(WHO, "EV=close_req from=%s uid=%d pid=%d why=\"%s\" locks=%d holders=%s result=REFUSED reason=locked",
            uid_name(euid), (int)euid, pid, q->why, nlocks, names);
        return;
    }
    int r = contactor(DCMD_HV_STATUS, &s);
    if (r != EOK) {
        REPLY(0, "contactor driver unavailable (errno %d)", r);
        LOG(WHO, "EV=close_req from=%s uid=%d pid=%d why=\"%s\" locks=0 result=REFUSED reason=driver-error-%d",
            uid_name(euid), (int)euid, pid, q->why, r);
        return;
    }
    rep->state = s.state;
    if (s.state == HV_CLOSED) {
        n_granted++;
        REPLY(1, "contactors already closed");
        LOG(WHO, "EV=close_req from=%s uid=%d pid=%d why=\"%s\" locks=0 result=GRANTED reason=already-closed",
            uid_name(euid), (int)euid, pid, q->why);
        return;
    }
    if (s.insulation < INSULATION_MIN) {
        n_refused_insulation++;
        REPLY(0, "insulation %d ohm/V is below %d: power stays off", s.insulation, INSULATION_MIN);
        LOG(WHO, "EV=close_req from=%s uid=%d pid=%d why=\"%s\" locks=0 insulation=%d result=REFUSED reason=insulation",
            uid_name(euid), (int)euid, pid, q->why, s.insulation);
        return;
    }
    r = contactor(DCMD_HV_CLOSE, &s);
    if (r != EOK || s.state != HV_CLOSED) {
        REPLY(0, "the contactor driver refused to close (errno %d)", r);
        LOG(WHO, "EV=close_req from=%s uid=%d pid=%d why=\"%s\" locks=0 result=REFUSED reason=driver-refused-%d",
            uid_name(euid), (int)euid, pid, q->why, r);
        return;
    }
    rep->state = s.state;
    n_granted++;
    REPLY(1, "no locks, insulation %d ohm/V: contactors closed", s.insulation);
    LOG(WHO, "EV=close_req from=%s uid=%d pid=%d why=\"%s\" locks=0 insulation=%d result=GRANTED contactors=CLOSED",
        uid_name(euid), (int)euid, pid, q->why, s.insulation);
}

static void do_status(hvl_reply_t *rep)
{
    hv_status_t s;
    char names[MAX_LOCKS * 16 + 8];
    lock_names(names, sizeof(names));
    int r = contactor(DCMD_HV_STATUS, &s);
    rep->state = r == EOK ? s.state : -1;
    REPLY(1, "locks=%d holders=%s contactors=%s insulation=%d", nlocks, names,
          r == EOK ? state_name(s.state) : "UNKNOWN", r == EOK ? s.insulation : -1);
}

static hvl_view_t view; /* replied from here, after the handler returns */

static void do_view(void)
{
    hv_status_t s;
    memset(&view, 0, sizeof(view));
    int r = contactor(DCMD_HV_STATUS, &s);
    view.driver_ok = r == EOK;
    view.state = r == EOK ? s.state : HV_OPEN;
    view.insulation = r == EOK ? s.insulation : -1;
    view.locks = nlocks;
    view.refused_locked = n_refused_locked;
    view.refused_insulation = n_refused_insulation;
    view.granted = n_granted;
    view.wrong_pins = n_wrong_pins;
    view.cooldown_refusals = n_cooldown;
    long long now = (long long)time(NULL);
    for (int i = 0; i < nlocks; i++) {
        snprintf(view.holder[i], sizeof(view.holder[i]), "%s", locks[i].tech);
        view.since[i] = (int32_t)locks[i].placed;
        view.cooldown_left[i] = locks[i].cooldown_until > now ? (int32_t)(locks[i].cooldown_until - now) : 0;
    }
    view.nevents = ev_count;
    for (int k = 0; k < ev_count; k++)
        view.ev[k] = events[(ev_next - 1 - k + NEVENTS) % NEVENTS];
}

static int l_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb)
{
    int st = iofunc_devctl_default(ctp, msg, ocb);
    if (st != _RESMGR_DEFAULT)
        return st;

    pid_t pid;
    uid_t euid;
    sender(ctp, &pid, &euid);
    if (msg->i.dcmd == DCMD_HVL_VIEW) { /* larger than the receive buffer: reply in two parts */
        do_view();
        memset(&msg->o, 0, sizeof(msg->o));
        msg->o.nbytes = sizeof(view);
        SETIOV(ctp->iov + 0, &msg->o, sizeof(msg->o));
        SETIOV(ctp->iov + 1, &view, sizeof(view));
        return _RESMGR_NPARTS(2);
    }
    if (msg->i.nbytes < sizeof(hvl_req_t)) {
        LOG(WHO, "EV=malformed pid=%d uid=%d(%s) nbytes=%u", pid, (int)euid, uid_name(euid),
            (unsigned)msg->i.nbytes);
        return EINVAL;
    }
    hvl_req_t q;
    memcpy(&q, _DEVCTL_DATA(msg->i), sizeof(q));
    q.tech[sizeof(q.tech) - 1] = '\0';
    q.pin[sizeof(q.pin) - 1] = '\0';
    q.why[sizeof(q.why) - 1] = '\0';
    for (char *p = q.why; *p; p++) /* keep log lines parseable */
        if (*p == '"' || *p == '\n')
            *p = '\'';

    hvl_reply_t rep;
    memset(&rep, 0, sizeof(rep));
    char what[40];
    switch (msg->i.dcmd) {
    case DCMD_HVL_LOCK:
        do_lock(&q, pid, euid, &rep);
        snprintf(what, sizeof(what), "place lock: %s", q.tech);
        add_event(euid, what, rep.granted ? "DONE" : "REFUSED", rep.reason);
        break;
    case DCMD_HVL_UNLOCK:
        do_unlock(&q, pid, euid, &rep);
        snprintf(what, sizeof(what), "remove lock: %s", q.tech);
        add_event(euid, what, rep.granted ? "DONE" : "REFUSED", rep.reason);
        break;
    case DCMD_HVL_REQ_CLOSE:
        do_close(&q, pid, euid, &rep);
        add_event(euid, q.why, rep.granted ? "GRANTED" : "REFUSED", rep.reason);
        break;
    case DCMD_HVL_STATUS:
        do_status(&rep);
        break;
    default:
        return ENOTTY;
    }
    rep.locks = nlocks;
    memset(&msg->o, 0, sizeof(msg->o));
    memcpy(_DEVCTL_DATA(msg->o), &rep, sizeof(rep));
    msg->o.nbytes = sizeof(rep);
    return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + sizeof(rep));
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    dispatch_t *dpp = dispatch_create();
    if (!dpp) {
        LOG(WHO, "EV=fatal dispatch_create errno=%d", errno);
        return 1;
    }
    resmgr_attr_t ra;
    memset(&ra, 0, sizeof(ra));
    ra.nparts_max = 2;
    ra.msg_max_size = 2048;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cfuncs, _RESMGR_IO_NFUNCS, &iofuncs);
    iofuncs.devctl = l_devctl;
    iofunc_attr_init(&a_lock, S_IFCHR | 0666, NULL, NULL);

    /* While still root: storage that only the lock service's user can read. */
    mkdir(LOCK_DIR, 0700);
    if (chown(LOCK_DIR, UID_LOCKD, GID_HV) != 0 && getuid() == 0)
        LOG(WHO, "EV=warning chown=%s errno=%d", LOCK_DIR, errno);

    /* Requests queue in our channel until the locks are loaded below. */
    if (resmgr_attach(dpp, &ra, PATH_LOCK, _FTYPE_ANY, 0, &cfuncs, &iofuncs, &a_lock) == -1) {
        LOG(WHO, "EV=fatal attach=%s errno=%d(%s)", PATH_LOCK, errno, strerror(errno));
        return 1;
    }
    if (setgid(GID_HV) != 0 || setuid(UID_LOCKD) != 0) {
        LOG(WHO, "EV=fatal setuid errno=%d(%s)", errno, strerror(errno));
        return 1;
    }

    load_locks();
    hv_status_t s;
    int r = ENOENT;
    for (int tries = 0; tries < 50; tries++) { /* the driver may still be starting */
        r = contactor(DCMD_HV_STATUS, &s);
        if (r == EOK)
            break;
        usleep(100000);
    }
    if (r != EOK) {
        LOG(WHO, "EV=fatal contactor-unreachable errno=%d(%s)", r, strerror(r));
        return 1;
    }
    if (nlocks > 0 && s.state != HV_OPEN)
        contactor(DCMD_HV_OPEN, &s);

    char names[MAX_LOCKS * 16 + 8];
    lock_names(names, sizeof(names));
    LOG(WHO, "EV=start pid=%d uid=%d restored_locks=%d holders=%s contactors=%s", getpid(),
        (int)getuid(), nlocks, names, state_name(s.state));
    /* The page shows a restart as an event of its own: after a crash, the
     * locks it found again and the state it left the contactors in. */
    char why[56];
    if (nlocks > 0)
        snprintf(why, sizeof(why), "%d lock(s) restored (%s); contactors %s", nlocks, names,
                 state_name(s.state));
    else
        snprintf(why, sizeof(why), "no locks; contactors %s", state_name(s.state));
    add_event(getuid(), "lock service started", "STARTED", why);

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    for (;;) {
        dispatch_context_t *c = dispatch_block(ctp);
        if (c == NULL)
            continue;
        ctp = c;
        dispatch_handler(ctp);
    }
}
