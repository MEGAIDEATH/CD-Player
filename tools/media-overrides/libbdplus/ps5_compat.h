/* UHD Player: gettimeofday is hidden by -D_POSIX_C_SOURCE=200112L on FreeBSD. */
struct timeval;
struct timezone;
int gettimeofday(struct timeval *, struct timezone *);
