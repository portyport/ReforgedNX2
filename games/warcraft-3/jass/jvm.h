#ifndef jvm_h
#define jvm_h

/* jvm.h — Internal VM interfaces shared by jdo.c and jcode.c. */

#include "jass.h"
#include "jparser.h"

vmprogram_t VM_Compile(token_t const *token);
float jass_real_add(float a, float b);
float jass_real_literal(cstring_t text);

#endif /* jvm_h */
