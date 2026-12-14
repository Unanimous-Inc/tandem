// The host method ids: one table for the runtime and the compiler.
//
// A method call on a host object (a string, an array, `fs`, `os`, a socket...)
// is dispatched on an integer id. The runtime and the compiler both have to
// agree on that integer, and they used to each spell the list out: one in
// runtime/tandem.h, one in compiler/builtins.c. They drifted. Adding an fs
// method cost three attempts tonight because the free-looking number in one
// enum was taken in the other, and the failures were a wrong return type, a
// duplicate case and an "unknown host method" panic, none of which pointed at
// the cause.
//
// So: the list lives here, both sides include this file, and each side asserts
// the values it depends on. Ids are grouped into contiguous ranges by family,
// and each range has a M_<FAMILY>_MIN / M_<FAMILY>_MAX pair that its dispatch
// uses to route an id. **To add a method to an existing family, take the next
// number inside that family's range; if the range is full, take the next whole
// free block from the free list below, give it a name, and add it to the
// dispatcher's range test.** Do not pick a number by eye.
//
// Free blocks today: 265..266, and 283..299. 500..519 is gzip, 520.. is
// unassigned. 281..282 are the scanning reads (fs.scanLoad/scanRelease), a
// second fs block because the first is full.
//
// This file is included by both programs, so it must not depend on anything
// else: plain enum, no includes.

#ifndef TANDEM_HOSTMETHODS_H
#define TANDEM_HOSTMETHODS_H

enum {
    // string methods 1..23
    M_STR_UPPER = 1, M_STR_LOWER, M_STR_TRIM, M_STR_SLICE, M_STR_INCLUDES,
    M_STR_STARTS, M_STR_ENDS, M_STR_INDEXOF, M_STR_SPLIT, M_STR_CHARAT,
    M_STR_CHARCODE, M_STR_REPLACE, M_STR_REPEAT, M_STR_CONCAT, M_STR_AT,
    M_STR_SUBSTR, M_STR_PADSTART, M_STR_PADEND, M_STR_TRIMSTART, M_STR_TRIMEND,
    M_STR_LASTINDEXOF, M_STR_TOSTRING, M_STR_REPLACEALL,

    // array methods 24..44
    M_ARR_PUSH, M_ARR_POP, M_ARR_SHIFT, M_ARR_UNSHIFT, M_ARR_MAP, M_ARR_FILTER,
    M_ARR_REDUCE, M_ARR_FOREACH, M_ARR_JOIN, M_ARR_INCLUDES, M_ARR_INDEXOF,
    M_ARR_SLICE, M_ARR_CONCAT, M_ARR_SORT, M_ARR_REVERSE, M_ARR_FIND,
    M_ARR_SOME, M_ARR_EVERY, M_ARR_AT, M_ARR_FLAT, M_ARR_FILL,

    // host: Math 45..60
    M_MATH_FLOOR, M_MATH_CEIL, M_MATH_ROUND, M_MATH_TRUNC, M_MATH_ABS,
    M_MATH_SQRT, M_MATH_POW, M_MATH_MAX, M_MATH_MIN, M_MATH_RANDOM,
    M_MATH_SIGN, M_MATH_LOG, M_MATH_EXP, M_MATH_SIN, M_MATH_COS, M_MATH_TAN,

    // host: JSON, Date, Promise 61..66
    M_JSON_STRINGIFY, M_JSON_PARSE, M_DATE_NOW, M_PROMISE_ALL,
    M_PROMISE_RESOLVE, M_PROMISE_REJECT,

    // coroutine methods 67..69
    M_CORO_NEXT, M_CORO_SEND, M_CORO_RETURN,

    // promise instance methods 70..71
    M_PROMISE_THEN, M_PROMISE_CATCH,

    // number methods 72..75
    M_NUM_TOFIXED, M_NUM_TOSTRING, M_NUM_TOPRECISION, M_NUM_TOEXPONENTIAL,

    // boolean methods 76
    M_BOOL_TOSTRING,

