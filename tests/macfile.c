/* FILE с раскладкой Apple: поля, которые читают макросы из <stdio.h> macOS
 * (feof_unlocked, ferror_unlocked, fileno_unlocked, getc/putc через __srget/__swbuf). */
#include <stdio.h>
#include <string.h>

struct apple_sbuf { unsigned char *base; int size; };
struct apple_file {
    unsigned char *p; int r, w; short flags, file;
    struct apple_sbuf bf; int lbfsize;
};
#define AF(f) ((struct apple_file *)(f))
#define SEOF 0x20
#define SERR 0x40
int __srget(FILE *);
int __swbuf(int, FILE *);
#define apple_getc(f) (--AF(f)->r < 0 ? __srget(f) : (int)(*AF(f)->p++))
#define apple_putc(c, f) (--AF(f)->w >= 0 || (AF(f)->w >= AF(f)->lbfsize && (char)(c) != '\n') ? \
                          (*AF(f)->p++ = (c)) : __swbuf((c), (f)))

int main(void)
{
    printf("fileno через поле: stdin %d, stdout %d, stderr %d\n", AF(stdin)->file, AF(stdout)->file, AF(stderr)->file);
    FILE *f = fopen("/tmp/macfile.txt", "w");
    for (const char *s = "abc\n"; *s; s++) apple_putc(*s, f);
    printf("после записи: ошибка %d, eof %d, буфер не виден: %d\n", (AF(f)->flags & SERR) != 0,
           (AF(f)->flags & SEOF) != 0, AF(f)->p == AF(f)->bf.base);
    fclose(f);
    f = fopen("/tmp/macfile.txt", "r");
    char got[8] = "";
    int n = 0, c;
    while ((c = apple_getc(f)) != EOF && n < 7) got[n++] = (char)c;
    got[n] = 0;
    printf("прочитано макросом getc: %s", got);
    printf("после конца: eof по полю %d, feof() %d\n", (AF(f)->flags & SEOF) != 0, feof(f) != 0);
    clearerr(f);
    printf("после clearerr: eof по полю %d\n", (AF(f)->flags & SEOF) != 0);
    fclose(f);
    remove("/tmp/macfile.txt");
    return 0;
}
