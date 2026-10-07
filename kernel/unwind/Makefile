 obj-$(CONFIG_UNWIND_USER)		+= user.o deferred.o

 KCOV_INSTRUMENT_sframe.o	:= n
 KASAN_SANITIZE_sframe.o	:= n
 KCSAN_SANITIZE_sframe.o	:= n

 CFLAGS_REMOVE_sframe.o = $(CC_FLAGS_FTRACE)
 obj-$(CONFIG_UNWIND_SFRAME_LOOKUP)	+= sframe.o
