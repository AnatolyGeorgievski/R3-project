/* Путь к config.json этой службы. Каталоги не обходятся: файл задаёт -c. */
#ifndef PROJECT_CONFIG_H
#define PROJECT_CONFIG_H

#include <stdio.h>
#include <string.h>

static inline const char *
project_config_file(char *buf, size_t n, const char *given)
{
	FILE *fp;
	size_t len, i;

	if (given && given[0])
		return given;
	if (!buf || n < 2)
		return NULL;
	fp = fopen("/proc/self/cmdline", "rb");
	if (!fp)
		return NULL;
	len = fread(buf, 1, n - 1, fp);
	fclose(fp);
	if (!len)
		return NULL;
	buf[len] = 0;
	for (i = 0; i < len; ) {
		char *tok = buf + i;
		size_t tlen = strlen(tok);

		if ((!strcmp(tok, "-c") || !strcmp(tok, "--config")) && i + tlen + 1 < len)
			return tok + tlen + 1;
		i += tlen + 1;
	}
	return NULL;
}

#endif
