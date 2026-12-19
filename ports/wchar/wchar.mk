include Makefile

strings = wcscat wcschr wcscmp wcscpy wcscspn wcslen wcsncat wcsncmp wcsncpy wcsnlen \
          wcspbrk wcsrchr wcsspn wcsstr wcstok wmemchr wmemcmp wmemcpy wmemmove wmemset
stdio = vfwprintf vfwscanf vfprintf vfscanf vswprintf vswscanf vsnprintf snprintf \
        fprintf fscanf fwrite __toread __towrite __uflow
parts = $(addprefix obj/src/stdio/,$(stdio)) $(addprefix obj/src/string/,$(strings)) \
        obj/src/internal/shgetc obj/src/internal/intscan obj/src/internal/floatscan \
        obj/src/ctype/iswspace obj/src/ctype/iswdigit obj/src/internal/format
wide.o: $(addsuffix .o,$(parts))
	$(LD) -r -o $@ $^
