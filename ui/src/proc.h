#ifndef PROC_H
#define PROC_H

/* Готовность опроса. GUI смотрит chat_flag и забирает chat_notes. */
enum {
	CHAT_FAIL  = 1,
	CHAT_EMPTY = 2,
	CHAT_READY = 4,
	CHAT_MINE  = 8,
	CHAT_FILE  = 16,
	CHAT_IMAGE = 32
};

struct chat_note {
	char *from;
	char *when;
	char *text;
	int flags;
	struct chat_note *next;
};

typedef struct ProcStart ProcStart;
struct ProcStart {
	const char *url;  /* строка в тексте mcp.json, живёт до join */
	const char *chat; /* имя чата в settings.json */
	const char *name; /* своё имя: флаг CHAT_MINE */
};

extern volatile int chat_flag;
extern struct chat_note *chat_notes;

void *project_thread(void *start);
void project_thread_stop(void);
void chat_dump(void);

#endif
