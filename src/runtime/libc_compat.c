/*
 * UHD Player - C library functions the PS5 system libc lacks, needed by the
 * static media libraries (libarchive, fontconfig, HarfBuzz, libiconv,
 * libgpg-error, libdvdread). Each is the smallest correct behaviour for an
 * app that runs in the "C" locale and has no user database or fstab.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <errno.h>
#include <fcntl.h>
#include <fstab.h>
#include <langinfo.h>
#include <locale.h>
#include <pthread.h>
#include <pwd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* ---- locale: only "C" exists, so every handle is the same one ---- */
static int c_locale_tag;
#define C_LOCALE ((locale_t)&c_locale_tag)

locale_t newlocale(int mask, const char *name, locale_t base)
{
    (void)mask;
    (void)base;
    if (name && name[0] && strcmp(name, "C") != 0 && strcmp(name, "POSIX") != 0)
    {
        errno = ENOENT;
        return (locale_t)0;
    }
    return C_LOCALE;
}

locale_t uselocale(locale_t locale)
{
    (void)locale;
    return C_LOCALE;
}

int freelocale(locale_t locale)
{
    (void)locale;
    return 0;
}

char *nl_langinfo(nl_item item)
{
    (void)item;
    return (char *)"UTF-8"; /* only CODESET is asked for (libiconv) */
}

int ___mb_cur_max(void)
{
    return 1;
}

/* ---- users and mounts: none ---- */
struct passwd *getpwnam(const char *name)
{
    (void)name;
    errno = ENOENT;
    return NULL;
}

struct passwd *getpwuid(uid_t uid)
{
    (void)uid;
    errno = ENOENT;
    return NULL;
}

struct fstab *getfsfile(const char *name)
{
    (void)name;
    return NULL;
}

/* ---- time ---- */
static pthread_mutex_t time_lock = PTHREAD_MUTEX_INITIALIZER;

struct tm *localtime_r(const time_t *clock, struct tm *result)
{
    pthread_mutex_lock(&time_lock);
    struct tm *shared = localtime(clock);
    if (shared)
        *result = *shared;
    pthread_mutex_unlock(&time_lock);
    return shared ? result : NULL;
}

/* Days since 1970-01-01 for a proleptic Gregorian date (H. Hinnant's algorithm). */
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

time_t timegm(struct tm *tm)
{
    int64_t year = (int64_t)tm->tm_year + 1900;
    int64_t month = tm->tm_mon;
    year += month / 12;
    month %= 12;
    if (month < 0)
    {
        month += 12;
        --year;
    }
    const int64_t days = days_from_civil(year, (unsigned)month + 1, 1) + tm->tm_mday - 1;
    const int64_t seconds = days * 86400 + (int64_t)tm->tm_hour * 3600 + (int64_t)tm->tm_min * 60 + tm->tm_sec;
    const time_t t = (time_t)seconds;
    pthread_mutex_lock(&time_lock);
    struct tm *normal = gmtime(&t);
    if (normal)
        *tm = *normal;
    pthread_mutex_unlock(&time_lock);
    return t;
}

/* ---- temporary files ---- */
int mkostemp(char *pattern, int flags)
{
    const size_t length = strlen(pattern);
    if (length < 6 || strcmp(pattern + length - 6, "XXXXXX") != 0)
    {
        errno = EINVAL;
        return -1;
    }
    static const char letters[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    uint64_t seed = (uint64_t)time(NULL) ^ (uint64_t)(uintptr_t)pattern ^ ((uint64_t)getpid() << 16);
    for (int attempt = 0; attempt < 100; ++attempt)
    {
        for (size_t i = 0; i < 6; ++i)
        {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            pattern[length - 6 + i] = letters[(seed >> 33) % (sizeof(letters) - 1)];
        }
        const int fd = open(pattern, O_RDWR | O_CREAT | O_EXCL | (flags & ~O_ACCMODE), 0600);
        if (fd >= 0 || errno != EEXIST)
            return fd;
    }
    errno = EEXIST;
    return -1;
}

FILE *tmpfile(void)
{
    /* No shared temporary directory exists for apps; callers handle NULL. */
    errno = ENOSYS;
    return NULL;
}
