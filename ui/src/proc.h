#ifndef PROC_H
#define PROC_H

#include "hall.h"

typedef struct ProcStart ProcStart;
struct ProcStart {
    Hall *hall;
    const char *url; /* строка в тексте mcp.json, живёт до join */
};

void *project_thread(void *start);
void project_thread_stop(void);

#endif
