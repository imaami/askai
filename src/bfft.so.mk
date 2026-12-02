override SRC_bfft.so := \
  bfft_plugin.c         \
  bfft.c                \
  numeral.c             \
  plugin_in.c           \
  plugin_out.c          \
  util.c

# A plugin has no constructor and no writable data of its own (plugin.h).
# The C start files would add both.
override LIB_bfft.so := \
  json-c                \
  gmp                   \
  -nostartfiles         \
  -Wl,-z,relro,-z,now
