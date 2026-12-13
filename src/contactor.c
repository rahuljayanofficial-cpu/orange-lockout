/*
 * contactor.c - simulated high-voltage contactor driver, a QNX resource manager.
 *
 *   /dev/hv/contactor   commands. Opened only by the lock service's user, and by
 *                       one process at a time (the controller). Every command's
 *                       sender is read from the kernel and must be that controller.
 *   /dev/hv/status      read-only text status for anyone ("cat /dev/hv/status").
 *   /dev/hv/insulation  simulation knob for the test bench (root only):
 *                       "echo 300 > /dev/hv/insulation" sets the insulation reading.
 *
 * The relays power up OPEN. When the controller dies, the kernel closes its
 * connection; the driver then holds the contactors as they are and refuses every
 * command until a new lock service connects. Nobody else can ever close them.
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

static iofunc_attr_t a_contactor, a_status, a_insul;
static resmgr_connect_funcs_t cfuncs;
static resmgr_io_funcs_t iofuncs;

static int state = HV_OPEN;      /* relays de-energized at power-up */
static int insulation = 650;     /* simulated insulation reading, ohm/V */
static pid_t controller_pid = 0; /* lock service connection, 0 if none */

#define WHO "contactor"

/* The sender's pid and effective uid, as the kernel reports them. */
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

static int c_open(resmgr_context_t *ctp, io_open_t *msg, RESMGR_HANDLE_T *handle, void *extra)
{
    pid_t pid;
    uid_t euid;
    sender(ctp, &pid, &euid);

    if (handle == &a_contactor) {
        if (euid != UID_LOCKD) {
            LOG(WHO, "EV=open_refused path=%s pid=%d uid=%d(%s) reason=only-the-lock-service",
                PATH_CONTACTOR, pid, (int)euid, uid_name(euid));
            return EACCES;
        }
        if (a_contactor.count > 0) {
            LOG(WHO, "EV=open_refused path=%s pid=%d uid=%d(%s) reason=controller-already-connected(pid=%d)",
                PATH_CONTACTOR, pid, (int)euid, uid_name(euid), controller_pid);
            return EBUSY;
        }
    }
    int r = iofunc_open_default(ctp, msg, handle, extra);
    if (r != EOK) {
        LOG(WHO, "EV=open_refused pid=%d uid=%d(%s) errno=%d(%s)", pid, (int)euid,
            uid_name(euid), r, strerror(r));
        return r;
    }
    if (handle == &a_contactor) {
        controller_pid = pid;
        LOG(WHO, "EV=controller_connected pid=%d uid=%d(%s) contactors=%s", pid, (int)euid,
            uid_name(euid), state_name(state));
    }
    return EOK;
}

static int c_close_ocb(resmgr_context_t *ctp, void *reserved, RESMGR_OCB_T *ocb)
{
    iofunc_attr_t *a = ocb->attr;
    int r = iofunc_close_ocb_default(ctp, reserved, ocb);
    if (a == &a_contactor && a_contactor.count == 0) {
        LOG(WHO, "EV=controller_lost pid=%d contactors=%s held; commands refused until a lock service connects",
            controller_pid, state_name(state));
        controller_pid = 0;
    }
    return r;
}

static int c_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb)
{
    int st = iofunc_devctl_default(ctp, msg, ocb);
    if (st != _RESMGR_DEFAULT)
        return st;
    if (ocb->attr != &a_contactor)
        return ENOTTY;

    pid_t pid;
    uid_t euid;
    sender(ctp, &pid, &euid);
    const char *cmd = msg->i.dcmd == DCMD_HV_OPEN    ? "OPEN"
                      : msg->i.dcmd == DCMD_HV_CLOSE ? "CLOSE"
                      : msg->i.dcmd == DCMD_HV_STATUS ? "STATUS"
                                                      : "UNKNOWN";
    if (euid != UID_LOCKD || pid != controller_pid) {
        LOG(WHO, "EV=command_refused cmd=%s pid=%d uid=%d(%s) reason=not-the-controller", cmd, pid,
            (int)euid, uid_name(euid));
        return EPERM;
    }

    switch (msg->i.dcmd) {
    case DCMD_HV_OPEN:
        if (state != HV_OPEN) {
            state = HV_OPEN;
            LOG(WHO, "EV=state from=CLOSED to=OPEN by_pid=%d", pid);
        }
        break;
    case DCMD_HV_CLOSE:
        /* The driver's own interlock, independent of the lock service. */
        if (insulation < INSULATION_MIN) {
            LOG(WHO, "EV=command_refused cmd=CLOSE pid=%d reason=insulation-%d-below-%d", pid,
                insulation, INSULATION_MIN);
            return EAGAIN;
        }
        if (state != HV_CLOSED) {
            state = HV_CLOSED;
            LOG(WHO, "EV=state from=OPEN to=CLOSED by_pid=%d precharge=done insulation=%d", pid,
                insulation);
        }
        break;
    case DCMD_HV_STATUS:
        break;
    default:
        return ENOTTY;
    }

    hv_status_t s = { state, insulation, controller_pid };
    memset(&msg->o, 0, sizeof(msg->o));
    memcpy(_DEVCTL_DATA(msg->o), &s, sizeof(s));
    msg->o.nbytes = sizeof(s);
    return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + sizeof(s));
}

