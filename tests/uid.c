/* uid процесса: 501 обычно, 0 под sudo песочницы (run.sh) */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <pwd.h>

int main(void)
{
    struct passwd *pw = getpwuid(getuid());
    printf("uid=%d euid=%d gid=%d имя=%s SUDO_USER задан: %d\n", (int)getuid(), (int)geteuid(), (int)getgid(),
           pw ? pw->pw_name : "?", getenv("SUDO_USER") != NULL);
    return 0;
}
