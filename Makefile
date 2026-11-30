# R3-project — сервер MCP. Каркас берётся из R3-net, библиотека из R3-lib.
# Поиск, Люсьен и краулеры лежат здесь.
# make
# ./project mcp -m config/mcp_project.json -p 8455

ARCH   ?= $(shell uname -m)
UNAME  ?= $(shell uname -o)
R3NET  ?= ../R3-net
R3LIB  ?= ../R3-lib
OBJDIR ?= .obj
OUTPUT ?= project

ifeq ($(ARCH),x86_64)
  OPTIMIZATION = -march=native
endif
OPTIMIZATION += -ffast-math -ftree-vectorize

CC = gcc $(OPTIMIZATION)
CFLAGS = -std=gnu11 -O3 -fPIC -I$(R3NET)/include -I$(R3NET)/src -Isrc -I$(R3LIB)/src -I. \
	-DR3_PROJECT_BUILD -DRAG_APPLET -DPROJECT_MCP
LDFLAGS = -s -pthread -lm -Wl,--allow-multiple-definition
vpath %.c src $(R3NET)/src

ifeq ($(UNAME),GNU/Linux)
CFLAGS += -D_GNU_SOURCE -U_FORTIFY_SOURCE -fno-stack-protector -D_BITS_STDIO_H
endif

NET_SRC = \
	netd.c project_stubs.c \
	mod_coord.c mod_dtree.c config.c \
	net_applets.c net_printf.c net_passwd.c net_uuid.c net_conf.c net_test.c \
	r3_mcp.c r3_mcp_applet.c mod_tv.c \
	stream_server.c server_tcp.c tcp_driver.c \
	server_rest.c server_rest_mcp.c

OWN_SRC = mod_rag.c rag_work.c mod_horizon.c horizon_db.c bm25.c

SRC = $(NET_SRC) $(OWN_SRC)
APP_OBJECTS := $(addprefix $(OBJDIR)/,$(SRC:.c=.o))
PREBUILT_R3 ?= $(wildcard $(R3LIB)/libr3_$(ARCH).a)
ifeq ($(PREBUILT_R3),)
$(error need $(R3LIB)/libr3_$(ARCH).a — make -C ../R3-lib static)
endif
LIB_STATIC := $(PREBUILT_R3)

NOFAST = $(filter-out -ffast-math -ftree-vectorize,$(OPTIMIZATION)) $(filter-out -ffast-math -ftree-vectorize,$(CFLAGS))

.PHONY: all tools install clean

all: $(OUTPUT)

tools: rag-index rag-arxiv rag-store rag-lsh rag-pages

$(OBJDIR):
	mkdir -p $(OBJDIR)

$(OBJDIR)/%.o: %.c | $(OBJDIR)
	$(CC) $(CFLAGS) -c -o $@ $<

$(OBJDIR)/rag_work.o: src/rag_work.c | $(OBJDIR)
	gcc $(NOFAST) -c -o $@ $<

$(OBJDIR)/bm25.o: src/bm25.c | $(OBJDIR)
	gcc $(NOFAST) -c -o $@ $<

$(OBJDIR)/horizon_db.o: src/horizon_db.c | $(OBJDIR)
	gcc -I$(R3LIB)/src $(NOFAST) -c -o $@ $<

$(OUTPUT): $(APP_OBJECTS)
	$(CC) -o $@ $(APP_OBJECTS) $(LIB_STATIC) $(LDFLAGS)
	size $@

rag-index: src/rag_log.c src/rag_work.c $(LIB_STATIC)
	gcc -std=c11 -O2 -Wall -D_GNU_SOURCE -DRAG_APPLET -DPROJECT_MCP -I src -I $(R3NET)/include -I $(R3NET)/src -I $(R3LIB)/src \
		-o $@ src/rag_log.c src/rag_work.c $(LIB_STATIC) -lm -pthread

rag-arxiv: src/rag_arxiv.c $(LIB_STATIC)
	gcc -std=c11 -O2 -Wall -D_GNU_SOURCE -DPROJECT_MCP -I src -I $(R3NET)/include -I $(R3NET)/src -I $(R3LIB)/src \
		-o $@ src/rag_arxiv.c $(LIB_STATIC) -lm -pthread -lssl -lcrypto

rag-store: src/rag_store.c $(LIB_STATIC)
	gcc -std=c11 -O2 -Wall -D_GNU_SOURCE -I src -I $(R3NET)/include -I $(R3NET)/src -I $(R3LIB)/src \
		-o $@ src/rag_store.c $(LIB_STATIC) -lm -pthread

rag-lsh: src/rag_lsh.c src/rag_pages.c $(LIB_STATIC)
	gcc -std=c11 -O2 -Wall -D_GNU_SOURCE -I src -I $(R3NET)/include -I $(R3NET)/src -I $(R3LIB)/src \
		-o $@ src/rag_lsh.c src/rag_pages.c $(LIB_STATIC) -lm -pthread

rag-pages: src/rag_pages.c
	gcc -std=c11 -O2 -Wall -D_GNU_SOURCE -DRAG_PAGES_TEST -o $@ src/rag_pages.c

install: all tools
	mkdir -p /usr/local/bin /etc/lucien $(LUCIEN_VAR)
	cp -a project rag-index rag-arxiv rag-store rag-lsh /usr/local/bin/
	cp -a config/mcp_project.json /etc/lucien/mcp.json
	test -f /etc/lucien/index.conf || cp -a config/index.conf /etc/lucien/index.conf
	test -f /etc/lucien/memory.conf || cp -a config/memory.conf /etc/lucien/memory.conf

clean:
	rm -rf $(OUTPUT) $(OBJDIR) rag-index rag-arxiv rag-store rag-lsh rag-pages

LUCIEN_VAR ?= /var/lib/lucien
