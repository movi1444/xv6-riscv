#include "kernel/types.h"
#include "user/user.h"

#define TEST_TICKS 100

int
main(void)
{
  int nice_values[3] = {0, 5, 10};
  int pids[3];
  int created = 0;
  int sync_pipe[2];

  if (pipe(sync_pipe) < 0) {
    printf("pipe failed\n");
    exit(1);
  }

  for (int i = 0; i < 3; i++) {
    int pid = fork();

    if (pid < 0) {
      printf("fork failed\n");
      break;
    }

    if (pid == 0) {
      int deadline;
      volatile uint counter = 0;

      close(sync_pipe[1]);

      // wait for the parent to set nice and send the common deadline
      if (read(sync_pipe[0], &deadline, sizeof(deadline)) != sizeof(deadline))
        exit(1);

      close(sync_pipe[0]);

      // count only until the shared deadline
      while (uptime() < deadline) {
        for (int k = 0; k < 1000; k++)
          counter++;
      }

      printf("PID=%d nice=%d counter=%d\n",
             getpid(), nice_values[i], (int)counter);

      exit(0);
    }

    pids[i] = pid;
    created++;
  }

  close(sync_pipe[0]);

  // set every child's nice before anyone starts running
  for (int i = 0; i < created; i++) {
    if (setnice(pids[i], nice_values[i]) < 0)
      printf("setnice failed for pid %d\n", pids[i]);
  }

  // one common deadline for all children
  int deadline = uptime() + TEST_TICKS;

  for (int i = 0; i < created; i++)
    write(sync_pipe[1], &deadline, sizeof(deadline));

  close(sync_pipe[1]);

  for (int i = 0; i < created; i++)
    wait(0);

  exit(0);
}