    // host: base64 77..80
    M_BASE64_ENCODE, M_BASE64_DECODE, M_BASE64_ENCODE_URL, M_BASE64_DECODE_URL,

    // host: crypto 81..94
    M_CRYPTO_MD5, M_CRYPTO_SHA1, M_CRYPTO_SHA256, M_CRYPTO_SHA512, M_CRYPTO_HASH,
    M_CRYPTO_HMAC, M_CRYPTO_PBKDF2, M_CRYPTO_RANDOM_BYTES, M_CRYPTO_RANDOM_HEX,
    M_CRYPTO_RANDOM_INT, M_CRYPTO_UUID, M_CRYPTO_AES_ENCRYPT, M_CRYPTO_AES_DECRYPT,
    M_CRYPTO_EQUAL,

    // extended string methods 95..98 (Unicode-aware surface)
    M_STR_BYTELENGTH, M_STR_CODEPOINTS, M_STR_CODEPOINTAT, M_STR_GRAPHEMES,

    // host: memory 99..107
    M_MEM_ALLOC, M_MEM_FREE, M_MEM_READ, M_MEM_WRITE, M_MEM_READ_STRING,
    M_MEM_WRITE_STRING, M_MEM_SIZE, M_MEM_COLLECT, M_MEM_LIVE,

    // host: net 108..131 (room reserved for more)
    M_NET_LISTEN, M_NET_ACCEPT, M_NET_CONNECT, M_NET_SEND, M_NET_RECV,
    M_NET_CLOSE, M_NET_LOCAL_PORT, M_NET_SET_TIMEOUT, M_NET_UDP_BIND,
    M_NET_UDP_CONNECT, M_NET_UDP_SEND, M_NET_UDP_RECV, M_NET_RESOLVE,
    M_NET_SHUTDOWN, M_NET_PEER_ADDRESS, M_NET_LOCAL_ADDRESS,
    M_NET_SET_BROADCAST, M_NET_RESOLVE_MX, M_NET_RESOLVE_TXT, M_NET_RESOLVE_SRV,

    // host: http 132..147
    M_HTTP_REQUEST = 132, M_HTTP_GET, M_HTTP_POST, M_HTTP_LISTEN, M_HTTP_SERVE,
    M_HTTP_SERVE_ONCE, M_HTTP_URL_ENCODE, M_HTTP_URL_DECODE, M_HTTP_PUT,
    M_HTTP_PATCH, M_HTTP_DELETE, M_HTTP_HEAD,

    // host: ws 148..155
    M_WS_CONNECT = 148, M_WS_ACCEPT, M_WS_SEND, M_WS_SEND_BINARY, M_WS_RECV,
    M_WS_PING, M_WS_CLOSE, M_WS_IS_OPEN,

    // host: h2 156..163
    M_H2_CONNECT = 156, M_H2_REQUEST, M_H2_READ, M_H2_CLOSE,

    // host: fs 164..203 (POSIX filesystem; synchronous, fd-based variants)
    M_FS_READ_FILE = 164, M_FS_READ_FILE_BYTES, M_FS_WRITE_FILE,
    M_FS_APPEND_FILE, M_FS_EXISTS, M_FS_STAT, M_FS_LSTAT, M_FS_ACCESS,
    M_FS_MKDIR, M_FS_MKDTEMP, M_FS_READDIR, M_FS_RMDIR, M_FS_RM,
    M_FS_UNLINK, M_FS_RENAME, M_FS_COPY_FILE, M_FS_CP, M_FS_REALPATH,
    M_FS_READLINK, M_FS_SYMLINK, M_FS_LINK, M_FS_CHMOD, M_FS_CHOWN,
    M_FS_LCHOWN, M_FS_UTIMES, M_FS_LUTIMES, M_FS_TRUNCATE, M_FS_OPEN,
    M_FS_CLOSE, M_FS_READ, M_FS_READ_BYTES, M_FS_WRITE, M_FS_FSTAT,
    M_FS_FSYNC, M_FS_FDATASYNC, M_FS_FTRUNCATE, M_FS_FCHMOD, M_FS_FCHOWN,
    M_FS_FUTIMES, M_FS_LSEEK,

