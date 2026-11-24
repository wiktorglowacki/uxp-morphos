#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <exec/libraries.h>
#include <proto/exec.h>
#include "seccomon.h"
#include "secport.h"

#ifdef RNG_TEST_MISSING
static struct Library *MissingRandomLibrary(CONST_STRPTR name, ULONG version)
{
    (void)name;
    (void)version;
    return NULL;
}
#define OpenLibrary MissingRandomLibrary
#endif
#include "../../lib/freebl/morphos_urandom.c"

unsigned long __stack = 1024 * 1024;
static int savedError;
void PORT_SetError(int value) { savedError = value; }
SECStatus RNG_RandomUpdate(const void *data, size_t length)
{
    (void)data;
    (void)length;
    return SECSuccess;
}

int main(void)
{
    unsigned char first[1024];
#ifndef RNG_TEST_MISSING
    unsigned char second[1024];
#endif
    FILE *out;
    size_t got;
    memset(first, 0xa5, sizeof(first));
    got = RNG_SystemRNG(first, sizeof(first));
#ifdef RNG_TEST_MISSING
    out = fopen("PROGDIR:rng-missing.txt", "w");
    assert(out);
    assert(got == 0 && savedError == SEC_ERROR_NEED_RANDOM);
    for (size_t i = 0; i < sizeof(first); i++) assert(first[i] == 0xa5);
    fprintf(out, "RNG-REPAIR-MISSING-PASS unavailable OS service fails closed\n");
#else
    out = fopen("PROGDIR:rng-service.txt", "w");
    assert(out);
    assert(got == sizeof(first));
    assert(RNG_SystemRNG(second, sizeof(second)) == sizeof(second));
    assert(memcmp(first, second, sizeof(first)) != 0);
    RNG_SystemInfoForRNG();
    fprintf(out, "RNG-REPAIR-SERVICE-PASS OS random.library size=%lu; entropy quality not measured\n", (unsigned long)got);
#endif
    fclose(out);
    return 0;
}
