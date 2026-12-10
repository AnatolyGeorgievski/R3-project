# R3-project — сервер MCP. Каркас берётся из R3-net, библиотека из R3-lib.
# Поиск, Люсьен и краулеры лежат здесь.
# make
# ./project mcp -m config/mcp_project.json -p 8455

ARCH   ?= $(shell uname -m)
UNAME  ?= $(shell uname -o)
R3NET  ?= ../R3-net
R3LIB  ?= ../R3-lib
MCP1C  ?= ../MCP-1C
OBJDIR ?= .obj
OUTPUT ?= project

ifeq ($(ARCH),x86_64)
  OPTIMIZATION = -march=native
endif
OPTIMIZATION += -ffast-math -ftree-vectorize

CC = gcc $(OPTIMIZATION)
CFLAGS = -std=gnu11 -O3 -fPIC -I$(R3NET)/include -I$(R3NET)/src -Isrc -I$(R3LIB)/src -I$(MCP1C)/src -I. \
	-DR3_PROJECT_BUILD -DRAG_APPLET -DPROJECT_MCP
LDFLAGS = -s -pthread -lm -lz -lsqlite3 $(shell pkg-config --libs glib-2.0) -Wl,--allow-multiple-definition
vpath %.c src $(R3NET)/src $(MCP1C)/src

ifeq ($(UNAME),GNU/Linux)
CFLAGS += -D_GNU_SOURCE -U_FORTIFY_SOURCE -fno-stack-protector -D_BITS_STDIO_H
endif

NET_SRC = \
	netd.c \
	mod_coord.c mod_dtree.c config.c \
	net_applets.c net_printf.c net_passwd.c net_uuid.c net_conf.c net_test.c \
	r3_mcp.c r3_mcp_applet.c \
	stream_server.c server_tcp.c tcp_driver.c \
	server_rest.c server_rest_mcp.c

OWN_SRC = project_stubs.c mod_rag.c rag_work.c publish_at.c http_app.c mod_horizon.c horizon_db.c bm25.c \
	dt.c dtwalk.c dtlist.c

SRC = $(NET_SRC) $(OWN_SRC)
APP_OBJECTS := $(addprefix $(OBJDIR)/,$(SRC:.c=.o))
PREBUILT_R3 ?= $(wildcard $(R3LIB)/build/gnu-$(ARCH)/libr3.a)
ifeq ($(PREBUILT_R3),)
PREBUILT_R3 := $(wildcard $(R3LIB)/libr3_$(ARCH).a)
endif
ifeq ($(PREBUILT_R3),)
$(error need $(R3LIB)/build/gnu-$(ARCH)/libr3.a — make -C ../R3-lib static)
endif
LIB_STATIC := $(PREBUILT_R3)

NOFAST = $(filter-out -ffast-math -ftree-vectorize,$(OPTIMIZATION)) $(filter-out -ffast-math -ftree-vectorize,$(CFLAGS))

.PHONY: all tools install clean quark-test quark-base

all: $(OUTPUT)

tools: rag-index rag-arxiv rag-eprint rag-store rag-lsh rag-pages

$(OBJDIR):
	mkdir -p $(OBJDIR)

$(OBJDIR)/%.o: %.c | $(OBJDIR)
	$(CC) $(CFLAGS) -c -o $@ $<

# dtlist берёт glib.h из R3-lib: g_string и g_malloc остаются одним аллокатором.
$(OBJDIR)/dtlist.o: dtlist.c | $(OBJDIR)
	$(CC) -I$(R3LIB)/src $(CFLAGS) -c -o $@ $<

$(OBJDIR)/rag_work.o: src/rag_work.c | $(OBJDIR)
	gcc $(NOFAST) -c -o $@ $<

$(OBJDIR)/bm25.o: src/bm25.c | $(OBJDIR)
	gcc $(NOFAST) -c -o $@ $<

$(OBJDIR)/horizon_db.o: src/horizon_db.c | $(OBJDIR)
	gcc -I$(R3LIB)/src $(NOFAST) -c -o $@ $<

