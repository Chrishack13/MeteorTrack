#pragma once

#include <ctype.h>
#include <stdlib.h>
#include <locale.h>

static inline int g_ascii_isdigit(char c) {
    return isdigit((unsigned char)c);
}

static inline char g_ascii_toupper(char c) {
    return (char)toupper((unsigned char)c);
}

static inline double g_ascii_strtod(const char *nptr, char **endptr) {
    /* TLE fields always use '.' decimal separator (C locale) */
    return strtod(nptr, endptr);
}
