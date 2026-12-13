/*
 * hvtech.c - the technicians' tablet service, command-line form.
 *
 *   hvtech [-u uid] lock|unlock <name> <pin>
 *   hvtech [-u uid] status
 *
 * Runs as the tablet service's user. "-u" (root only) runs it as another
 * user instead, to show that the lock service refuses lock changes that
 * do not come from the tablet service.
 * Exit status: 0 granted, 1 refused, 2 usage or connection error.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "hv.h"

int main(int argc, char **argv)
{
    uid_t uid = UID_TABLET;
    int a = 1;
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc > 2 && strcmp(argv[1], "-u") == 0) {
        uid = (uid_t)atoi(argv[2]);
        a = 3;
    }
    if (argc - a < 1) {
        fprintf(stderr, "usage: hvtech [-u uid] lock|unlock <name> <pin> | status | note <text>\n");
        return 2;
    }
    const char *op = argv[a];
    if (strcmp(op, "note") == 0) { /* a timestamped line for the scenario log */
        char text[256] = "";
        for (int i = a + 1; i < argc; i++) {
            strncat(text, argv[i], sizeof(text) - strlen(text) - 2);
            strcat(text, " ");
        }
        LOG("scenario", "%s", text);
        return 0;
    }
    int dcmd;
    if (strcmp(op, "lock") == 0)
        dcmd = DCMD_HVL_LOCK;
    else if (strcmp(op, "unlock") == 0)
        dcmd = DCMD_HVL_UNLOCK;
    else if (strcmp(op, "status") == 0)
        dcmd = DCMD_HVL_STATUS;
    else {
        fprintf(stderr, "unknown operation %s\n", op);
        return 2;
    }
    hvl_msg_t m;
    memset(&m, 0, sizeof(m));
    if (dcmd != DCMD_HVL_STATUS) {
        if (argc - a != 3) {
            fprintf(stderr, "usage: hvtech [-u uid] %s <name> <pin>\n", op);
            return 2;
        }
        snprintf(m.req.tech, sizeof(m.req.tech), "%s", argv[a + 1]);
        snprintf(m.req.pin, sizeof(m.req.pin), "%s", argv[a + 2]);
    }
    if (setgid(GID_HV) != 0 || setuid(uid) != 0) {
        fprintf(stderr, "hvtech: setuid(%d): %s\n", (int)uid, strerror(errno));
        return 2;
    }
    const char *tech = dcmd == DCMD_HVL_STATUS ? "-" : argv[a + 1];
    int fd = open(PATH_LOCK, O_RDWR);
    if (fd < 0) {
        LOG("tablet", "EV=%s tech=%s uid=%d(%s) result=NO_ANSWER errno=%d(%s)", op, tech, (int)uid,
            uid_name(uid), errno, strerror(errno));
        return 2;
    }
    int r = devctl(fd, dcmd, &m, sizeof(m), NULL);
    close(fd);
    if (r != EOK) {
        LOG("tablet", "EV=%s tech=%s uid=%d(%s) result=NO_ANSWER errno=%d(%s)", op, tech, (int)uid,
            uid_name(uid), r, strerror(r));
        return 2;
    }
    LOG("tablet", "EV=%s tech=%s uid=%d(%s) result=%s reason=\"%s\"", op, tech, (int)uid,
        uid_name(uid), m.rep.granted ? "DONE" : "REFUSED", m.rep.reason);
    return m.rep.granted ? 0 : 1;
}
