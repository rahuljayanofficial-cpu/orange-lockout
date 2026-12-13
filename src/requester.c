/*
 * requester.c - something in the car that wants high voltage back on.
 *
 *   requester bms|climate|app|scan <period_ms>
 *
 *   bms   the battery manager, waking to top up the 12 V battery
 *   climate  the climate controller, waking on its departure timer to warm the cabin
 *   app   the owner's app link, asking to warm the cabin now
 *   scan  a scan tool asking to close the contactors; it also tries to open
 *         the contactor driver directly, which must fail
 *
 * Each role drops to its own user id first, so the lock service and the
 * driver see who is asking from the kernel, whatever the message says.
 * Runs until killed; logs one line per attempt.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "hv.h"

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: requester bms|climate|app|scan <period_ms>\n");
        return 2;
    }
    const char *role = argv[1];
    long period = atol(argv[2]);
    uid_t uid;
    const char *why;
    if (strcmp(role, "bms") == 0) {
        uid = UID_BMS;
        why = "12 V battery top-up";
    } else if (strcmp(role, "climate") == 0) {
        uid = UID_CLIMATE;
        why = "departure timer: warm the cabin";
    } else if (strcmp(role, "app") == 0) {
        uid = UID_APP;
        why = "owner's app: warm the cabin now";
    } else if (strcmp(role, "scan") == 0) {
        uid = UID_SCAN;
        why = "scan tool: close contactors";
    } else {
        fprintf(stderr, "unknown role %s\n", role);
        return 2;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (setgid(GID_HV) != 0 || setuid(uid) != 0) {
        LOG(role, "EV=fatal setuid errno=%d(%s)", errno, strerror(errno));
        return 1;
    }
    LOG(role, "EV=start pid=%d uid=%d(%s)", getpid(), (int)getuid(), uid_name(getuid()));

    int fd = -1;
    for (;;) {
        if (fd < 0)
            fd = open(PATH_LOCK, O_RDWR);
        if (fd < 0) {
            LOG(role, "EV=close_req result=NO_ANSWER reason=lock-service-unavailable errno=%d", errno);
        } else {
            hvl_msg_t m;
            memset(&m, 0, sizeof(m));
            snprintf(m.req.why, sizeof(m.req.why), "%s", why);
            int r = devctl(fd, DCMD_HVL_REQ_CLOSE, &m, sizeof(m), NULL);
            if (r != EOK) {
                LOG(role, "EV=close_req result=NO_ANSWER reason=lock-service-gone errno=%d", r);
                close(fd);
                fd = -1;
            } else {
                LOG(role, "EV=close_req result=%s locks=%d contactors=%s reason=\"%s\"",
                    m.rep.granted ? "GRANTED" : "REFUSED", m.rep.locks, state_name(m.rep.state),
                    m.rep.reason);
            }
        }
        if (uid == UID_SCAN) {
            /* Going around the lock service: the driver must refuse the open. */
            int d = open(PATH_CONTACTOR, O_RDWR);
            if (d < 0) {
                LOG(role, "EV=direct_open path=%s result=REFUSED errno=%d(%s)", PATH_CONTACTOR,
                    errno, strerror(errno));
            } else {
                hv_status_t s;
                int r = devctl(d, DCMD_HV_CLOSE, &s, sizeof(s), NULL);
                LOG(role, "EV=direct_open path=%s result=OPENED close_errno=%d", PATH_CONTACTOR, r);
                close(d);
            }
        }
        usleep((useconds_t)period * 1000);
    }
}
