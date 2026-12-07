# tia: Atari 2600 TIA emulation. make builds the library into build/ and the
# test program, tia_video_test, here.
#
#   build/libtia.a   the library (plain C99 and libm)
#   tia_video_test   object positions, HMOVE, playfield, VDEL and collisions
#
#   make            build the library and tia_video_test
#   make test       build and run tia_video_test
#   make clean

CC		?= cc
AR		?= ar
B		:= build

CFLAGS		?= -g -O2
CFLAGS		+= -std=c99 -Wall -Wextra -Wno-unused-parameter
CPPFLAGS	+= -MMD -MP -Isrc
LDLIBS		+= -lm

LIBTIA		:= $(B)/libtia.a

all: $(LIBTIA) tia_video_test

test: tia_video_test
	./tia_video_test

$(LIBTIA): $(B)/tia.o $(B)/tia_palette.o
	@mkdir -p $(@D)
	rm -f $@
	$(AR) rcs $@ $^

$(B)/%.o: src/%.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

$(B)/tia_video_test.o: test/tia_video_test.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

tia_video_test: $(B)/tia_video_test.o $(LIBTIA)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

clean:
	rm -rf $(B) tia_video_test

-include $(wildcard $(B)/*.d)

.PHONY: all test clean
