#include "kernel/types.h"
#include "kernel/pinfo.h"
#include "user/user.h"

#define MAX_PROCS 64

static struct pinfo procs[MAX_PROCS];

static void
check(const char *name, int passed)
{
  printf("%s: %s\n", name, passed ? "PASS" : "FAIL");
}

static int
find_proc(int pid)
{
  int n = getprocs(MAX_PROCS, procs);

  if (n < 0)
    return -1;

  for (int i = 0; i < n; i++)
    if (procs[i].pid == pid)
      return i;

  return -1;
}

int
main(void)
{
  int pid = getpid();
  int index;

  printf("\n===== MLFQ BASIC TESTS =====\n");

  // Test 1: getprocs
  index = find_proc(pid);
  check("getprocs finds current process", index >= 0);

  if (index >= 0) {
    printf("PID=%d Queue=%d CBT=%d Confidence=%d\n",
           procs[index].pid,
           procs[index].queue,
           procs[index].burst_time,
           procs[index].confidence);

    check("default CBT is 2", procs[index].burst_time == 2);
    check("default confidence is 50", procs[index].confidence == 50);
  }

  // Test 2: setburst with valid parameters
  check("setburst(10, 70)", setburst(10, 70) == 0);

  index = find_proc(pid);

  if (index >= 0) {
    check("CBT updated to 10", procs[index].burst_time == 10);
    check("confidence updated to 70", procs[index].confidence == 70);
  } else
    check("read updated values", 0);

  // Test 3: invalid parameters
  check("rejects burst_time = 0", setburst(0, 50) == -1);
  check("rejects burst_time = -1", setburst(-1, 50) == -1);
  check("rejects confidence = -1", setburst(5, -1) == -1);
  check("rejects confidence = 101", setburst(5, 101) == -1);

  // Test 4: boundary values
  check("accepts confidence = 0", setburst(5, 0) == 0);
  check("accepts confidence = 100", setburst(5, 100) == 0);

  // Restore defaults
  setburst(2, 50);

  // Test 5: fork and default queue
  int child = fork();

  if (child < 0)
    check("fork", 0);
  else if (child == 0)
    while (1) {}
  else {
    check("fork", 1);

    index = find_proc(child);
    check("getprocs finds child", index >= 0);

    if (index >= 0) {
      printf("Child PID=%d Queue=%d CBT=%d\n",
             procs[index].pid,
             procs[index].queue,
             procs[index].burst_time);

      check("new child enters Queue 3",
            procs[index].queue == 3);

      check("child default CBT is 2",
            procs[index].burst_time == 2);
    }

    kill(child);
    wait(0);
  }

  printf("===== END OF BASIC TESTS =====\n");

  exit(0);
}