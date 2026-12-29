// Newer MinGW headers declare swprintf as a real function; older runtime libraries don't have it.
#include <stdarg.h>
#include <stddef.h>
extern int __stdio_common_vswprintf(unsigned long long, wchar_t *, size_t, const wchar_t *, void *, va_list);
int swprintf(wchar_t *o, size_t n, const wchar_t *f, ...) {
    va_list a;
    va_start(a, f);
    int r = __stdio_common_vswprintf(2ull, o, n, f, 0, a);
    va_end(a);
    return r < 0 ? -1 : r;
}
