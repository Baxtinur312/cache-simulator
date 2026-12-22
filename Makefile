CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -pedantic -O2 -Iinclude
LDFLAGS ?= -lm

CORE_SRCS = src/cache.c src/trace.c
BIN = cache-sim
TEST_BIN = test_cache

.PHONY: all test sanitize clean

all: $(BIN)

$(BIN): $(CORE_SRCS) src/main.c include/cache.h include/trace.h
	$(CC) $(CFLAGS) $(CORE_SRCS) src/main.c -o $(BIN) $(LDFLAGS)

$(TEST_BIN): $(CORE_SRCS) tests/test_cache.c include/cache.h include/trace.h
	$(CC) $(CFLAGS) $(CORE_SRCS) tests/test_cache.c -o $(TEST_BIN) $(LDFLAGS)

test: $(TEST_BIN)
	./$(TEST_BIN)

sanitize:
	$(CC) -std=c11 -Wall -Wextra -Werror -pedantic -g -O1 -fsanitize=address,undefined -Iinclude \
		$(CORE_SRCS) tests/test_cache.c -o $(TEST_BIN)_san $(LDFLAGS)
	./$(TEST_BIN)_san
	rm -f $(TEST_BIN)_san

clean:
	rm -f $(BIN) $(TEST_BIN) $(TEST_BIN)_san
