override SRC_collatz.so := \
  collatz_plugin.c         \
  collatz.c                \
  collatz_tape.c           \
  collatz_word.c           \
  dstr.c                   \
  numeral.c                \
  plugin_out.c

# A plugin has no constructor and no writable data of its own (plugin.h).
# The C start files would add both.
override LIB_collatz.so := \
  json-c                   \
  gmp                      \
  -nostartfiles            \
  -Wl,-z,relro,-z,now