    // extended surface 204..211
    M_FS_STATFS = 204, M_FS_READV, M_FS_WRITEV, M_FS_GLOB, M_FS_CONSTANTS,
    M_FS_WATCH, M_FS_WATCH_READ, M_FS_WATCH_CLOSE,

    // scanning reads 281..282: a second fs block, because 164..254 is full
    M_FS_SCAN_LOAD = 281, M_FS_SCAN_RELEASE,

    // regexp methods 255..261
    M_REGEX_TEST = 255, M_REGEX_EXEC, M_REGEX_MATCH, M_REGEX_MATCH_ALL,
    M_REGEX_REPLACE, M_REGEX_SPLIT, M_REGEX_TOSTRING,

    // string helpers that accept a regexp 262..263
    M_STR_MATCH = 262, M_STR_MATCH_ALL,

    // process and POSIX extras 212..226
    M_FS_CWD = 212, M_FS_CHDIR, M_FS_UMASK, M_FS_SYNC, M_FS_SYNCFS,
    M_FS_FALLOCATE, M_FS_MKFIFO, M_FS_GETXATTR, M_FS_SETXATTR, M_FS_LISTXATTR,
    M_FS_REMOVEXATTR, M_FS_FGETXATTR, M_FS_FSETXATTR, M_FS_FLISTXATTR,
    M_FS_FREMOVEXATTR,

    // directory handles 227
    M_FS_OPENDIR = 227,

    // asynchronous (promise-returning) forms 228..254
    M_FS_ASYNC_MIN = 228,
    M_FS_READ_FILE_ASYNC = 228, M_FS_READ_FILE_BYTES_ASYNC,
    M_FS_WRITE_FILE_ASYNC, M_FS_APPEND_FILE_ASYNC, M_FS_STAT_ASYNC,
    M_FS_LSTAT_ASYNC, M_FS_READDIR_ASYNC, M_FS_MKDIR_ASYNC,
    M_FS_MKDTEMP_ASYNC, M_FS_UNLINK_ASYNC, M_FS_RENAME_ASYNC,
    M_FS_REALPATH_ASYNC, M_FS_READLINK_ASYNC, M_FS_CHMOD_ASYNC,
    M_FS_TRUNCATE_ASYNC, M_FS_OPEN_ASYNC, M_FS_CLOSE_ASYNC, M_FS_READ_ASYNC,
    M_FS_READ_BYTES_ASYNC, M_FS_WRITE_ASYNC, M_FS_FSTAT_ASYNC, M_FS_FSYNC_ASYNC,
    M_FS_FTRUNCATE_ASYNC, M_FS_STATFS_ASYNC, M_FS_RM_ASYNC, M_FS_ACCESS_ASYNC,
    M_FS_COPY_FILE_ASYNC,
    // The last id in the async block. The synchronous ids 212..227 sit below it
    // and the new fs block is above it, so the dispatcher has to test the top
    // of this range, not just the bottom.
    M_FS_ASYNC_MAX = 254,

    // promise combinators added after the first ranges were fixed 264..266
    M_PROMISE_ALL_SETTLED = 264, M_PROMISE_RACE, M_PROMISE_ANY,

    // host extras 267..279: Date formatting, Object/Array statics, env
    M_DATE_PARSE = 267, M_DATE_TO_ISO, M_DATE_UTC,
    M_OBJ_KEYS, M_OBJ_VALUES, M_OBJ_ENTRIES, M_OBJ_HASOWN, M_OBJ_ASSIGN,
    M_OBJ_FROM_ENTRIES, M_ARR_ISARRAY,
    M_ENV_GET, M_ENV_HAS, M_ENV_ALL,
    M_ARR_FROM = 280,

