

#ifndef MIZU_ATTR_H
#define MIZU_ATTR_H


#if defined(_MSC_VER)
#  define MIZU_COLD
#else
#  define MIZU_COLD __attribute__((cold))
#endif

#endif
