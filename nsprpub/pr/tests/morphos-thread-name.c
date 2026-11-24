/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/* Standalone MorphOS regression: argument 1 expects this fix; 0 checks the
 * original library. Link against the actual NSPR and libnix pthread libraries. */
/* One real NSPR worker; compare internal full name with copied native name. */
#define _GNU_SOURCE 1
#include <prinit.h>
#include <prthread.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <exec/tasks.h>
#include <proto/exec.h>

struct Result { unsigned checks,failures; int candidate; };
static void check(struct Result *r,const char *label,int ok)
{
    ++r->checks;if(!ok)++r->failures;
    printf("{\"check\":%u,\"label\":\"%s\",\"pass\":%s}\n",r->checks,label,ok?"true":"false");
}
static int native_name(char out[64])
{
    memset(out,0,64);
    return pthread_getname_np(pthread_self(),out,64)==0 && memchr(out,0,64)!=NULL;
}
static void PR_CALLBACK worker(void *arg)
{
    struct Result *r=arg;
    char initial[64],actual[64],source[101]="MediaStreamGrph",expected[64];
    PRThread *self=PR_GetCurrentThread();
    const char *stored;
    int initialOK=native_name(initial);
    check(r,"native-initial",initialOK);
    if(!initialOK)return;
    check(r,"short-set",PR_SetCurrentThreadName(source)==PR_SUCCESS);
    memset(source,'x',strlen(source));
    stored=PR_GetThreadName(self);
    check(r,"internal-short-copy",stored && !strcmp(stored,"MediaStreamGrph"));
    check(r,"native-short",native_name(actual) &&
          !strcmp(actual,r->candidate?"MediaStreamGrph":initial));
    memset(source,'L',100);source[100]=0;
    check(r,"long-set",PR_SetCurrentThreadName(source)==PR_SUCCESS);
    stored=PR_GetThreadName(self);
    check(r,"internal-long-full",stored && strlen(stored)==100 && !memcmp(stored,source,101));
    memset(source,'Z',100);
    memset(expected,'L',63);expected[31]='~';expected[63]=0;
    check(r,"native-long",native_name(actual) &&
          !strcmp(actual,r->candidate?expected:initial));
}
int main(int argc,char **argv)
{
    struct Result result={0,0,0};
    struct Task *task=FindTask(NULL);
    char before[128]={0},after[128]={0};
    ULONG n1,n2;
    PRThread *child;
    const char *stored;
    if(argc!=2 || (strcmp(argv[1],"0") && strcmp(argv[1],"1")) || !task)return 20;
    result.candidate=atoi(argv[1]);
    n1=NewGetTaskAttrsA(task,before,sizeof(before),TASKINFOTYPE_NAMECOPY,NULL);
    PR_Init(PR_USER_THREAD,PR_PRIORITY_NORMAL,0);
    check(&result,"primordial-set",PR_SetCurrentThreadName("OwnedMain")==PR_SUCCESS);
    stored=PR_GetThreadName(PR_GetCurrentThread());
    check(&result,"primordial-internal",stored && !strcmp(stored,"OwnedMain"));
    child=PR_CreateThread(PR_USER_THREAD,worker,&result,PR_PRIORITY_NORMAL,
                          PR_GLOBAL_THREAD,PR_JOINABLE_THREAD,0);
    if(!child){puts("{\"failure\":\"PR_CreateThread\"}");return 20;}
    if(PR_JoinThread(child)!=PR_SUCCESS){puts("{\"failure\":\"PR_JoinThread\"}");return 20;}
    check(&result,"create-join",1);
    check(&result,"cleanup",PR_Cleanup()==PR_SUCCESS);
    n2=NewGetTaskAttrsA(task,after,sizeof(after),TASKINFOTYPE_NAMECOPY,NULL);
    check(&result,"primordial-native-unchanged",n1>0 && n2==n1 && !memcmp(before,after,sizeof(before)));
    printf("{\"complete\":true,\"candidate\":%s,\"checks\":%u,\"failures\":%u}\n",
           result.candidate?"true":"false",result.checks,result.failures);
    return result.failures?20:0;
}
