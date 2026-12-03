/* pthread: потоки, мьютексы, условные переменные, once, ключи, rwlock */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <sys/time.h>
#include <unistd.h>

#define NT 8
#define ITER 200000

static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;   /* статический инициализатор */
static long counter;

static void *adder(void *arg)
{
    long id = (long)arg;
    for (int i = 0; i < ITER; i++) {
        pthread_mutex_lock(&mtx);
        counter++;
        pthread_mutex_unlock(&mtx);
    }
    return (void *)(id * id);
}

/* производитель / потребитель на условной переменной */
static pthread_mutex_t qm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t qc = PTHREAD_COND_INITIALIZER;
static int queue[16], qn, done;
static long consumed_sum;

static void *producer(void *arg)
{
    (void)arg;
    for (int i = 1; i <= 1000; i++) {
        pthread_mutex_lock(&qm);
        while (qn == 16) pthread_cond_wait(&qc, &qm);
        queue[qn++] = i;
        pthread_cond_broadcast(&qc);
        pthread_mutex_unlock(&qm);
    }
    pthread_mutex_lock(&qm);
    done = 1;
    pthread_cond_broadcast(&qc);
    pthread_mutex_unlock(&qm);
    return NULL;
}

static void *consumer(void *arg)
{
    long *mine = arg;
    for (;;) {
        pthread_mutex_lock(&qm);
        while (qn == 0 && !done) pthread_cond_wait(&qc, &qm);
        if (qn == 0 && done) { pthread_mutex_unlock(&qm); break; }
        int v = queue[--qn];
        pthread_cond_broadcast(&qc);
        pthread_mutex_unlock(&qm);
        *mine += v;
    }
    pthread_mutex_lock(&qm);
    consumed_sum += *mine;
    pthread_mutex_unlock(&qm);
    return NULL;
}

/* once и ключи */
static pthread_once_t once = PTHREAD_ONCE_INIT;
static int once_calls;
static void init_once(void) { once_calls++; }

static pthread_key_t key;
static int dtor_calls;
static pthread_mutex_t dm = PTHREAD_MUTEX_INITIALIZER;
static void dtor(void *p)
{
    pthread_mutex_lock(&dm);
    dtor_calls++;
    pthread_mutex_unlock(&dm);
    free(p);
}

static void *keyed(void *arg)
{
    pthread_once(&once, init_once);
    long *v = malloc(sizeof *v);
    *v = (long)arg * 10;
    pthread_setspecific(key, v);
    sched_yield();
    long got = *(long *)pthread_getspecific(key);
    /* errno у каждого потока свой */
    errno = (int)(long)arg + 100;
    sched_yield();
    return (void *)(long)(got == (long)arg * 10 && errno == (int)(long)arg + 100);
}

/* detach + pthread_exit */
static pthread_mutex_t xm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t xc = PTHREAD_COND_INITIALIZER;
static int detached_done;
static void *detached_fn(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&xm);
    detached_done = 1;
    pthread_cond_signal(&xc);
    pthread_mutex_unlock(&xm);
    pthread_exit((void *)42);
}

static void *exiter(void *arg) { (void)arg; pthread_exit((void *)7); return NULL; }

int main(void)
{
    pthread_t t[NT];
    for (long i = 0; i < NT; i++) pthread_create(&t[i], NULL, adder, (void *)i);
    long rets = 0;
    for (int i = 0; i < NT; i++) { void *r; pthread_join(t[i], &r); rets += (long)r; }
    printf("мьютекс: %ld (ждали %d), сумма возвратов %ld\n", counter, NT * ITER, rets);

    pthread_t p, c[3];
    long part[3] = {0};
    pthread_create(&p, NULL, producer, NULL);
    for (int i = 0; i < 3; i++) pthread_create(&c[i], NULL, consumer, &part[i]);
    pthread_join(p, NULL);
    for (int i = 0; i < 3; i++) pthread_join(c[i], NULL);
    printf("очередь: сумма %ld (ждали %d)\n", consumed_sum, 1000 * 1001 / 2);

    pthread_key_create(&key, dtor);
    int ok = 0;
    for (long i = 0; i < NT; i++) pthread_create(&t[i], NULL, keyed, (void *)(i + 1));
    for (int i = 0; i < NT; i++) { void *r; pthread_join(t[i], &r); ok += (int)(long)r; }
    printf("ключи: %d/%d потоков видят своё значение и свой errno, деструкторов %d, once %d\n",
           ok, NT, dtor_calls, once_calls);

    /* рекурсивный мьютекс и trylock */
    pthread_mutexattr_t ma;
    pthread_mutexattr_init(&ma);
    pthread_mutexattr_settype(&ma, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_t rm;
    pthread_mutex_init(&rm, &ma);
    pthread_mutex_lock(&rm);
    pthread_mutex_lock(&rm);
    int tl = pthread_mutex_trylock(&rm);
    pthread_mutex_unlock(&rm); pthread_mutex_unlock(&rm); pthread_mutex_unlock(&rm);
    pthread_mutex_lock(&mtx);
    int busy = pthread_mutex_trylock(&mtx) == EBUSY;
    pthread_mutex_unlock(&mtx);
    printf("рекурсивный: trylock=%d, обычный trylock занятого -> EBUSY: %s\n", tl, busy ? "да" : "нет");

    pthread_rwlock_t rw = PTHREAD_RWLOCK_INITIALIZER;
    pthread_rwlock_rdlock(&rw);
    int r2 = pthread_rwlock_tryrdlock(&rw);
    int w1 = pthread_rwlock_trywrlock(&rw) == EBUSY;
    pthread_rwlock_unlock(&rw); pthread_rwlock_unlock(&rw);
    int w2 = pthread_rwlock_trywrlock(&rw);
    pthread_rwlock_unlock(&rw);
    printf("rwlock: два читателя=%d, писатель при читателях -> EBUSY: %s, писатель потом=%d\n",
           r2, w1 ? "да" : "нет", w2);

    /* таймаут условной переменной */
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += 50 * 1000000;
    if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
    struct timeval a, b;
    gettimeofday(&a, NULL);
    pthread_mutex_lock(&xm);
    int tw = pthread_cond_timedwait(&xc, &xm, &ts);
    pthread_mutex_unlock(&xm);
    gettimeofday(&b, NULL);
    long ms = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_usec - a.tv_usec) / 1000;
    printf("timedwait: ETIMEDOUT=%s, прошло >= 40 мс: %s\n", tw == ETIMEDOUT ? "да" : "нет", ms >= 40 ? "да" : "нет");

    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 1 << 20);
    pthread_t d;
    pthread_create(&d, &at, detached_fn, NULL);
    pthread_mutex_lock(&xm);
    while (!detached_done) pthread_cond_wait(&xc, &xm);
    pthread_mutex_unlock(&xm);
    void *er;
    pthread_create(&d, NULL, exiter, NULL);
    pthread_join(d, &er);
    printf("detached: %s, pthread_exit вернул %ld\n", detached_done ? "отработал" : "нет", (long)er);
    printf("self==self: %d, процессоров > 0: %s\n", pthread_equal(pthread_self(), pthread_self()),
           sysconf(_SC_NPROCESSORS_ONLN) > 0 ? "да" : "нет");
    return 0;
}
