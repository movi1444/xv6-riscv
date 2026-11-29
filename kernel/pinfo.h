#ifndef PINFO_H
#define PINFO_H
#include "types.h"

struct pinfo {
    int pid;
    int ppid;
    int state;
    uint64 sz;
    char name[16];
    int queue;
    uint waiting_ticks;
    int burst_time;
    int confidence;
};

#endif