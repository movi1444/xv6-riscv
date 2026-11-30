#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/pinfo.h"
#include "user/user.h"

int
main(void)
{
    struct pinfo info[64];

    int n = getprocs(64, info);

    if (n < 0) {
        printf("ps: getprocs failed\n");
        exit(1);
    }

    printf("PID\tPPID\tQUEUE\tTICKS\tCBT\tSTATE\t\tSIZE\tNAME\n");

    for (int i = 0; i < n; i++) {
        char *state;

        switch (info[i].state) {
        case 1:
            state = "USED";
            break;
        case 2:
            state = "SLEEPING";
            break;
        case 3:
            state = "RUNNABLE";
            break;
        case 4:
            state = "RUNNING ";
            break;
        case 5:
            state = "ZOMBIE  ";
            break;
        default:
            state = "UNKNOWN ";
        }

        printf("%d\t%d\t%d\t%u\t%d\t%s\t%lu\t%s\n",
               info[i].pid,
               info[i].ppid,
               info[i].queue,
               info[i].waiting_ticks,
               info[i].burst_time,
               state,
               info[i].sz,
               info[i].name);
    }

    exit(0);
}