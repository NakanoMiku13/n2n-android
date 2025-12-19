/**
 * config.h - Android build configuration for n2n
 *
 * This file replaces the autoconf-generated config.h for Android builds.
 */

#ifndef N2N_CONFIG_H
#define N2N_CONFIG_H

/* Package information */
#define PACKAGE_VERSION "3.0.0"
#define PACKAGE_BUILDDATE __DATE__
#define PACKAGE_NAME "n2n"
#define PACKAGE_TARNAME "n2n"
#define PACKAGE_STRING "n2n 3.0.0"
#define PACKAGE_BUGREPORT "https://github.com/ntop/n2n/issues"
#define PACKAGE_URL "https://github.com/ntop/n2n"

/* Build info */
#define GIT_RELEASE ""
#define PACKAGE_OSNAME "Android"

/* Feature flags for Android */

/* We don't have these on Android by default */
/* #undef HAVE_LIBCRYPTO */
/* #undef HAVE_ZSTD */
/* #undef HAVE_MINIUPNP */
/* #undef HAVE_NATPMP */
/* #undef HAVE_LIBCAP */
/* #undef HAVE_PTHREAD */

/* Android-specific defines */
#define __ANDROID__ 1

/* n2n features */
/* N2N_HAVE_TCP is already defined in n2n.h */

/* Disable daemon mode on Android */
/* #undef N2N_HAVE_DAEMON */

/* Skip multicast peer discovery (simplifies Android build) */
#define SKIP_MULTICAST_PEERS_DISCOVERY 1

#endif /* N2N_CONFIG_H */
