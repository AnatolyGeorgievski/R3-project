#ifndef PROC_H
#define PROC_H

/* Готовность опроса. GUI смотрит chat_flag и забирает chat_notes. */
enum {
	CHAT_FAIL  = 1,
	CHAT_EMPTY = 2,
	CHAT_READY = 4,
	CHAT_MINE  = 8,
	CHAT_FILE  = 16,
	CHAT_IMAGE = 32,
	CHAT_PICK  = 64,
	CHAT_SEND  = 128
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
	const char *auth; /* Authorization из mcp.json, живёт до join */
	const char *chat; /* имя чата в settings.json */
	const char *name; /* своё имя: флаг CHAT_MINE */
};

struct chat_res {
	char *name;
	char *uri;
	char *mime;
	struct chat_res *next;
};

extern volatile int chat_flag;
extern volatile int chat_seq;
extern struct chat_note *chat_notes;
extern struct chat_res *chat_resources;
extern char chat_pick[512];
extern char chat_status[160];
extern volatile int chat_status_seq;

void *project_thread(void *start);
void project_thread_stop(void);
void chat_dump(void);
/* Текст живёт только на время вызова. 0 — нить забрала строку. */
int chat_queue(const char *text);

#endif