$(OUTPUT): $(APP_OBJECTS)
	$(CC) -o $@ $(APP_OBJECTS) $(LIB_STATIC) $(LDFLAGS)
	size $@

rag-index: src/rag_log.c src/rag_work.c src/publish_at.c $(LIB_STATIC)
	gcc -std=c11 -O2 -Wall -D_GNU_SOURCE -DRAG_APPLET -DPROJECT_MCP -I src -I $(R3NET)/include -I $(R3NET)/src -I $(R3LIB)/src \
		-o $@ src/rag_log.c src/rag_work.c src/publish_at.c src/http_app.c $(R3NET)/src/tcp_driver.c $(LIB_STATIC) -lm -pthread

rag-arxiv: src/rag_arxiv.c src/publish_at.c $(LIB_STATIC)
	gcc -std=c11 -O2 -Wall -D_GNU_SOURCE -DPROJECT_MCP -I src -I $(R3NET)/include -I $(R3NET)/src -I $(R3LIB)/src \
		-o $@ src/rag_arxiv.c src/publish_at.c src/http_app.c $(R3NET)/src/tcp_driver.c $(LIB_STATIC) -lm -pthread

rag-eprint: src/rag_arxiv.c src/publish_at.c $(LIB_STATIC)
	gcc -std=c11 -O2 -Wall -D_GNU_SOURCE -DPROJECT_MCP -DEPRINT -I src -I $(R3NET)/include -I $(R3NET)/src -I $(R3LIB)/src \
		-o $@ src/rag_arxiv.c src/publish_at.c src/http_app.c $(R3NET)/src/tcp_driver.c $(LIB_STATIC) -lm -pthread

rag-store: src/rag_store.c src/publish_at.c $(LIB_STATIC)
	gcc -std=c11 -O3 -march=native -Wall -D_GNU_SOURCE -I src -I $(R3NET)/include -I $(R3NET)/src -I $(R3LIB)/src \
		-o $@ src/rag_store.c src/publish_at.c src/http_app.c $(R3NET)/src/tcp_driver.c $(LIB_STATIC) -lm -pthread

rag-lsh: src/rag_lsh.c src/rag_pages.c $(LIB_STATIC)
	gcc -std=c11 -O2 -Wall -D_GNU_SOURCE -I src -I $(R3NET)/include -I $(R3NET)/src -I $(R3LIB)/src \
		-o $@ src/rag_lsh.c src/rag_pages.c src/http_app.c $(R3NET)/src/tcp_driver.c $(LIB_STATIC) -lm -pthread

rag-pages: src/rag_pages.c
	gcc -std=c11 -O2 -Wall -D_GNU_SOURCE -DRAG_PAGES_TEST -o $@ src/rag_pages.c

quark-test: src/quark.c src/quark_test.c
	gcc -std=c11 -O2 -Wall -D_GNU_SOURCE -I src -I $(R3LIB)/src \
		-o $@ src/quark_test.c src/quark.c -pthread
	./$@

# Тот же прогон на файле R3-lib.
quark-base: src/quark_test.c
	gcc -std=c11 -O2 -Wall -D_GNU_SOURCE -DQUARK_BASELINE -I src -I $(R3LIB)/src \
		-o $@ src/quark_test.c $(R3LIB)/src/r3_quark.c -pthread
	./$@

install: all tools
	mkdir -p /usr/local/bin /etc/lucien $(LUCIEN_VAR)
	cp -a project rag-index rag-arxiv rag-eprint rag-store rag-lsh /usr/local/bin/
	cp -a config/mcp_project.json /etc/lucien/mcp.json
	test -f /etc/lucien/index.conf || cp -a config/index.conf /etc/lucien/index.conf
	test -f /etc/lucien/memory.conf || cp -a config/memory.conf /etc/lucien/memory.conf

clean:
	rm -rf $(OUTPUT) $(OBJDIR) rag-index rag-arxiv rag-eprint rag-store rag-lsh rag-pages quark-test quark-base

LUCIEN_VAR ?= /var/lib/lucien
