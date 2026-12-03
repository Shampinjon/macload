#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc, char **argv)
{
    printf("argc = %d\n", argc);
    for (int i = 1; i < argc; i++) printf("argv[%d] = '%s'\n", i, argv[i]);
    const char *v = getenv("MACLOAD_TEST");
    printf("MACLOAD_TEST = %s\n", v ? v : "(нет)");
    setenv("MACLOAD_X", "42", 1);
    printf("после setenv: %s\n", getenv("MACLOAD_X"));
    return argc;
}