static int c_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    static char buf[160];
    int st = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (st != EOK)
        return st;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE)
        return ENOSYS;
    if (ocb->attr != &a_status)
        return ENOSYS;

    int n = snprintf(buf, sizeof(buf), "contactors=%s insulation=%d controller_pid=%d\n",
                     state_name(state), insulation, controller_pid);
    off_t off = ocb->offset;
    if (off >= n) {
        _IO_SET_READ_NBYTES(ctp, 0);
        return _RESMGR_NPARTS(0);
    }
    size_t len = (size_t)(n - off);
    size_t want = _IO_READ_GET_NBYTES(msg);
    if (len > want)
        len = want;
    ocb->offset += len;
    _IO_SET_READ_NBYTES(ctp, len);
    SETIOV(ctp->iov, buf + off, len);
    return _RESMGR_NPARTS(1);
}

static int c_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb)
{
    int st = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (st != EOK)
        return st;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE)
        return ENOSYS;
    if (ocb->attr != &a_insul)
        return ENOSYS;

    size_t nbytes = _IO_WRITE_GET_NBYTES(msg);
    char buf[32];
    size_t n = nbytes < sizeof(buf) - 1 ? nbytes : sizeof(buf) - 1;
    if (resmgr_msgget(ctp, buf, n, sizeof(msg->i)) < 0)
        return errno;
    buf[n] = '\0';
    char *end;
    long v = strtol(buf, &end, 10);
    if (end == buf || v <= 0 || v > 100000)
        return EINVAL;
    LOG(WHO, "EV=insulation_reading from=%d to=%ld (simulation)", insulation, v);
    insulation = (int)v;
    _IO_SET_WRITE_NBYTES(ctp, nbytes);
    return EOK;
}

static void attach(dispatch_t *dpp, resmgr_attr_t *ra, const char *path, iofunc_attr_t *attr)
{
    if (resmgr_attach(dpp, ra, path, _FTYPE_ANY, 0, &cfuncs, &iofuncs, attr) == -1) {
        LOG(WHO, "EV=fatal attach=%s errno=%d(%s)", path, errno, strerror(errno));
        exit(1);
    }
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
    ra.nparts_max = 1;
    ra.msg_max_size = 2048;

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cfuncs, _RESMGR_IO_NFUNCS, &iofuncs);
    cfuncs.open = c_open;
    iofuncs.devctl = c_devctl;
    iofuncs.read = c_read;
    iofuncs.write = c_write;
    iofuncs.close_ocb = c_close_ocb;

    iofunc_attr_init(&a_contactor, S_IFCHR | 0600, NULL, NULL);
    a_contactor.uid = UID_LOCKD;
    a_contactor.gid = GID_HV;
    iofunc_attr_init(&a_status, S_IFCHR | 0444, NULL, NULL);
    iofunc_attr_init(&a_insul, S_IFCHR | 0600, NULL, NULL); /* owner root */

    attach(dpp, &ra, PATH_CONTACTOR, &a_contactor);
    attach(dpp, &ra, PATH_STATUS, &a_status);
    attach(dpp, &ra, PATH_INSULATION, &a_insul);

    /* Paths are registered; drop root and run as the driver's own user. */
    if (setgid(GID_HV) != 0 || setuid(UID_CONTACTOR) != 0) {
        LOG(WHO, "EV=fatal setuid errno=%d(%s)", errno, strerror(errno));
        return 1;
    }
    LOG(WHO, "EV=start pid=%d uid=%d contactors=%s insulation=%d", getpid(), (int)getuid(),
        state_name(state), insulation);

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    for (;;) {
        dispatch_context_t *c = dispatch_block(ctp);
        if (c == NULL)
            continue;
        ctp = c;
        dispatch_handler(ctp);
    }
}
