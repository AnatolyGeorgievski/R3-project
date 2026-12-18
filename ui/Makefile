# Окно project. Приём netd_minimal.mak: R3 lib только исходниками.
# В каталог R3 lib ничего не пишется. Архив нужных .c собирается здесь.
# GTK и его glib остаются системными: -I R3 lib стоит после pkg-config.
#
# MSYS2 UCRT64: pacman -S mingw-w64-ucrt-x86_64-gtk3
# Linux:        apt install libgtk-3-dev
#   make

ARCH   ?= $(shell uname -m)
UNAME  ?= $(shell uname -o)
BOARD  ?=
PREFIX ?= /usr
DESTDIR ?=

CROSS_COMPILE ?=

ifeq ($(ARCH),aarch64)
  OPTIMIZATION = -march=armv8-a+crypto
else ifeq ($(ARCH),x86_64)
  OPTIMIZATION = -march=native
endif

OPTIMIZATION += -O3 -ffast-math -ftree-vectorize

CC     = $(CROSS_COMPILE)gcc $(OPTIMIZATION)
AR     = $(CROSS_COMPILE)ar
SIZE   = $(CROSS_COMPILE)size
RANLIB = $(CROSS_COMPILE)ranlib

OBJDIR ?= .obj

R3LIB  ?= ../../R3-lib/src
R3NET  ?= ../../R3-net/src
R3APP  ?= ../src
vpath %.c src:$(R3LIB):$(R3NET):$(R3APP)

PKG ?= pkg-config
CFLAGS  = -std=gnu11
CFLAGS += -Isrc $(shell $(PKG) --cflags gtk+-3.0 librsvg-2.0) -I$(R3LIB) -I$(R3NET) -I$(R3NET)/../include -I$(R3APP)
# -Wl,--allow-multiple-definition 
LDFLAGS = -s -pthread $(shell $(PKG) --libs gtk+-3.0 librsvg-2.0)

ifeq ($(UNAME),Msys)
LDFLAGS += -lws2_32
else ifeq ($(UNAME),GNU/Linux)
CFLAGS += -D_GNU_SOURCE
else ifeq ($(UNAME),Linux)
endif

# Только то, что окну нужно из R3-lib. Остальное в архив не входит.
LIB_SRC = json.c h128.c xxh64.c
SRC     = main.c hall.c chat.c resource.c sheet.c proc.c http_app.c tcp_driver.c

ifeq ($(UNAME),Msys)
OUTPUT = project-ui.exe
else
OUTPUT = project-ui
endif
LIB_NAME   = r3_$(ARCH)
LIB_STATIC = $(OBJDIR)/lib$(LIB_NAME).a

LIB_OBJECTS := $(addprefix $(OBJDIR)/,$(LIB_SRC:.c=.o))
APP_OBJECTS := $(addprefix $(OBJDIR)/,$(SRC:.c=.o))

.PHONY: all static clean cli

all: static $(OUTPUT)

# Тот же опрос, без GTK. Печатает флаги и текст обмена.
ifeq ($(UNAME),Msys)
CLI_LIBS = -lws2_32
endif
cli:
	mkdir -p $(OBJDIR)
	$(CC) -DPROJECT_CLI -D_GNU_SOURCE -std=gnu11 \
		-Isrc $(shell $(PKG) --cflags glib-2.0) -I$(R3LIB) -I$(R3NET) -I$(R3NET)/../include -I$(R3APP) \
		-o $(OBJDIR)/project-chat \
		src/main.c src/proc.c $(R3APP)/http_app.c $(R3NET)/tcp_driver.c \
		$(R3LIB)/json.c $(R3LIB)/h128.c $(R3LIB)/xxh64.c \
		-pthread $(shell $(PKG) --libs glib-2.0) $(CLI_LIBS)

static: $(LIB_STATIC)

$(OBJDIR):
	mkdir -p $(OBJDIR)

$(OBJDIR)/%.o: %.c | $(OBJDIR)
	$(CC) $(CFLAGS) -c -o $@ $<

$(LIB_STATIC): $(LIB_OBJECTS)
	$(AR) rcs $@ $^
	$(RANLIB) $@

$(OUTPUT): $(APP_OBJECTS) $(LIB_STATIC)
	$(CC) -o $@ $(APP_OBJECTS) $(LIB_STATIC) $(LDFLAGS)
	$(SIZE) $(APP_OBJECTS) $@

clean:
	rm -rf $(OUTPUT) $(OUTPUT).exe $(OBJDIR)
