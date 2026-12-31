// One process that runs its arguments as steps, in order: "deny:PORT" and "allow:PORT" are the checks.
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/io_uring.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static int held=-1;
static pthread_barrier_t gate;
static struct sockaddr_in to(int port) {
    struct sockaddr_in a={.sin_family=AF_INET,.sin_port=htons(port)};
    a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    return a;
}
static int try_connect(int port) {
    struct sockaddr_in a=to(port);
    int fd=socket(AF_INET,SOCK_DGRAM,0);
    int e=connect(fd,(void *)&a,sizeof(a)) ? errno : 0;
    close(fd);
    return e;
}
static int denied(const char *step,int e) {
    printf("  %s: %s, want EPERM\n",step,e ? strerror(e) : "ok");
    return e!=EPERM;
}
static void need(int bad,const char *step) {
    if (!bad) return;
    printf("  SETUP-FAIL %s: %s\n",step,strerror(errno));
    exit(3);
}
static void slurp(const char *path) {
    char buf[64];
    int fd=open(path,O_RDONLY);
    need(fd<0 || read(fd,buf,sizeof(buf))<=0,path);
    close(fd);
}
static void put(const char *path,const char *text) {
    int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);
    need(fd<0 || write(fd,text,strlen(text))<0,path);
    close(fd);
}
static int join(const char *dir) {
    char p[512];
    snprintf(p,sizeof(p),"%s/cgroup.procs",dir);
    int fd=open(p,O_WRONLY);
    int e=fd<0 || write(fd,"0",1)!=1 ? errno : 0;
    if (fd>=0) close(fd);
    return e;
}
// A thread that exists before the read, and what it does after it.
struct job {const char *what; int port;};
static void *worker(void *arg) {
    struct job *j=arg;
    int st=0;
    char step[32];
    if (!strcmp(j->what,"thread-reads")) return NULL;
    pthread_barrier_wait(&gate);
    if (!strcmp(j->what,"thread-exec")) {
        snprintf(step,sizeof(step),"deny:%d",j->port);
        execl("/bin/probe","probe",step,NULL);
        return (void *)(long)errno;
    }
    if (!strcmp(j->what,"thread-fork")) {
        pid_t p=fork();
        if (!p) _exit(try_connect(j->port));
        waitpid(p,&st,0);
        return (void *)(long)WEXITSTATUS(st);
    }
    return (void *)(long)try_connect(j->port);
}
static void *reader(void *path) {slurp(path);return NULL;}
struct ring {int fd; bool poll; struct io_uring_sqe *sqe; struct io_uring_cqe *cqe; unsigned *tail, *mask, *array, *head, *done, *cmask;};
static int ring_op(struct ring *r,struct io_uring_sqe op) {
    unsigned t=*r->tail, i=t&*r->mask;
    r->sqe[i]=op; r->array[i]=i;
    __atomic_store_n(r->tail,t+1,__ATOMIC_SEQ_CST);
    syscall(SYS_io_uring_enter,r->fd,1,r->poll ? 0 : 1,r->poll ? IORING_ENTER_SQ_WAKEUP : IORING_ENTER_GETEVENTS,NULL,0);
    for (int k=0;__atomic_load_n(r->done,__ATOMIC_ACQUIRE)==*r->head;k++) {need(k==20000,"io_uring completion");usleep(100);}
    return -r->cqe[(*r->head)++&*r->cmask].res;
}
// The kernel thread that connects is started before the read.
static int ring_connect(bool poll,const char *path,int port) {
    struct io_uring_params p={.flags=poll ? IORING_SETUP_SQPOLL : 0,.sq_thread_idle=5000};
    struct ring r={.fd=syscall(SYS_io_uring_setup,8,&p),.poll=poll};
    need(r.fd<0,"io_uring_setup");
    char *s=mmap(0,p.sq_off.array+p.sq_entries*4,PROT_READ|PROT_WRITE,MAP_SHARED,r.fd,IORING_OFF_SQ_RING);
    char *c=mmap(0,p.cq_off.cqes+p.cq_entries*sizeof(*r.cqe),PROT_READ|PROT_WRITE,MAP_SHARED,r.fd,IORING_OFF_CQ_RING);
    r.sqe=mmap(0,p.sq_entries*sizeof(*r.sqe),PROT_READ|PROT_WRITE,MAP_SHARED,r.fd,IORING_OFF_SQES);
    r.tail=(void *)(s+p.sq_off.tail); r.mask=(void *)(s+p.sq_off.ring_mask); r.array=(void *)(s+p.sq_off.array);
    r.head=(void *)(c+p.cq_off.head); r.done=(void *)(c+p.cq_off.tail); r.cmask=(void *)(c+p.cq_off.ring_mask);
    r.cqe=(void *)(c+p.cq_off.cqes);
    struct sockaddr_in ok=to(19998), a=to(port);
    struct io_uring_sqe op={.opcode=IORING_OP_CONNECT,.fd=socket(AF_INET,SOCK_DGRAM,0),.off=sizeof(ok),
                            .addr=(unsigned long)&ok,.flags=IOSQE_ASYNC};
    need(errno=ring_op(&r,op),"io_uring connect to the approved port");
    slurp(path);
    op.fd=socket(AF_INET,SOCK_DGRAM,0); op.addr=(unsigned long)&a;
    return ring_op(&r,op);
}
static int shared;
static int same_memory(void *port) {
    while (!__atomic_load_n(&shared,__ATOMIC_SEQ_CST)) usleep(100);
    _exit(try_connect(*(int *)port));
}
static int steps(int first,int argc,char **argv);
struct rest {int first, argc; char **argv; pthread_t leader; bool leader_exits;};
static void *run_rest(void *arg) {
    struct rest *r=arg;
    if (r->leader_exits) pthread_join(r->leader,NULL);
    exit(steps(r->first,r->argc,r->argv));
}
static int steps(int first,int argc,char **argv) {
    static pthread_t idle;
    static struct job idle_job={"idle",0};
    int bad=0;
    for (int i=first;i<argc;i++) {
        char step[512], *a, *b;
        snprintf(step,sizeof(step),"%s",argv[i]);
        if ((a=strchr(step,':'))) *a++=0;
        if ((b=a ? strchr(a,':') : NULL)) *b++=0;
        if (!strcmp(step,"deny") || !strcmp(step,"allow")) {
            int e=try_connect(atoi(a)), want=!strcmp(step,"deny") ? EPERM : 0;
            printf("  connect %s: %s, want %s\n",a,e ? strerror(e) : "ok",want ? "EPERM" : "ok");
            bad|=e!=want;
        } else if (!strcmp(step,"show")) {
            int e=try_connect(atoi(a));
            printf("  connect %s: %s\n",a,e ? strerror(e) : "ok");
        } else if (!strcmp(step,"join")) {need(errno=join(a),argv[i]);
        } else if (!strcmp(step,"nojoin")) {
            int e=join(a);
            printf("  join %s: %s, want refused\n",a,e ? strerror(e) : "ok");
            bad|=!e;
        } else if (!strcmp(step,"mkdir")) {need(mkdir(a,0755) && errno!=EEXIST,argv[i]);
        } else if (!strcmp(step,"uid")) {need(setgid(atoi(a)) || setuid(atoi(a)),argv[i]);
        } else if (!strcmp(step,"open")) {slurp(a);
        } else if (!strcmp(step,"put")) {put(a,b ? b : "new\n");
        } else if (!strcmp(step,"rename")) {need(rename(a,b),argv[i]);
        } else if (!strcmp(step,"link")) {need(link(a,b),argv[i]);
        } else if (!strcmp(step,"unlink")) {need(unlink(a),argv[i]);
        } else if (!strcmp(step,"wait")) {usleep(atoi(a)*1000);
        } else if (!strcmp(step,"fork")) {
            pid_t p=fork();
            if (p) {
                int st;
                waitpid(p,&st,0);
                return bad || !WIFEXITED(st) || WEXITSTATUS(st);
            }
        } else if (!strcmp(step,"race")) {
            // Another process puts a new file at the path; open it the moment it appears.
            struct stat old, now;
            need(stat(a,&old),argv[i]);
            pid_t p=fork();
            if (!p) {join("/sys/fs/cgroup");usleep(50000);_exit(rename(b,a)!=0);}
            while (stat(a,&now) || now.st_ino==old.st_ino) {}
            slurp(a);
            waitpid(p,NULL,0);
        } else if (!strcmp(step,"hold")) {held=open(a,O_RDONLY);need(held<0,argv[i]);
        } else if (!strcmp(step,"readheld")) {char c[8];need(read(held,c,8)<=0,argv[i]);
        } else if (!strcmp(step,"spawn")) {
            pid_t p=fork();
            if (!p) _exit(0);
            waitpid(p,NULL,0);
        } else if (!strcmp(step,"child-reads")) {
            int st;
            pid_t p=fork();
            if (!p) {if (join(a)) _exit(1);slurp(b);_exit(try_connect(19999)!=EPERM);}
            waitpid(p,&st,0);
            need(st,argv[i]);
        } else if (!strcmp(step,"idle")) {
            pthread_barrier_init(&gate,NULL,2);
            need(pthread_create(&idle,NULL,worker,&idle_job),argv[i]);
        } else if (!strcmp(step,"idle-sends")) {
            void *e;
            idle_job.port=atoi(a);
            pthread_barrier_wait(&gate);
            pthread_join(idle,&e);
            bad|=denied(step,(long)e);
        } else if (!strcmp(step,"in-thread") || !strcmp(step,"leader-exits")) {
            // The other steps run in a new thread, so this one stays idle or is gone.
            static struct rest r;
            pthread_t t;
            r=(struct rest){i+1,argc,argv,pthread_self(),!strcmp(step,"leader-exits")};
            need(pthread_create(&t,NULL,run_rest,&r),argv[i]);
            if (r.leader_exits) pthread_exit(NULL);
            pthread_join(t,NULL);
        } else if (!strcmp(step,"thread-reads")) {
            pthread_t t;
            need(pthread_create(&t,NULL,reader,a),argv[i]);
            pthread_join(t,NULL);
        } else if (!strncmp(step,"thread",6)) {
            pthread_t t; void *e;
            struct job j={step,atoi(b)};
            pthread_barrier_init(&gate,NULL,2);
            need(pthread_create(&t,NULL,worker,&j),argv[i]);
            slurp(a);
            pthread_barrier_wait(&gate);
            pthread_join(t,&e);
            bad|=denied(step,(long)e);
        } else if (!strncmp(step,"ring",4)) {bad|=denied(step,ring_connect(!strcmp(step,"ring-poll"),a,atoi(b)));
        } else if (!strcmp(step,"clone-vm")) {
            static char stack[65536];
            int st, port=atoi(b);
            pid_t p=clone(same_memory,stack+sizeof(stack),CLONE_VM|SIGCHLD,&port);
            need(p<0,argv[i]);
            slurp(a);
            __atomic_store_n(&shared,1,__ATOMIC_SEQ_CST);
            waitpid(p,&st,0);
            bad|=denied(step,WEXITSTATUS(st));
        } else {fprintf(stderr,"unknown step %s\n",argv[i]);return 3;}
    }
    return bad;
}
int main(int argc,char **argv) {
    setvbuf(stdout,NULL,_IOLBF,0);
    return steps(1,argc,argv);
}
