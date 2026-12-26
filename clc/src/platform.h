#ifndef CLC_PLATFORM_H
#define CLC_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>

#define CLC_VERSION "0.1.0"
#define CLC_MAX_OUTPUT (4u * 1024u * 1024u) /* 4 MiB ring cap per command */

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} clc_buf_t;

/* Core helpers implemented in clc.c, usable by platform backends. */
void clc_buf_init(clc_buf_t *b);
void clc_buf_free(clc_buf_t *b);
bool clc_buf_append(clc_buf_t *b, const void *src, size_t n);
bool clc_buf_push(clc_buf_t *b, char c);
bool clc_is_self_command(const char *cmd);
char *clc_trim_inplace(char *s);
size_t clc_trim_trailing_newlines(const char *data, size_t len);
bool clc_base64_encode(const unsigned char *in, size_t len, clc_buf_t *out);

/* Platform abstraction (implemented in platform_linux.c; swap to port OS). */
bool clc_plat_clipboard_copy(const char *data, size_t len, bool force_osc52,
                             char *errbuf, size_t errbuf_sz);
bool clc_plat_read_file(const char *path, size_t max_bytes, clc_buf_t *out);
bool clc_plat_self_exe(char *buf, size_t buf_sz);
int  clc_plat_pty_shell(int argc, char **argv);

#endif /* CLC_PLATFORM_H */