    // host: gzip 500..503 (compression and decompression)
    M_GZIP_COMPRESS = 500, M_GZIP_DECOMPRESS,
    M_GZIP_MAX = 519,

    // host: os 300..399. Process, system and command APIs: the C/POSIX
    // process surface and the Node `process`, `os` and `child_process` shapes.
    M_OS_MIN = 300,
    // process identity, credentials, priority, limits
    M_OS_GETPID = 300, M_OS_GETPPID, M_OS_GETPGRP, M_OS_GETPGID, M_OS_SETPGID,
    M_OS_GETSID, M_OS_SETSID, M_OS_GETUID, M_OS_GETEUID, M_OS_GETGID,
    M_OS_GETEGID, M_OS_GETGROUPS, M_OS_SETUID, M_OS_SETEUID, M_OS_SETGID,
    M_OS_SETEGID, M_OS_SETGROUPS, M_OS_GETLOGIN, M_OS_UNAME, M_OS_HOSTNAME,
    M_OS_CWD, M_OS_CHDIR, M_OS_UMASK, M_OS_NICE, M_OS_GETPRIORITY,
    M_OS_SETPRIORITY, M_OS_UPTIME, M_OS_LOADAVG, M_OS_TOTALMEM, M_OS_FREEMEM,
    M_OS_CPUS, M_OS_AVAILABLE_PARALLELISM, M_OS_CPU_USAGE, M_OS_MEMORY_USAGE,
    M_OS_RESOURCE_USAGE, M_OS_TIMES, M_OS_USER_INFO, M_OS_NETWORK_INTERFACES,
    M_OS_HRTIME, M_OS_ENDIANNESS, M_OS_TYPE, M_OS_MACHINE, M_OS_KERNEL_RELEASE,
    M_OS_KERNEL_VERSION, M_OS_SYSCONF, M_OS_GETRLIMIT, M_OS_SETRLIMIT,
    M_OS_GETRUSAGE,
    // process control and signals
    M_OS_EXIT, M_OS_ABORT, M_OS_KILL, M_OS_RAISE, M_OS_SIGNAL, M_OS_ON_SIGNAL,
    M_OS_OFF_SIGNAL, M_OS_PENDING_SIGNALS, M_OS_SIGPROCMASK, M_OS_ALARM,
    M_OS_PAUSE, M_OS_SET_EXIT_CODE,
    // environment
    M_OS_GETENV, M_OS_SETENV, M_OS_UNSETENV, M_OS_CLEARENV, M_OS_ENVIRON,
    // commands, children and descriptors
    M_OS_SYSTEM, M_OS_POPEN, M_OS_PCLOSE, M_OS_EXEC_SYNC, M_OS_EXEC_FILE_SYNC,
    M_OS_SPAWN_SYNC, M_OS_EXEC, M_OS_EXEC_FILE, M_OS_SPAWN, M_OS_SPAWN_ATTACHED,
    M_OS_FORK, M_OS_EXECV, M_OS_EXECVE, M_OS_EXECVP, M_OS_EXECVPE, M_OS_EXECL,
    M_OS_EXECLP, M_OS_WAIT, M_OS_WAITPID, M_OS_PIPE, M_OS_DUP, M_OS_DUP2,
    M_OS_CLOSE,
    // helpers
    M_OS_DECODE_STATUS, M_OS_SETHOSTNAME, M_OS_SET_TITLE, M_OS_EMIT_WARNING,
    M_OS_HRTIME_BIGINT,
    M_OS_NEXT_TICK, M_OS_ON_EXIT, M_OS_ISATTY, M_OS_TTYNAME, M_OS_GETPWNAM,
    M_OS_GETPWUID, M_OS_GETGRNAM, M_OS_GETGRGID, M_OS_CONSTRAINED_MEMORY,
    M_OS_AVAILABLE_MEMORY, M_OS_LOAD_ENV_FILE, M_OS_HOMEDIR, M_OS_TMPDIR,
    M_OS_MAX = 499,
};

#endif
