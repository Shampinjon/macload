#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

int main(void)
{
    /* stdio */
    FILE *f = fopen("macload_test.txt", "w");
    if (!f) { perror("fopen"); return 1; }
    for (int i = 0; i < 3; i++) fprintf(f, "строка %d\n", i);
    fclose(f);

    f = fopen("macload_test.txt", "r");
    char line[64];
    while (fgets(line, sizeof line, f)) printf("прочитано: %s", line);
    fseek(f, 0, SEEK_END);
    printf("размер: %ld\n", ftell(f));   /* \n без \r -> размер как на macOS */
    fclose(f);

    /* POSIX: флаги O_* у macOS и Windows разные */
    int fd = open("macload_test.bin", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { perror("open"); return 1; }
    ssize_t w = write(fd, "hello\0world", 11);
    close(fd);
    fd = open("macload_test.bin", O_RDONLY);
    char buf[32] = {0};
    off_t end = lseek(fd, 0, SEEK_END);
    lseek(fd, 6, SEEK_SET);
    ssize_t r = read(fd, buf, sizeof buf);
    close(fd);
    printf("write=%ld lseek_end=%lld read=%ld '%s'\n", (long)w, (long long)end, (long)r, buf);

    /* O_EXCL на существующий файл -> EEXIST */
    fd = open("macload_test.bin", O_WRONLY | O_CREAT | O_EXCL, 0644);
    printf("O_EXCL: fd=%d errno=%d (EEXIST=%d)\n", fd, errno, EEXIST);

    /* несуществующий файл -> ENOENT */
    errno = 0;
    f = fopen("нет/такого/файла", "r");
    printf("fopen: %s, errno=%d (ENOENT=%d) '%s'\n", f ? "открылся?!" : "NULL", errno, ENOENT, strerror(errno));

    printf("unlink: %d %d\n", unlink("macload_test.txt"), unlink("macload_test.bin"));
    printf("access после unlink: %d\n", access("macload_test.bin", F_OK));
    return 0;
}
