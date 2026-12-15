/* The first user program: prove that exec, write and exit work. */
#include <stdio.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    printf("안녕하세요, Ditto의 사용자 공간입니다 (pid %d, argv[0] %s)\n", getpid(), argv[0]);
    return 0;
}
