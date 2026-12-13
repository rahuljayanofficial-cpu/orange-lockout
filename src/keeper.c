/*
 * keeper.c - starts the contactor driver, the lock service and the tablet
 * service, and restarts
 * whichever dies. Each child's output goes to <logdir>/<name>.log and its pid
 * to <logdir>/<name>.pid.
 *
 *   keeper <bindir> <logdir>
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "hv.h"

#define WHO "keeper"

static const char *bindir, *logdir;
static pid_t pid_contactor, pid_lockd, pid_tablet;
static volatile sig_atomic_t stopping;

static void on_term(int sig)
{
    (void)sig;
    stopping = 1;
}

static pid_t start(const char *name)
{
    char exe[256], log[256], pidf[256];
    snprintf(exe, sizeof(exe), "%s/%s", bindir, name);
    snprintf(log, sizeof(log), "%s/%s.log", logdir, name);
    snprintf(pidf, sizeof(pidf), "%s/%s.pid", logdir, name);
    pid_t pid = fork();
    if (pid == 0) {
        int fd = open(log, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (fd >= 0) {
            dup2(fd, 1);
            dup2(fd, 2);
            close(fd);
        }
        execl(exe, name, (char *)NULL);
        _exit(127);
    }
    if (pid > 0) {
        FILE *f = fopen(pidf, "w");
        if (f) {
            fprintf(f, "%d\n", pid);
            fclose(f);
        }
        LOG(WHO, "EV=started child=%s pid=%d", name, pid);
    } else {
        LOG(WHO, "EV=fork_failed child=%s errno=%d(%s)", name, errno, strerror(errno));
    }
    return pid;
}

static void wait_for(const char *path)
{
    struct stat st;
    for (int i = 0; i < 100 && stat(path, &st) != 0; i++)
        usleep(50000);
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: keeper <bindir> <logdir>\n");
        return 2;
    }
    bindir = argv[1];
    logdir = argv[2];
    setvbuf(stdout, NULL, _IOLBF, 0);
    mkdir(logdir, 0755);
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);

    pid_contactor = start("contactor");
    wait_for(PATH_STATUS); /* anyone may stat this one; the command path refuses all but the lock service */
    pid_lockd = start("lockd");
    pid_tablet = start("tablet");

    while (!stopping) {
        int st;
        pid_t p = waitpid(-1, &st, 0);
        if (p < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        const char *name = p == pid_lockd ? "lockd" : p == pid_contactor ? "contactor" : p == pid_tablet ? "tablet" : "other";
        if (WIFSIGNALED(st))
            LOG(WHO, "EV=died child=%s pid=%d signal=%d", name, p, WTERMSIG(st));
        else
            LOG(WHO, "EV=died child=%s pid=%d exit=%d", name, p, WEXITSTATUS(st));
        if (stopping)
            break;
        usleep(300000); /* small pause so a crash loop cannot spin */
        if (p == pid_contactor) {
            pid_contactor = start("contactor");
            wait_for(PATH_STATUS); /* anyone may stat this one; the command path refuses all but the lock service */
        } else if (p == pid_lockd) {
            pid_lockd = start("lockd");
        } else if (p == pid_tablet) {
            pid_tablet = start("tablet");
        }
    }
    LOG(WHO, "EV=stopping");
    if (pid_lockd > 0)
        kill(pid_lockd, SIGTERM);
    if (pid_tablet > 0)
        kill(pid_tablet, SIGTERM);
    if (pid_contactor > 0)
        kill(pid_contactor, SIGTERM);
    return 0;
}
