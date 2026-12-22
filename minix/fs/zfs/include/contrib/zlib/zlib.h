/*
 * The service uses the zlib of the system (-lz). The configuration of OpenZFS
 * has HAVE_UNISTD_H, but there is no unistd.h for kernel code.
 */
#pragma push_macro("HAVE_UNISTD_H")
#undef HAVE_UNISTD_H
#include "../../../../../../common/dist/zlib/zlib.h"
#pragma pop_macro("HAVE_UNISTD_H")
