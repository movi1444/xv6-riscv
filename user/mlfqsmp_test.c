#include "kernel/types.h"
#include "user/user.h"

#define CHILD_COUNT 8
#define RUN_TICKS 2200

static void
check(const char *name, int passed)
{
  printf("%s: %s\n", name, passed ? "PASS" : "FAIL");
}

static void
run_for_ticks(int duration)
{
  int start = uptime();
  while (uptime() - start < duration);
}

int
main(void)
{
  int fd[2];
  int children[CHILD_COUNT];
  int completed[CHILD_COUNT];
  int passed = 1;
  char marker;
  int i;

  printf("\n===== MLFQ MULTI-CPU TEST =====\n");

  for (i = 0; i < CHILD_COUNT; i++)
    completed[i] = 0;

  if (pipe(fd) < 0) {
    check("create pipe", 0);
    exit(1);
  }

  check("create pipe", 1);

  // Create eight CPU-bound child processes.
  for (i = 0; i < CHILD_COUNT; i++) {
    int pid = fork();

    if (pid < 0) {
      check("fork children", 0);
      passed = 0;
      break;
    }

    if (pid == 0) {
      close(fd[0]);

      // Each child remains runnable and consumes CPU time.
      run_for_ticks(RUN_TICKS);

      marker = 'A' + i;

      if (write(fd[1], &marker, 1) != 1)
        exit(1);

      close(fd[1]);
      exit(0);
    }

    children[i] = pid;
  }

  close(fd[1]);

  if (!passed) {
    for (int j = 0; j < i; j++)
      kill(children[j]);

    for (int j = 0; j < i; j++)
      wait(0);

    close(fd[0]);
    exit(1);
  }

  check("created eight children", 1);

  // Wait for every child to terminate.
  for (i = 0; i < CHILD_COUNT; i++) {
    int pid = wait(0);
    int found = 0;

    for (int j = 0; j < CHILD_COUNT; j++) {
      if (children[j] == pid) {
        found = 1;
        break;
      }
    }

    if (pid < 0 || !found)
      passed = 0;
  }

  check("all children terminated", passed);

  // Read completion markers.
  int count = 0;

  while (count < CHILD_COUNT) {
    int n = read(fd[0], &marker, 1);

    if (n != 1)
      break;

    if (marker < 'A' || marker >= 'A' + CHILD_COUNT) {
      passed = 0;
      continue;
    }

    int index = marker - 'A';

    if (completed[index])
      passed = 0;
    else
      completed[index] = 1;

    count++;
  }

  close(fd[0]);

  check("received all completion markers",
        count == CHILD_COUNT);

  for (i = 0; i < CHILD_COUNT; i++) {
    if (!completed[i])
      passed = 0;
  }

  check("every child executed successfully", passed);

  printf("\n===== MULTI-CPU RESULT =====\n");

  if (passed)
    printf("MLFQ MULTI-CPU TEST PASSED!\n");
  else
    printf("MLFQ MULTI-CPU TEST FAILED!\n");

  exit(0);
}