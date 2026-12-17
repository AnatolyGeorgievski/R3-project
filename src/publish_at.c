/* Эксперимент в R3-project. В glib.h и r3_file.c не входит.
 * Случай: запись плиты RAGB. Второй случай — sidecar .sig тем же путём.
 * В библиотеку — когда наберётся много независимых применений.
 *
 * Каталог — dirfd. Данные — безымянный inode O_TMPFILE без O_EXCL.
 * Имя: linkat(fd, "", dirfd, .имя.staged, AT_EMPTY_PATH).
 * Подмена: renameat2 в том же dirfd, флаг 0. Потом fsync каталога.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int tmpfile_at(int dirfd)
{
	return openat(dirfd, ".", O_TMPFILE | O_RDWR, 0644);
}

int publish_at(int fd, int dirfd, const char *name)
{
	char staged[256];
	int rc;

	if (fd < 0 || dirfd < 0 || !name || !name[0] || name[0] == '/')
		return -1;
	if (fsync(fd) < 0) {
		close(fd);
		return -1;
	}
	if (snprintf(staged, sizeof staged, ".%s.staged", name) >= (int)sizeof staged) {
		close(fd);
		return -1;
	}
	unlinkat(dirfd, staged, 0);
	if (linkat(fd, "", dirfd, staged, AT_EMPTY_PATH) < 0) {
		close(fd);
		return -1;
	}
	close(fd);
	rc = renameat2(dirfd, staged, dirfd, name, 0);
	if (rc < 0)
		unlinkat(dirfd, staged, 0);
	fsync(dirfd);
	return rc;
}
