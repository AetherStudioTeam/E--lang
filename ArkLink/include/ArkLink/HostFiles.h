#ifndef ARKLINK_HOSTFILES_H
#define ARKLINK_HOSTFILES_H
#include <stdio.h>
/* Paths at the public linker boundary are UTF-8 on every host. */
FILE* ark_file_open_utf8(const char* path,const char* mode);
int ark_file_publish_utf8(const char* path,const void* data,size_t size);
#endif
