#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

int
main(void)
{
    int p[2];
    pipe(p);

    int parent_pid = getpid();

    int pid1 = fork();

    if (pid1 < 0) {
        printf("fork failed\n");
        exit(1);
    }

    if (pid1 == 0) {
        close(p[1]);
        char c;
        read(p[0], &c, 1);
        close(p[0]);
        exit(0);
    }

    int pid2 = fork();

    if (pid2 < 0) {
        printf("fork failed\n");
        close(p[1]);
        wait(0);
        exit(1);
    }

    if (pid2 == 0) {
        close(p[1]);
        char c;
        read(p[0], &c, 1);
        close(p[0]);
        exit(0);
    }

    close(p[0]);

    struct pinfo info[64];
    int n = getprocs(64, info);

    if (n < 0) {
        printf("getprocs failed\n");
        close(p[1]);
        wait(0);
        wait(0);
        exit(1);
    }

    printf("Parent PID: %d\n", parent_pid);
    printf("Child 1 PID: %d\n", pid1);
    printf("Child 2 PID: %d\n", pid2);

    printf("\nPID\tPPID\tSTATE\tNAME\n");

    for (int i = 0; i < n; i++) {
        printf("%d\t%d\t%d\t%s\n",
               info[i].pid,
               info[i].ppid,
               info[i].state,
               info[i].name);
    }

    write(p[1], "x", 1);
    write(p[1], "x", 1);
    close(p[1]);

    wait(0);
    wait(0);

    exit(0);
}