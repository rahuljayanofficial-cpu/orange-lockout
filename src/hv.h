/*
 * hv.h - shared definitions for Orange Lockout.
 *
 * Every process runs under its own user id. The contactor driver accepts
 * commands only from the lock service's user, and both servers read the
 * sender's identity from the kernel (iofunc_client_info_ext), never from
 * the message itself.
 */
#ifndef HV_H
#define HV_H

#include <devctl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>
#include <time.h>

/* Separate users, one per process role. */
#define GID_HV        3000
#define UID_CONTACTOR 3001  /* contactor driver (simulated relays)        */
#define UID_LOCKD     3002  /* lock service: the only user allowed to drive the contactors */
#define UID_BMS       3003  /* battery manager (12 V top-up wake-ups)      */
#define UID_APP       3004  /* owner's app link (cabin warming)            */
#define UID_SCAN      3005  /* scan tool                                  */
#define UID_TABLET    3006  /* technicians' tablet service                */

#define PATH_CONTACTOR  "/dev/hv/contactor"   /* commands, lock service only   */
#define PATH_STATUS     "/dev/hv/status"      /* read-only text status         */
#define PATH_INSULATION "/dev/hv/insulation"  /* simulation knob, root only    */
#define PATH_LOCK       "/dev/hv/lock"        /* lock service requests         */

#define INSULATION_MIN 500  /* ohm per volt: below this, never close */
#define MAX_LOCKS      8

enum { HV_OPEN = 0, HV_CLOSED = 1 };

/* Contactor driver commands (lock service -> driver). */
typedef struct {
    int32_t state;          /* HV_OPEN or HV_CLOSED              */
    int32_t insulation;     /* simulated reading, ohm per volt    */
    int32_t controller_pid; /* lock service pid, 0 if none        */
} hv_status_t;

#define DCMD_HV_OPEN   __DIOF(_DCMD_MISC, 0x41, hv_status_t)
#define DCMD_HV_CLOSE  __DIOF(_DCMD_MISC, 0x42, hv_status_t)
#define DCMD_HV_STATUS __DIOF(_DCMD_MISC, 0x43, hv_status_t)

/* Lock service requests (tablet and requesters -> lock service). */
typedef struct {
    char tech[16];  /* technician name                       */
    char pin[16];   /* technician PIN (lock and unlock only) */
    char why[48];   /* requester's own words; never used as identity */
} hvl_req_t;

typedef struct {
    int32_t granted;  /* 1 granted or done, 0 refused     */
    int32_t locks;    /* locks held after this request    */
    int32_t state;    /* contactor state after it         */
    char reason[100];
} hvl_reply_t;

typedef union {
    hvl_req_t req;
    hvl_reply_t rep;
} hvl_msg_t;

#define DCMD_HVL_LOCK      __DIOTF(_DCMD_MISC, 0x51, hvl_msg_t)
#define DCMD_HVL_UNLOCK    __DIOTF(_DCMD_MISC, 0x52, hvl_msg_t)
#define DCMD_HVL_REQ_CLOSE __DIOTF(_DCMD_MISC, 0x53, hvl_msg_t)
#define DCMD_HVL_STATUS    __DIOTF(_DCMD_MISC, 0x54, hvl_msg_t)

static inline const char *uid_name(uid_t u)
{
    switch (u) {
    case 0:             return "root";
    case UID_CONTACTOR: return "contactor";
    case UID_LOCKD:     return "lock-service";
    case UID_BMS:       return "battery-manager";
    case UID_APP:       return "owners-app";
    case UID_SCAN:      return "scan-tool";
    case UID_TABLET:    return "tablet";
    default:            return "unknown";
    }
}

static inline const char *state_name(int s)
{
    return s == HV_CLOSED ? "CLOSED" : "OPEN";
}

/* One log line per event: "<epoch.ms> <who> EV=<event> key=value ...". */
#define LOG(who, fmt, ...)                                                     \
    do {                                                                       \
        struct timespec ts_;                                                   \
        clock_gettime(CLOCK_REALTIME, &ts_);                                   \
        printf("%lld.%03ld %s " fmt "\n", (long long)ts_.tv_sec,               \
               ts_.tv_nsec / 1000000L, who, ##__VA_ARGS__);                    \
        fflush(stdout);                                                        \
    } while (0)

#endif
