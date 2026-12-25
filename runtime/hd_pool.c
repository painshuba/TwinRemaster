/* The remastered picture's own helper threads: workers.c again under other names, as its pool serves one caller. */
#define workers_run hd_workers_run
#define workers_threads hd_workers_threads
#define workers_set_threads hd_workers_set_threads
#include "workers.c"
