override SRC_morton.so := \
  morton_plugin.c         \
  morton.c                \
  dstr.c                  \
  numeral.c               \
  util.c

# A plugin has no constructor and no writable data of its own (plugin.h).
# The C start files would add both.
override LIB_morton.so := \
  json-c                  \
  gmp                     \
  -nostartfiles           \
  -Wl,-z,relro,-z,now
