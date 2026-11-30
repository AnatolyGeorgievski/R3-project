/* Заглушки сервера project. В netd этих символов нет: там react, init и ntp.
 * Здесь они есть, чтобы каркас собрался, и ничего по проводу не поднимают.
 */
#include <stdio.h>

void r3_react_start(const char *ifname, const char *mcp_port)
{
	(void)ifname;
	(void)mcp_port;
}

void r3_react_stop(void) {}

int r3_react_is_running(void) { return 0; }

int applet_init(int argc, char **argv)
{
	(void)argc;
	(void)argv;
	fprintf(stderr, "project: init not available\n");
	return -1;
}

int applet_install(int argc, char **argv)
{
	(void)argc;
	(void)argv;
	fprintf(stderr, "project: install not available\n");
	return -1;
}

int applet_netlink(int argc, char **argv)
{
	(void)argc;
	(void)argv;
	fprintf(stderr, "project: use mcp or applet name (coord/dtree/…)\n");
	return -1;
}

int applet_probe(int argc, char **argv)
{
	(void)argc;
	(void)argv;
	printf("probe:\n  profile: project\n  status: ok\n");
	return 0;
}

void ntp_daemon_start(const char *host)
{
	(void)host;
}
