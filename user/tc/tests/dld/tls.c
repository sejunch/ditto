/* Thread-local variables in every model the compiler uses for a static program. */
#include <pthread.h>
#include <stdio.h>

__thread int zero_init;                  /* .tbss */
__thread long counter = 100;             /* .tdata */
static __thread char name[16] = "main";
__thread double big[64] __attribute__((aligned(64)));
extern __thread int ie_var __attribute__((tls_model("initial-exec")));
__thread int ie_var = 5;

static void *worker(void *arg)
{
    long id = (long)arg;
    counter += id;
    zero_init = (int)id * 2;
    name[0] = (char)('a' + id);
    big[63] = (double)id;
    ie_var += (int)id;
    return (void *)(counter + zero_init + name[0] + (long)big[63] + ie_var);
}

int main(void)
{
    pthread_t t[4];
    for (long i = 0; i < 4; i++) pthread_create(&t[i], NULL, worker, (void *)(i + 1));
    for (int i = 0; i < 4; i++) {
        void *r;
        pthread_join(t[i], &r);
        printf("thread %d: %ld\n", i, (long)r);
    }
    printf("main: %ld %d %s %.1f %d\n", counter, zero_init, name, big[63], ie_var);
    printf("aligned: %d\n", (int)((unsigned long)&big % 64));
    return 0;
}
