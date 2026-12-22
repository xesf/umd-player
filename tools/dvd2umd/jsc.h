#ifndef JSC_H
#define JSC_H

#include <stdint.h>

/* Compiles a small part of JavaScript to VSMX, the script bytecode of UMD menus (see
   docs/research/umd-menus.md). It has var, function (at the top level, or as a value), if,
   while, for, break, continue, return, calls, methods, items, array literals, ?:, and the
   arithmetic, comparison and bit operators. && and || work in conditions only (if, while, for,
   ?:), where they are plain jumps. A name declared in a function is a local slot, every other
   name a global.
   The code has the shape of the discs' own compiler: a function's body follows its assignment,
   with a jump over it.
   Returns the malloc'd script and its size, or NULL with the reason in err. */
uint8_t *jsc_compile(const char *source, uint32_t *size, char *err, int err_size);

#endif
