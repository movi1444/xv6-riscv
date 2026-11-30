#include "kernel/types.h"
#include "kernel/pinfo.h"
#include "user/user.h"

#define MAX_PROCS 64
#define AGING_LIMIT 800
#define TEST_MARGIN 30

static void
check(const char *name, int passed)
{
  printf("%s: %s\n", name, passed ? "PASS" : "FAIL");
}

static int
find_proc(int pid, struct pinfo *result)
{
  struct pinfo procs[MAX_PROCS];
  int n = getprocs(MAX_PROCS, procs);

  if (n < 0)
    return 0;

  for (int i = 0; i < n; i++)
    if (procs[i].pid == pid) {
      *result = procs[i];
      return 1;
    }

  return 0;
}

// Keep the current process running for a specified number of ticks.
static void
run_for_ticks(int duration)
{
  int start = uptime();
  while (uptime() - start < duration);
}

int
main(void)
{
  int child, result;
  struct pinfo info;

  printf("\n===== MLFQ AGING TESTS =====\n");

  child = fork();
  if (child < 0) {
    check("fork", 0);
    exit(1);
  }

  if (child == 0)
    while (1);

  check("fork", 1);

  // Initially, the child must be in Queue 3.
  result = find_proc(child, &info);
  check("child found in getprocs", result);

  if (!result) {
    kill(child);
    wait(0);
    exit(1);
  }

  printf("Initial: PID=%d Queue=%d Waiting=%d\n",
         info.pid, info.queue, info.waiting_ticks);

  check("child initially enters Queue 3", info.queue == 3);

  // Wait long enough for Queue 3 -> Queue 2.
  run_for_ticks(AGING_LIMIT + TEST_MARGIN);

  result = find_proc(child, &info);
  check("child found after first aging interval", result);

  if (!result) {
    kill(child);
    wait(0);
    exit(1);
  }

  printf("After first interval: Queue=%d Waiting=%d\n",
         info.queue, info.waiting_ticks);

  check("Queue 3 -> Queue 2", info.queue == 2);
  check("waiting counter reset after first promotion",
        info.waiting_ticks < 200);

  // Wait another interval for Queue 2 -> Queue 1.
  run_for_ticks(AGING_LIMIT + TEST_MARGIN);

  result = find_proc(child, &info);
  check("child found after second aging interval", result);

  if (!result) {
    kill(child);
    wait(0);
    exit(1);
  }

  printf("After second interval: Queue=%d Waiting=%d\n",
         info.queue, info.waiting_ticks);

  check("Queue 2 -> Queue 1", info.queue == 1);
  check("waiting counter reset after second promotion",
        info.waiting_ticks < 200);

  // Terminate the child and collect its exit status.
  check("kill child", kill(child) == 0);

  int waited = wait(0);
  check("wait for child", waited == child);

  printf("===== END OF AGING TESTS =====\n");

  exit(0);
}