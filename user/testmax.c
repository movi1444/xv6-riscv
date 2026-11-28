#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

int
main(void)
{
    struct pinfo info[2];

    int n = getprocs(2, info);

    if (n < 0) {
        printf("getprocs failed\n");
        exit(1);
    }

    printf("Requested: 2\n");
    printf("Returned: %d\n", n);

    for (int i = 0; i < n; i++) {
        printf("PID: %d, NAME: %s\n", info[i].pid, info[i].name);
    }

    exit(0);
}