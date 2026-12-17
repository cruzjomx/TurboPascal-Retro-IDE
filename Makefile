CC ?= cc
CFLAGS ?= -O2 -std=c11 -Wall -Wextra
SRCS = platform.c compiler.c vm.c editor.c codegen_x64.c main.c

ifeq ($(OS),Windows_NT)
	TARGET = tp.exe
	LDFLAGS =
else
	TARGET = tp
	LDFLAGS = -lm
endif

all: $(TARGET)

$(TARGET): $(SRCS)
	$(CC) $(CFLAGS) $(SRCS) $(LDFLAGS) -o $(TARGET)

test: $(TARGET)
	./$(TARGET) --self-test

clean:
	rm -f tp tp.exe
