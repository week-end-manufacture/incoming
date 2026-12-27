CC ?= cc
AR ?= ar
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic
TARGET = incoming
BUILD_DIR = build
LIBRARY = $(BUILD_DIR)/libincoming.a
OBJECTS = $(patsubst libincoming/%.c,$(BUILD_DIR)/%.o,$(sort $(wildcard libincoming/*.c)))
DEPENDENCIES = $(OBJECTS:.o=.d) $(BUILD_DIR)/main.d

.PHONY: all clean install test

all: $(TARGET)

$(TARGET): $(BUILD_DIR)/main.o $(LIBRARY)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^

# Rebuilt from scratch, so an object of a deleted source never stays inside.
$(LIBRARY): $(OBJECTS)
	rm -f $@
	$(AR) rcs $@ $^

$(BUILD_DIR)/main.o: main.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

$(BUILD_DIR)/%.o: libincoming/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

$(BUILD_DIR):
	mkdir -p $@

install: $(TARGET)
	install -d "$(DESTDIR)$(PREFIX)/bin"
	install -m 755 $(TARGET) "$(DESTDIR)$(PREFIX)/bin/$(TARGET)"
	install -d "$(DESTDIR)$(PREFIX)/share/incoming/config/preset"
	install -m 644 config/*.json "$(DESTDIR)$(PREFIX)/share/incoming/config/"
	install -m 644 config/preset/*.json "$(DESTDIR)$(PREFIX)/share/incoming/config/preset/"

test: $(TARGET)
	sh ../tests/run_tests.sh ./$(TARGET)

clean:
	rm -rf $(TARGET) $(BUILD_DIR)

-include $(DEPENDENCIES)
