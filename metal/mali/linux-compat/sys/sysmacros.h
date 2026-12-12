/* Darwin has no sys/sysmacros.h. sys/types.h already provides the macros on
 * Apple platforms; provide the Linux-shaped fallback only if it does not. */
#ifndef _SYS_SYSMACROS_H
#define _SYS_SYSMACROS_H
#include <sys/types.h>
#ifndef major
#define major(dev) ((unsigned)(((dev) >> 8) & 0xfff))
#endif
#ifndef minor
#define minor(dev) ((unsigned)(((dev) & 0xff) | (((dev) >> 12) & 0xfff00)))
#endif
#ifndef makedev
#define makedev(ma, mi) (((ma) << 8) | ((mi) & 0xff) | (((mi) & ~0xff) << 12))
#endif
#endif
