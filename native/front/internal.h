#ifndef COSMIC_FRONT_INTERNAL_H
#define COSMIC_FRONT_INTERNAL_H

#include "front.h"

typedef struct {
    int number;
    char *text;      /* trimmed */
    int hash_prefix; /* line was #identifier (imports / encoding), # stripped */
} Line;

typedef struct {
    Line *v;
    int n;
} LineList;

LineList split_lines(const char *source);
void free_lines(LineList *ll);
char *unescape_json_string(const char *s, size_t n);
char *trim_dup(const char *s);

#endif
