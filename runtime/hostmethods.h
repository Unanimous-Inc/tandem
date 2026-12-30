// Host method and builtin-contract ids, shared verbatim by the runtime and the
// compiler. This is the single copy: compiler/builtins.c includes it too, so an
// id cannot drift between the two sides without a compile error.
#ifndef TANDEM_HOSTMETHODS_H
#define TANDEM_HOSTMETHODS_H

// The dynamic-library contract, in the one header both halves read.
//
// A `tandem build --shared` library carries one NUL-terminated text block,
// exported as `tdm_manifest`, that a loader reads out of the *file* before it
// runs a line of the library's code: the magic line below, the ABI number, the
// runtime version the library was built against, and one line per export with
// its signature. `TDM_DYN_ABI` is bumped whenever the calling convention or the
// manifest's meaning changes, and a library whose number differs is refused --
// which is the difference between a typed error and a crash.
#define TDM_DYN_MAGIC "TDMDBI1"
#define TDM_DYN_ABI 1

// The C-ABI module contract (docs/c-abi-modules.md), the same shape with its
// own magic so the two loaders cannot mistake one file for the other.
#define TDM_CABI_MAGIC "TDMCAB1"
#define TDM_CABI 2

// One list, expanded three ways: into the enum below, into the name-to-id table
// tests/hostids.c walks, and into the per-family assertions at the foot of this
// file. Every name carries its value explicitly, so a number reused by two
// entries is visible in review instead of being implied by where a line sits in
// an implicit run. Names ending _MIN, _MAX or _LAST are range sentinels and are
// allowed to alias the first or last id of the range they bound.
#define TANDEM_HOST_ID_LIST(X) \
    /* string methods 1..23 */ \
    X(M_STR_UPPER, 1) \
    X(M_STR_LOWER, 2) \
    X(M_STR_TRIM, 3) \
    X(M_STR_SLICE, 4) \
    X(M_STR_INCLUDES, 5) \
    X(M_STR_STARTS, 6) \
    X(M_STR_ENDS, 7) \
    X(M_STR_INDEXOF, 8) \
    X(M_STR_SPLIT, 9) \
    X(M_STR_CHARAT, 10) \
    X(M_STR_CHARCODE, 11) \
    X(M_STR_REPLACE, 12) \
    X(M_STR_REPEAT, 13) \
    X(M_STR_CONCAT, 14) \
    X(M_STR_AT, 15) \
    X(M_STR_SUBSTR, 16) \
    X(M_STR_PADSTART, 17) \
    X(M_STR_PADEND, 18) \
    X(M_STR_TRIMSTART, 19) \
    X(M_STR_TRIMEND, 20) \
    X(M_STR_LASTINDEXOF, 21) \
    X(M_STR_TOSTRING, 22) \
    X(M_STR_REPLACEALL, 23) \
    /* array methods 24..44 */ \
    X(M_ARR_PUSH, 24) \
    X(M_ARR_POP, 25) \
    X(M_ARR_SHIFT, 26) \
    X(M_ARR_UNSHIFT, 27) \
    X(M_ARR_MAP, 28) \
    X(M_ARR_FILTER, 29) \
    X(M_ARR_REDUCE, 30) \
    X(M_ARR_FOREACH, 31) \
    X(M_ARR_JOIN, 32) \
    X(M_ARR_INCLUDES, 33) \
    X(M_ARR_INDEXOF, 34) \
    X(M_ARR_SLICE, 35) \
    X(M_ARR_CONCAT, 36) \
    X(M_ARR_SORT, 37) \
    X(M_ARR_REVERSE, 38) \
    X(M_ARR_FIND, 39) \
    X(M_ARR_SOME, 40) \
    X(M_ARR_EVERY, 41) \
    X(M_ARR_AT, 42) \
    X(M_ARR_FLAT, 43) \
    X(M_ARR_FILL, 44) \
    /* host: Math 45..60 */ \
    X(M_MATH_FLOOR, 45) \
    X(M_MATH_CEIL, 46) \
    X(M_MATH_ROUND, 47) \
    X(M_MATH_TRUNC, 48) \
    X(M_MATH_ABS, 49) \
    X(M_MATH_SQRT, 50) \
    X(M_MATH_POW, 51) \
    X(M_MATH_MAX, 52) \
    X(M_MATH_MIN, 53) \
    X(M_MATH_RANDOM, 54) \
    X(M_MATH_SIGN, 55) \
    X(M_MATH_LOG, 56) \
    X(M_MATH_EXP, 57) \
    X(M_MATH_SIN, 58) \
    X(M_MATH_COS, 59) \
    X(M_MATH_TAN, 60) \
    /* host: JSON, Date, Promise 61..66 */ \
    X(M_JSON_STRINGIFY, 61) \
    X(M_JSON_PARSE, 62) \
    X(M_DATE_NOW, 63) \
    X(M_PROMISE_ALL, 64) \
    X(M_PROMISE_RESOLVE, 65) \
    X(M_PROMISE_REJECT, 66) \
    /* coroutine methods 67..69 */ \
    X(M_CORO_NEXT, 67) \
    X(M_CORO_SEND, 68) \
    X(M_CORO_RETURN, 69) \
    /* promise instance methods 70..71 */ \
    X(M_PROMISE_THEN, 70) \
    X(M_PROMISE_CATCH, 71) \
    /* number methods 72..75 */ \
    X(M_NUM_TOFIXED, 72) \
    X(M_NUM_TOSTRING, 73) \
    X(M_NUM_TOPRECISION, 74) \
    X(M_NUM_TOEXPONENTIAL, 75) \
    /* boolean methods 76 */ \
    X(M_BOOL_TOSTRING, 76) \
    /* host: base64 77..80 */ \
    X(M_BASE64_ENCODE, 77) \
    X(M_BASE64_DECODE, 78) \
    X(M_BASE64_ENCODE_URL, 79) \
    X(M_BASE64_DECODE_URL, 80) \
    /* host: crypto 81..94 */ \
    X(M_CRYPTO_MD5, 81) \
    X(M_CRYPTO_SHA1, 82) \
    X(M_CRYPTO_SHA256, 83) \
    X(M_CRYPTO_SHA512, 84) \
    X(M_CRYPTO_HASH, 85) \
    X(M_CRYPTO_HMAC, 86) \
    X(M_CRYPTO_PBKDF2, 87) \
    X(M_CRYPTO_RANDOM_BYTES, 88) \
    X(M_CRYPTO_RANDOM_HEX, 89) \
    X(M_CRYPTO_RANDOM_INT, 90) \
    X(M_CRYPTO_UUID, 91) \
    X(M_CRYPTO_AES_ENCRYPT, 92) \
    X(M_CRYPTO_AES_DECRYPT, 93) \
    X(M_CRYPTO_EQUAL, 94) \
    /* extended string methods 95..98 (Unicode-aware surface) */ \
    X(M_STR_BYTELENGTH, 95) \
    X(M_STR_CODEPOINTS, 96) \
    X(M_STR_CODEPOINTAT, 97) \
    X(M_STR_GRAPHEMES, 98) \
    /* host: memory 99..107 */ \
    X(M_MEM_ALLOC, 99) \
    X(M_MEM_FREE, 100) \
    X(M_MEM_READ, 101) \
    X(M_MEM_WRITE, 102) \
    X(M_MEM_READ_STRING, 103) \
    X(M_MEM_WRITE_STRING, 104) \
    X(M_MEM_SIZE, 105) \
    X(M_MEM_COLLECT, 106) \
    X(M_MEM_LIVE, 107) \
    /* host: net 108..131 (room reserved for more) */ \
    X(M_NET_LISTEN, 108) \
    X(M_NET_ACCEPT, 109) \
    X(M_NET_CONNECT, 110) \
    X(M_NET_SEND, 111) \
    X(M_NET_RECV, 112) \
    X(M_NET_CLOSE, 113) \
    X(M_NET_LOCAL_PORT, 114) \
    X(M_NET_SET_TIMEOUT, 115) \
    X(M_NET_UDP_BIND, 116) \
    X(M_NET_UDP_CONNECT, 117) \
    X(M_NET_UDP_SEND, 118) \
    X(M_NET_UDP_RECV, 119) \
    X(M_NET_RESOLVE, 120) \
    X(M_NET_SHUTDOWN, 121) \
    X(M_NET_PEER_ADDRESS, 122) \
    X(M_NET_LOCAL_ADDRESS, 123) \
    X(M_NET_SET_BROADCAST, 124) \
    X(M_NET_RESOLVE_MX, 125) \
    X(M_NET_RESOLVE_TXT, 126) \
    X(M_NET_RESOLVE_SRV, 127) \
    /* the last four ids of the net range 108..131 */ \
    X(M_NET_ISIP, 128) \
    X(M_NET_ISIPV4, 129) \
    X(M_NET_ISIPV6, 130) \
    X(M_NET_SEND_BYTES, 131) \
    /* host: net, second block 1200..1239. The range 108..131 is full and the */ \
    /* ops below are one family, so they take a block of their own rather */ \
    /* than a number from another family's. */ \
    X(M_NET2_MIN, 1200) \
    X(M_NET_RECV_BYTES, 1200) \
    X(M_NET_AVAILABLE, 1201) \
    X(M_NET_IS_CONNECTED, 1202) \
    X(M_NET_SOCKET_TYPE, 1203) \
    X(M_NET_LISTEN_UNIX, 1204) \
    X(M_NET_CONNECT_UNIX, 1205) \
    X(M_NET_UDP_SEND_BYTES, 1206) \
    X(M_NET_UDP_RECV_BYTES, 1207) \
    X(M_NET_NO_DELAY, 1208) \
    X(M_NET_SET_NO_DELAY, 1209) \
    X(M_NET_KEEP_ALIVE, 1210) \
    X(M_NET_SET_KEEP_ALIVE, 1211) \
    X(M_NET_TTL, 1212) \
    X(M_NET_SET_TTL, 1213) \
    X(M_NET_RECV_BUFFER, 1214) \
    X(M_NET_SEND_BUFFER, 1215) \
    X(M_NET_SET_RECV_BUFFER, 1216) \
    X(M_NET_SET_SEND_BUFFER, 1217) \
    /* host: http 132..147 */ \
    X(M_HTTP_REQUEST, 132) \
    X(M_HTTP_GET, 133) \
    X(M_HTTP_POST, 134) \
    X(M_HTTP_LISTEN, 135) \
    X(M_HTTP_SERVE, 136) \
    X(M_HTTP_SERVE_ONCE, 137) \
    X(M_HTTP_URL_ENCODE, 138) \
    X(M_HTTP_URL_DECODE, 139) \
    X(M_HTTP_PUT, 140) \
    X(M_HTTP_PATCH, 141) \
    X(M_HTTP_DELETE, 142) \
    X(M_HTTP_HEAD, 143) \
    X(M_HTTP_STATUS_TEXT, 144) \
    X(M_HTTP_VALIDATE_HEADER_NAME, 145) \
    X(M_HTTP_VALIDATE_HEADER_VALUE, 146) \
    X(M_HTTP_DATE_HEADER, 147) \
    /* host: http, second block 1240..1269. The range 132..147 is full. */ \
    X(M_HTTP2_MIN, 1240) \
    X(M_HTTP_PARSE_DATE_HEADER, 1240) \
    X(M_HTTP_PARSE_COOKIE, 1241) \
    X(M_HTTP_HEADER, 1242) \
    X(M_HTTP_PARSE_SET_COOKIE, 1243) \
    X(M_HTTP_FORMAT_SET_COOKIE, 1244) \
    /* host: ws 148..155 */ \
    X(M_WS_CONNECT, 148) \
    X(M_WS_ACCEPT, 149) \
    X(M_WS_SEND, 150) \
    X(M_WS_SEND_BINARY, 151) \
    X(M_WS_RECV, 152) \
    X(M_WS_PING, 153) \
    X(M_WS_CLOSE, 154) \
    X(M_WS_IS_OPEN, 155) \
    /* host: h2 156..163 */ \
    X(M_H2_CONNECT, 156) \
    X(M_H2_REQUEST, 157) \
    X(M_H2_READ, 158) \
    X(M_H2_CLOSE, 159) \
    /* host: fs 164..203 (POSIX filesystem; synchronous, fd-based variants) */ \
    X(M_FS_READ_FILE, 164) \
    X(M_FS_READ_FILE_BYTES, 165) \
    X(M_FS_WRITE_FILE, 166) \
    X(M_FS_APPEND_FILE, 167) \
    X(M_FS_EXISTS, 168) \
    X(M_FS_STAT, 169) \
    X(M_FS_LSTAT, 170) \
    X(M_FS_ACCESS, 171) \
    X(M_FS_MKDIR, 172) \
    X(M_FS_MKDTEMP, 173) \
    X(M_FS_READDIR, 174) \
    X(M_FS_RMDIR, 175) \
    X(M_FS_RM, 176) \
    X(M_FS_UNLINK, 177) \
    X(M_FS_RENAME, 178) \
    X(M_FS_COPY_FILE, 179) \
    X(M_FS_CP, 180) \
    X(M_FS_REALPATH, 181) \
    X(M_FS_READLINK, 182) \
    X(M_FS_SYMLINK, 183) \
    X(M_FS_LINK, 184) \
    X(M_FS_CHMOD, 185) \
    X(M_FS_CHOWN, 186) \
    X(M_FS_LCHOWN, 187) \
    X(M_FS_UTIMES, 188) \
    X(M_FS_LUTIMES, 189) \
    X(M_FS_TRUNCATE, 190) \
    X(M_FS_OPEN, 191) \
    X(M_FS_CLOSE, 192) \
    X(M_FS_READ, 193) \
    X(M_FS_READ_BYTES, 194) \
    X(M_FS_WRITE, 195) \
    X(M_FS_FSTAT, 196) \
    X(M_FS_FSYNC, 197) \
    X(M_FS_FDATASYNC, 198) \
    X(M_FS_FTRUNCATE, 199) \
    X(M_FS_FCHMOD, 200) \
    X(M_FS_FCHOWN, 201) \
    X(M_FS_FUTIMES, 202) \
    X(M_FS_LSEEK, 203) \
    /* extended surface 204..211 */ \
    X(M_FS_STATFS, 204) \
    X(M_FS_READV, 205) \
    X(M_FS_WRITEV, 206) \
    X(M_FS_GLOB, 207) \
    X(M_FS_CONSTANTS, 208) \
    X(M_FS_WATCH, 209) \
    X(M_FS_WATCH_READ, 210) \
    X(M_FS_WATCH_CLOSE, 211) \
    /* scanning reads 281..282: a second fs block, because 164..254 is full */ \
    X(M_FS_SCAN_LOAD, 281) \
    X(M_FS_SCAN_RELEASE, 282) \
    /* the polling watcher 283..284, in the same second fs block */ \
    X(M_FS_WATCH_FILE, 283) \
    X(M_FS_UNWATCH_FILE, 284) \
    /* regexp methods 255..261 */ \
    X(M_REGEX_TEST, 255) \
    X(M_REGEX_EXEC, 256) \
    X(M_REGEX_MATCH, 257) \
    X(M_REGEX_MATCH_ALL, 258) \
    X(M_REGEX_REPLACE, 259) \
    X(M_REGEX_SPLIT, 260) \
    X(M_REGEX_TOSTRING, 261) \
    /* string helpers that accept a regexp 262..263 */ \
    X(M_STR_MATCH, 262) \
    X(M_STR_MATCH_ALL, 263) \
    /* The legacy String HTML wrappers. They have no family to join -- the */ \
    /* string blocks are full -- so they take their own at 987..999. */ \
    X(M_STR_ANCHOR, 987) \
    X(M_STR_BIG, 988) \
    X(M_STR_BLINK, 989) \
    X(M_STR_BOLD, 990) \
    X(M_STR_FIXED, 991) \
    X(M_STR_FONTCOLOR, 992) \
    X(M_STR_FONTSIZE, 993) \
    X(M_STR_ITALICS, 994) \
    X(M_STR_LINK, 995) \
    X(M_STR_SMALL, 996) \
    X(M_STR_STRIKE, 997) \
    X(M_STR_SUB, 998) \
    X(M_STR_SUP, 999) \
    /* process and POSIX extras 212..226 */ \
    X(M_FS_CWD, 212) \
    X(M_FS_CHDIR, 213) \
    X(M_FS_UMASK, 214) \
    X(M_FS_SYNC, 215) \
    X(M_FS_SYNCFS, 216) \
    X(M_FS_FALLOCATE, 217) \
    X(M_FS_MKFIFO, 218) \
    X(M_FS_GETXATTR, 219) \
    X(M_FS_SETXATTR, 220) \
    X(M_FS_LISTXATTR, 221) \
    X(M_FS_REMOVEXATTR, 222) \
    X(M_FS_FGETXATTR, 223) \
    X(M_FS_FSETXATTR, 224) \
    X(M_FS_FLISTXATTR, 225) \
    X(M_FS_FREMOVEXATTR, 226) \
    /* directory handles 227 */ \
    X(M_FS_OPENDIR, 227) \
    /* asynchronous (promise-returning) forms 228..254 */ \
    X(M_FS_ASYNC_MIN, 228) \
    X(M_FS_READ_FILE_ASYNC, 228) \
    X(M_FS_READ_FILE_BYTES_ASYNC, 229) \
    X(M_FS_WRITE_FILE_ASYNC, 230) \
    X(M_FS_APPEND_FILE_ASYNC, 231) \
    X(M_FS_STAT_ASYNC, 232) \
    X(M_FS_LSTAT_ASYNC, 233) \
    X(M_FS_READDIR_ASYNC, 234) \
    X(M_FS_MKDIR_ASYNC, 235) \
    X(M_FS_MKDTEMP_ASYNC, 236) \
    X(M_FS_UNLINK_ASYNC, 237) \
    X(M_FS_RENAME_ASYNC, 238) \
    X(M_FS_REALPATH_ASYNC, 239) \
    X(M_FS_READLINK_ASYNC, 240) \
    X(M_FS_CHMOD_ASYNC, 241) \
    X(M_FS_TRUNCATE_ASYNC, 242) \
    X(M_FS_OPEN_ASYNC, 243) \
    X(M_FS_CLOSE_ASYNC, 244) \
    X(M_FS_READ_ASYNC, 245) \
    X(M_FS_READ_BYTES_ASYNC, 246) \
    X(M_FS_WRITE_ASYNC, 247) \
    X(M_FS_FSTAT_ASYNC, 248) \
    X(M_FS_FSYNC_ASYNC, 249) \
    X(M_FS_FTRUNCATE_ASYNC, 250) \
    X(M_FS_STATFS_ASYNC, 251) \
    X(M_FS_RM_ASYNC, 252) \
    X(M_FS_ACCESS_ASYNC, 253) \
    X(M_FS_COPY_FILE_ASYNC, 254) \
    /* The last id in the async block: the synchronous ids 212..227 sit below it */ \
    /* and the new fs block is above it, so routing has to test the top too. */ \
    X(M_FS_ASYNC_MAX, 254) \
    /* An async form that arrived after 228..254 filled: it gets its own range */ \
    /* test in tandem_fs_method rather than a hole in a taken block. */ \
    X(M_FS_RMDIR_ASYNC, 291) \
    /* promise combinators added after the first ranges were fixed 264..266 */ \
    X(M_PROMISE_ALL_SETTLED, 264) \
    X(M_PROMISE_RACE, 265) \
    X(M_PROMISE_ANY, 266) \
    /* host extras 267..279: Date formatting, Object/Array statics, env */ \
    X(M_DATE_PARSE, 267) \
    X(M_DATE_TO_ISO, 268) \
    X(M_DATE_UTC, 269) \
    X(M_OBJ_KEYS, 270) \
    X(M_OBJ_VALUES, 271) \
    X(M_OBJ_ENTRIES, 272) \
    X(M_OBJ_HASOWN, 273) \
    X(M_OBJ_ASSIGN, 274) \
    X(M_OBJ_FROM_ENTRIES, 275) \
    X(M_ARR_ISARRAY, 276) \
    X(M_ENV_GET, 277) \
    X(M_ENV_HAS, 278) \
    X(M_ENV_ALL, 279) \
    X(M_ARR_FROM, 280) \
    /* host extras 285..299: Object.is, getOwnPropertyNames, Array.of, search */ \
    X(M_OBJ_GETOWNNAMES, 285) \
    X(M_OBJ_IS, 286) \
    X(M_ARR_OF, 287) \
    X(M_STR_SEARCH, 288) \
    X(M_OBJ_GROUPBY, 289) \
    X(M_OBJ_GETOWNDESCRIPTOR, 290) \
    /* valueOf on the two primitives that lacked one, past those blocks */ \
    X(M_NUM_VALUEOF, 293) \
    X(M_BOOL_VALUEOF, 294) \
    /* Promise.try and Promise.withResolvers, with the two settlors */ \
    X(M_PROMISE_TRY, 295) \
    X(M_PROMISE_WITH_RESOLVERS, 296) \
    X(M_PROMISE_CAP_RESOLVE, 297) \
    X(M_PROMISE_CAP_REJECT, 298) \
    /* Array.fromAsync: the promise form of Array.from */ \
    X(M_ARR_FROM_ASYNC, 299) \
    /* fs.promises for the nine names the async block had no room for. They */ \
    /* sit in their own block at 2000 because 164..254 and 281..284 are full */ \
    /* and 291 is taken, and because a range test is one line in four routing */ \
    /* lists rather than nine. */ \
    X(M_FS_JOB_MIN, 2000) \
    X(M_FS_LINK_ASYNC, 2000) \
    X(M_FS_SYMLINK_ASYNC, 2001) \
    X(M_FS_CHOWN_ASYNC, 2002) \
    X(M_FS_LCHOWN_ASYNC, 2003) \
    X(M_FS_UTIMES_ASYNC, 2004) \
    X(M_FS_LUTIMES_ASYNC, 2005) \
    X(M_FS_CP_ASYNC, 2006) \
    X(M_FS_GLOB_ASYNC, 2007) \
    X(M_FS_OPENDIR_ASYNC, 2008) \
    X(M_FS_JOB_MAX, 2008) \
    /* host: crypto2 2010..2016 (the reference's crypto names that answer a */ \
    /* value rather than open a stream or a key object). */ \
    X(M_CRYPTO2_MIN, 2010) \
    X(M_CRYPTO2_RANDOM_UUID, 2010) \
    X(M_CRYPTO2_PBKDF2_SYNC, 2011) \
    X(M_CRYPTO2_HKDF_SYNC, 2012) \
    X(M_CRYPTO2_TIMING_SAFE_EQUAL, 2013) \
    X(M_CRYPTO2_GET_HASHES, 2014) \
    X(M_CRYPTO2_GET_FIPS, 2015) \
    X(M_CRYPTO2_SET_FIPS, 2016) \
    X(M_CRYPTO2_MAX, 2016) \
    /* host: zlib2 2020..2027 (the reference's zlib names that answer bytes or */ \
    /* a checksum rather than opening a stream). */ \
    X(M_ZLIB2_MIN, 2020) \
    X(M_ZLIB2_DEFLATE_SYNC, 2020) \
    X(M_ZLIB2_INFLATE_SYNC, 2021) \
    X(M_ZLIB2_DEFLATE_RAW_SYNC, 2022) \
    X(M_ZLIB2_INFLATE_RAW_SYNC, 2023) \
    X(M_ZLIB2_GZIP_SYNC, 2024) \
    X(M_ZLIB2_GUNZIP_SYNC, 2025) \
    X(M_ZLIB2_CRC32, 2026) \
    X(M_ZLIB2_CRC32C, 2027) \
    X(M_ZLIB2_MAX, 2027) \
    /* host: image codecs and canvas, ids 1300..1379 */ \
    X(M_IMAGE_DECODE, 1380) \
    X(M_IMAGE_DECODE_FILE, 1381) \
    X(M_IMAGE_FORMAT, 1382) \
    X(M_IMAGE_INFO, 1383) \
    X(M_IMAGE_SIZE, 1384) \
    X(M_IMAGE_WIDTH, 1385) \
    X(M_IMAGE_HEIGHT, 1386) \
    X(M_IMAGE_CREATE, 1387) \
    X(M_IMAGE_FROM_RGBA, 1388) \
    X(M_IMAGE_TO_RGBA, 1389) \
    X(M_IMAGE_GET_PIXEL, 1390) \
    X(M_IMAGE_SET_PIXEL, 1391) \
    X(M_IMAGE_FILL, 1392) \
    X(M_IMAGE_RESIZE, 1393) \
    X(M_IMAGE_CROP, 1394) \
    X(M_IMAGE_ENCODE, 1395) \
    X(M_IMAGE_SAVE, 1396) \
    X(M_IMAGE_MAX, 1399) \
    X(M_CANVAS_NEW, 1320) \
    X(M_CANVAS_WIDTH, 1321) \
    X(M_CANVAS_HEIGHT, 1322) \
    X(M_CANVAS_TO_IMAGE, 1323) \
    X(M_CANVAS_ENCODE, 1324) \
    X(M_CANVAS_GET_PIXEL, 1325) \
    X(M_CANVAS_SET_PIXEL, 1326) \
    X(M_CANVAS_SAVE, 1327) \
    X(M_CANVAS_RESTORE, 1328) \
    X(M_CANVAS_TRANSLATE, 1329) \
    X(M_CANVAS_SCALE, 1330) \
    X(M_CANVAS_ROTATE, 1331) \
    X(M_CANVAS_TRANSFORM, 1332) \
    X(M_CANVAS_SET_TRANSFORM, 1333) \
    X(M_CANVAS_SET_FILL, 1334) \
    X(M_CANVAS_SET_STROKE, 1335) \
    X(M_CANVAS_LINEAR_GRADIENT, 1336) \
    X(M_CANVAS_RADIAL_GRADIENT, 1337) \
    X(M_CANVAS_SET_LINE_WIDTH, 1338) \
    X(M_CANVAS_SET_LINE_JOIN, 1339) \
    X(M_CANVAS_SET_LINE_CAP, 1340) \
    X(M_CANVAS_SET_MITER_LIMIT, 1341) \
    X(M_CANVAS_SET_GLOBAL_ALPHA, 1342) \
    X(M_CANVAS_BEGIN_PATH, 1343) \
    X(M_CANVAS_MOVE_TO, 1344) \
    X(M_CANVAS_LINE_TO, 1345) \
    X(M_CANVAS_QUAD_TO, 1346) \
    X(M_CANVAS_CUBIC_TO, 1347) \
    X(M_CANVAS_ARC, 1348) \
    X(M_CANVAS_ELLIPSE, 1349) \
    X(M_CANVAS_CLOSE_PATH, 1350) \
    X(M_CANVAS_RECT, 1351) \
    X(M_CANVAS_ROUND_RECT, 1352) \
    X(M_CANVAS_FILL, 1353) \
    X(M_CANVAS_STROKE, 1354) \
    X(M_CANVAS_CLIP, 1355) \
    X(M_CANVAS_FILL_RECT, 1356) \
    X(M_CANVAS_STROKE_RECT, 1357) \
    X(M_CANVAS_CLEAR_RECT, 1358) \
    X(M_CANVAS_DRAW_IMAGE, 1359) \
    X(M_CANVAS_LOAD_FONT, 1360) \
    X(M_CANVAS_FONT_INFO, 1361) \
    X(M_CANVAS_FONTS, 1362) \
    X(M_CANVAS_SET_FONT, 1363) \
    X(M_CANVAS_SET_TEXT_ALIGN, 1364) \
    X(M_CANVAS_SET_TEXT_BASELINE, 1365) \
    X(M_CANVAS_MEASURE_TEXT, 1366) \
    X(M_CANVAS_FILL_TEXT, 1367) \
    X(M_CANVAS_STROKE_TEXT, 1368) \
    X(M_CANVAS_MAX, 1379) \
    /* host: fs temp 2030..2031 (the reference's anonymous-file pair, which */ \
    /* answers a path and a descriptor together). */ \
    X(M_FS_TEMP_MIN, 2030) \
    X(M_FS_MKSTEMP, 2030) \
    X(M_FS_TEMP_MAX, 2030) \
    /* host: object2 2040..2043 (the Object statics the reference has and this */ \
    /* tree did not: three predicates about an integrity nothing here can */ \
    /* change, and the plural read of the descriptor the singular already */ \
    /* answers). */ \
    X(M_OBJ2_MIN, 2040) \
    X(M_OBJ2_IS_FROZEN, 2040) \
    X(M_OBJ2_IS_SEALED, 2041) \
    X(M_OBJ2_IS_EXTENSIBLE, 2042) \
    X(M_OBJ2_GET_OWN_DESCRIPTORS, 2043) \
    X(M_OBJ2_MAX, 2043) \
    /* host: url2 2050..2051 (the reference's file-URL pair: a path answered as */ \
    /* a file URL, and a file URL answered as a path). */ \
    X(M_URL2_MIN, 2050) \
    X(M_URL2_PATH_TO_FILE_URL, 2050) \
    X(M_URL2_FILE_URL_TO_PATH, 2051) \
    X(M_URL2_MAX, 2051) \
    /* host: http3 2060..2061 (the reference's non-throwing spelling of the two */ \
    /* header checks this tree already throws for). */ \
    X(M_HTTP3_MIN, 2060) \
    X(M_HTTP3_IS_VALID_HEADER_NAME, 2060) \
    X(M_HTTP3_IS_VALID_HEADER_VALUE, 2061) \
    X(M_HTTP3_MAX, 2061) \
    /* host: ws2 2070..2079 (the handshake an HTTP server already read, */ \
    /* completed on the socket). */ \
    X(M_WS2_MIN, 2070) \
    X(M_WS_ACCEPT_REQUEST, 2070) \
    X(M_WS2_MAX, 2079) \
    /* raw memory 2080..2089: typed buffer access at each width, the pointer */ \
    /* to a buffer's storage, and a view over memory a C function owns. */ \
    X(M_RAW_MIN, 2080) \
    X(M_BUF_GET_BYTE, 2080) \
    X(M_BUF_SET_BYTE, 2081) \
    X(M_BUF_GET_U16, 2082) \
    X(M_BUF_SET_U16, 2083) \
    X(M_BUF_GET_U32, 2084) \
    X(M_BUF_SET_U32, 2085) \
    X(M_BUF_GET_WORD, 2086) \
    X(M_BUF_SET_WORD, 2087) \
    X(M_BUF_PTR, 2088) \
    X(M_MEM_VIEW, 2089) \
    X(M_BUF_GET_PTR, 2090) \
    X(M_BUF_SET_PTR, 2091) \
    X(M_RAW_MAX, 2091) \
    /* host: gzip 500..503 (compression and decompression) */ \
    X(M_GZIP_COMPRESS, 500) \
    X(M_GZIP_DECOMPRESS, 501) \
    X(M_GZIP_MAX, 519) \
    /* wave two, in the block reserved for it: zlib is the DEFLATE encoder the */ \
    /* gzip container already uses, exposed as raw DEFLATE and as the zlib */ \
    /* container (RFC 1950). Fixed ids, so nothing here renumbers an id. */ \
    X(M_ZLIB_DEFLATE, 1150) \
    X(M_ZLIB_INFLATE, 1151) \
    X(M_ZLIB_DEFLATE_RAW, 1152) \
    X(M_ZLIB_INFLATE_RAW, 1153) \
    X(M_ZLIB_MAX, 1159) \
    X(M_STREAM_READER, 1160) \
    X(M_STREAM_WRITER, 1161) \
    X(M_STREAM_READ, 1162) \
    X(M_STREAM_WRITE, 1163) \
    X(M_STREAM_FLUSH, 1164) \
    X(M_STREAM_CLOSE, 1165) \
    X(M_STREAM_MAX, 1179) \
    /* tar: an archive is a sequence of 512-byte blocks, read and written. */ \
    /* 3040 and up is the formats-and-compression lane's own block: one */ \
    /* twenty-id range per module, so no family here ever renumbers. */ \
    X(M_TAR_READ, 3040) \
    X(M_TAR_COUNT, 3041) \
    X(M_TAR_ENTRY, 3042) \
    X(M_TAR_DATA, 3043) \
    X(M_TAR_FIND, 3044) \
    X(M_TAR_CLOSE, 3045) \
    X(M_TAR_WRITE, 3046) \
    X(M_TAR_MAX, 3059) \
    /* zip: the central directory is the index, and a member is stored or */ \
    /* deflated. 3060-3079 is the range after tar's. */ \
    X(M_ZIP_READ, 3060) \
    X(M_ZIP_COUNT, 3061) \
    X(M_ZIP_ENTRY, 3062) \
    X(M_ZIP_DATA, 3063) \
    X(M_ZIP_FIND, 3064) \
    X(M_ZIP_CLOSE, 3065) \
    X(M_ZIP_WRITE, 3066) \
    X(M_ZIP_MAX, 3079) \
    /* lz4: the frame around the block format, compressed and decompressed. */ \
    /* 3080-3099 follows zip's range. */ \
    X(M_LZ4_COMPRESS, 3080) \
    X(M_LZ4_DECOMPRESS, 3081) \
    X(M_LZ4_MAX, 3099) \
    /* snappy: the block format, one varint length then tagged elements. */ \
    /* 3100-3119 follows lz4's range. */ \
    X(M_SNAPPY_COMPRESS, 3100) \
    X(M_SNAPPY_DECOMPRESS, 3101) \
    X(M_SNAPPY_MAX, 3119) \
    /* zstd: the system libzstd's frame format, compressed and decoded. */ \
    /* 3120-3139 follows snappy's range. */ \
    X(M_ZSTD_COMPRESS, 3120) \
    X(M_ZSTD_DECOMPRESS, 3121) \
    X(M_ZSTD_MAX, 3139) \
    /* xz: the system liblzma's .xz stream, compressed and decoded. */ \
    /* 3140-3159 follows zstd's range. */ \
    X(M_XZ_COMPRESS, 3140) \
    X(M_XZ_DECOMPRESS, 3141) \
    X(M_XZ_MAX, 3159) \
    /* csv: records of fields, read into rows and written back out. */ \
    /* 3160-3179 follows xz's range. */ \
    X(M_CSV_PARSE, 3160) \
    X(M_CSV_STRINGIFY, 3161) \
    X(M_CSV_MAX, 3179) \
    /* toml: tables, dotted keys, arrays and the four scalars, read into */ \
    /* the objects a program already walks. 3180-3199 follows csv's range. */ \
    X(M_TOML_PARSE, 3180) \
    X(M_TOML_MAX, 3199) \
    /* cbor: the value model written as one binary item (RFC 8949). */ \
    /* 3200-3219 follows toml's range. */ \
    X(M_CBOR_ENCODE, 3200) \
    X(M_CBOR_DECODE, 3201) \
    X(M_CBOR_MAX, 3219) \
    /* msgpack: the value model written in the wire's type-byte form. */ \
    /* 3220-3239 follows cbor's range. */ \
    X(M_MSGPACK_ENCODE, 3220) \
    X(M_MSGPACK_DECODE, 3221) \
    X(M_MSGPACK_MAX, 3239) \
    /* yaml: the block subset documents are written in, read into objects */ \
    /* and arrays. 3240-3259 follows msgpack's range. */ \
    X(M_YAML_PARSE, 3240) \
    X(M_YAML_MAX, 3259) \
    /* proto: the protocol buffers wire format, driven by a schema object. */ \
    /* 3260-3279 follows yaml's range. */ \
    X(M_PROTO_ENCODE, 3260) \
    X(M_PROTO_DECODE, 3261) \
    X(M_PROTO_MAX, 3279) \
    /* md: the block and inline forms a README uses, rendered to HTML. */ \
    /* 3280-3299 follows proto's range. */ \
    X(M_MD_TOHTML, 3280) \
    X(M_MD_MAX, 3299) \
    /* toon: the Token-Oriented Object Notation document format. */ \
    /* 3300-3319 follows md's range. */ \
    X(M_TOON_PARSE, 3300) \
    X(M_TOON_STRINGIFY, 3301) \
    X(M_TOON_MAX, 3319) \
    /* crush: the .cr container v1 and its LZ engine, compressed and read. */ \
    /* 3320-3339 follows toon's range. */ \
    X(M_CRUSH_COMPRESS, 3320) \
    X(M_CRUSH_DECOMPRESS, 3321) \
    X(M_CRUSH_COMPRESS_DIR, 3322) \
    X(M_CRUSH_LIST, 3323) \
    X(M_CRUSH_EXTRACT, 3324) \
    X(M_CRUSH_EXTRACT_TO, 3325) \
    X(M_CRUSH_COMPRESS_FILE, 3326) \
    X(M_CRUSH_EXTRACT_FILES, 3327) \
    X(M_CRUSH_READ_RANGE, 3328) \
    X(M_CRUSH_MAX, 3339) \
    /* jstream: the streaming JSON reader's handle methods. */ \
    /* 3340-3359 follows crush's range. */ \
    X(M_JSTREAM_READER, 3340) \
    X(M_JSTREAM_PUSH, 3341) \
    X(M_JSTREAM_NEXT, 3342) \
    X(M_JSTREAM_END, 3343) \
    X(M_JSTREAM_DONE, 3344) \
    X(M_JSTREAM_CLOSE, 3345) \
    X(M_JSTREAM_POSITION, 3346) \
    X(M_JSTREAM_WRITER, 3347) \
    X(M_JSTREAM_MAX, 3359) \
    /* host: os 300..399. Process, system and command APIs: the C/POSIX */ \
    /* process surface and the Node `process`, `os` and `child_process` shapes. */ \
    X(M_OS_MIN, 300) \
    /* process identity, credentials, priority, limits */ \
    X(M_OS_GETPID, 300) \
    X(M_OS_GETPPID, 301) \
    X(M_OS_GETPGRP, 302) \
    X(M_OS_GETPGID, 303) \
    X(M_OS_SETPGID, 304) \
    X(M_OS_GETSID, 305) \
    X(M_OS_SETSID, 306) \
    X(M_OS_GETUID, 307) \
    X(M_OS_GETEUID, 308) \
    X(M_OS_GETGID, 309) \
    X(M_OS_GETEGID, 310) \
    X(M_OS_GETGROUPS, 311) \
    X(M_OS_SETUID, 312) \
    X(M_OS_SETEUID, 313) \
    X(M_OS_SETGID, 314) \
    X(M_OS_SETEGID, 315) \
    X(M_OS_SETGROUPS, 316) \
    X(M_OS_GETLOGIN, 317) \
    X(M_OS_UNAME, 318) \
    X(M_OS_HOSTNAME, 319) \
    X(M_OS_CWD, 320) \
    X(M_OS_CHDIR, 321) \
    X(M_OS_UMASK, 322) \
    X(M_OS_NICE, 323) \
    X(M_OS_GETPRIORITY, 324) \
    X(M_OS_SETPRIORITY, 325) \
    X(M_OS_UPTIME, 326) \
    X(M_OS_LOADAVG, 327) \
    X(M_OS_TOTALMEM, 328) \
    X(M_OS_FREEMEM, 329) \
    X(M_OS_CPUS, 330) \
    X(M_OS_AVAILABLE_PARALLELISM, 331) \
    X(M_OS_CPU_USAGE, 332) \
    X(M_OS_MEMORY_USAGE, 333) \
    X(M_OS_RESOURCE_USAGE, 334) \
    X(M_OS_TIMES, 335) \
    X(M_OS_USER_INFO, 336) \
    X(M_OS_NETWORK_INTERFACES, 337) \
    X(M_OS_HRTIME, 338) \
    X(M_OS_ENDIANNESS, 339) \
    X(M_OS_TYPE, 340) \
    X(M_OS_MACHINE, 341) \
    X(M_OS_KERNEL_RELEASE, 342) \
    X(M_OS_KERNEL_VERSION, 343) \
    X(M_OS_SYSCONF, 344) \
    X(M_OS_GETRLIMIT, 345) \
    X(M_OS_SETRLIMIT, 346) \
    X(M_OS_GETRUSAGE, 347) \
    /* process control and signals */ \
    X(M_OS_EXIT, 348) \
    X(M_OS_ABORT, 349) \
    X(M_OS_KILL, 350) \
    X(M_OS_RAISE, 351) \
    X(M_OS_SIGNAL, 352) \
    X(M_OS_ON_SIGNAL, 353) \
    X(M_OS_OFF_SIGNAL, 354) \
    X(M_OS_PENDING_SIGNALS, 355) \
    X(M_OS_SIGPROCMASK, 356) \
    X(M_OS_ALARM, 357) \
    X(M_OS_PAUSE, 358) \
    X(M_OS_SET_EXIT_CODE, 359) \
    /* environment */ \
    X(M_OS_GETENV, 360) \
    X(M_OS_SETENV, 361) \
    X(M_OS_UNSETENV, 362) \
    X(M_OS_CLEARENV, 363) \
    X(M_OS_ENVIRON, 364) \
    /* commands, children and descriptors */ \
    X(M_OS_SYSTEM, 365) \
    X(M_OS_POPEN, 366) \
    X(M_OS_PCLOSE, 367) \
    X(M_OS_EXEC_SYNC, 368) \
    X(M_OS_EXEC_FILE_SYNC, 369) \
    X(M_OS_SPAWN_SYNC, 370) \
    X(M_OS_EXEC, 371) \
    X(M_OS_EXEC_FILE, 372) \
    X(M_OS_SPAWN, 373) \
    X(M_OS_SPAWN_ATTACHED, 374) \
    X(M_OS_FORK, 375) \
    X(M_OS_EXECV, 376) \
    X(M_OS_EXECVE, 377) \
    X(M_OS_EXECVP, 378) \
    X(M_OS_EXECVPE, 379) \
    X(M_OS_EXECL, 380) \
    X(M_OS_EXECLP, 381) \
    X(M_OS_WAIT, 382) \
    X(M_OS_WAITPID, 383) \
    X(M_OS_PIPE, 384) \
    X(M_OS_DUP, 385) \
    X(M_OS_DUP2, 386) \
    X(M_OS_CLOSE, 387) \
    /* helpers */ \
    X(M_OS_DECODE_STATUS, 388) \
    X(M_OS_SETHOSTNAME, 389) \
    X(M_OS_SET_TITLE, 390) \
    X(M_OS_EMIT_WARNING, 391) \
    X(M_OS_HRTIME_BIGINT, 392) \
    X(M_OS_NEXT_TICK, 393) \
    X(M_OS_ON_EXIT, 394) \
    X(M_OS_ISATTY, 395) \
    X(M_OS_TTYNAME, 396) \
    X(M_OS_GETPWNAM, 397) \
    X(M_OS_GETPWUID, 398) \
    X(M_OS_GETGRNAM, 399) \
    X(M_OS_GETGRGID, 400) \
    X(M_OS_CONSTRAINED_MEMORY, 401) \
    X(M_OS_AVAILABLE_MEMORY, 402) \
    X(M_OS_LOAD_ENV_FILE, 403) \
    X(M_OS_HOMEDIR, 404) \
    X(M_OS_TMPDIR, 405) \
    X(M_OS_MAX, 499) \
    /* Added methods carry fixed ids that no range above covers, so inserting */ \
    /* them never renumbers an id or a range bound. */ \
    X(M_ARR_FLATMAP, 900) \
    X(M_ARR_SPLICE, 901) \
    X(M_ARR_COPYWITHIN, 902) \
    X(M_ARR_FINDINDEX, 903) \
    X(M_ARR_FINDLAST, 904) \
    X(M_ARR_FINDLASTINDEX, 905) \
    X(M_ARR_REDUCERIGHT, 906) \
    /* 910 is promise.finally, so this run skips it rather than renumber it. */ \
    X(M_ARR_LASTINDEXOF, 907) \
    X(M_ARR_TOSTRING, 908) \
    X(M_ARR_TOLOCALESTRING, 914) \
    X(M_STR_TOLOCALESTRING, 915) \
    X(M_ARR_TOREVERSED, 909) \
    X(M_ARR_TOSORTED, 911) \
    X(M_ARR_TOSPLICED, 912) \
    X(M_ARR_WITH, 913) \
    X(M_PROMISE_FINALLY, 910) \
    X(M_STR_SUBSTRING, 920) \
    /* 921..929 are clear of M_FS_SCAN_FILES_ASYNC at 930. */ \
    X(M_STR_NORMALIZE, 921) \
    X(M_STR_ISWELLFORMED, 922) \
    X(M_STR_TOWELLFORMED, 923) \
    X(M_STR_TRIMLEFT, 924) \
    X(M_STR_TRIMRIGHT, 925) \
    X(M_STR_VALUEOF, 926) \
    /* Function#call, #apply and #bind: the members every function value */ \
    /* carries in the reference, in the three ids 916..919 leaves free. */ \
    X(M_FN_CALL, 916) \
    X(M_FN_APPLY, 917) \
    X(M_FN_BIND, 918) \
    /* Math functions added after the 45..60 block was full. Fixed ids, so */ \
    /* they never renumber anything. The block starts at 940, clear of */ \
    /* M_FS_SCAN_FILES_ASYNC at 930, because a nineteen-entry run from 921 */ \
    /* would have ended on top of it. */ \
    X(M_MATH_ASIN, 940) \
    X(M_MATH_ACOS, 941) \
    X(M_MATH_ATAN, 942) \
    X(M_MATH_ATAN2, 943) \
    X(M_MATH_SINH, 944) \
    X(M_MATH_COSH, 945) \
    X(M_MATH_TANH, 946) \
    X(M_MATH_ASINH, 947) \
    X(M_MATH_ACOSH, 948) \
    X(M_MATH_ATANH, 949) \
    X(M_MATH_CBRT, 950) \
    X(M_MATH_HYPOT, 951) \
    X(M_MATH_LOG2, 952) \
    X(M_MATH_LOG10, 953) \
    X(M_MATH_LOG1P, 954) \
    X(M_MATH_EXPM1, 955) \
    X(M_MATH_FROUND, 956) \
    X(M_MATH_IMUL, 957) \
    X(M_MATH_CLZ32, 958) \
    X(M_MATH_F16ROUND, 959) \
    X(M_MATH_EXT_LAST, 959) \
    X(M_FS_SCAN_FILES_ASYNC, 930) \
    /* memory.stats(): allocation and collection counts, added after the */ \
    /* memory range 99..107 was full. */ \
    X(M_MEM_STATS, 960) \
    /* the path namespace: no family covered it, so it takes its own block */ \
    X(M_PATH_JOIN, 970) \
    X(M_PATH_RESOLVE, 971) \
    X(M_PATH_BASENAME, 972) \
    X(M_PATH_DIRNAME, 973) \
    X(M_PATH_EXTNAME, 974) \
    X(M_PATH_NORMALIZE, 975) \
    X(M_PATH_RELATIVE, 976) \
    X(M_PATH_ISABSOLUTE, 977) \
    X(M_PATH_SEP, 978) \
    X(M_PATH_DELIMITER, 979) \
    /* the url namespace */ \
    X(M_URL_PARSE, 980) \
    X(M_URL_FORMAT, 981) \
    X(M_URL_ENCODE, 982) \
    X(M_URL_DECODE, 983) \
    X(M_URL_ENCODE_COMPONENT, 984) \
    X(M_URL_DECODE_COMPONENT, 985) \
    X(M_URL_SEARCH_PARAMS, 986) \
    /* host: process 1000..1029. The program's own arguments and status, its */ \
    /* standard streams, and the children it starts. */ \
    X(M_PROCESS_MIN, 1000) \
    X(M_PROCESS_EXIT, 1000) \
    X(M_PROCESS_CWD, 1001) \
    X(M_PROCESS_CHDIR, 1002) \
    X(M_PROCESS_KILL, 1003) \
    X(M_PROCESS_SPAWN, 1004) \
    X(M_PROCESS_WAIT, 1005) \
    X(M_PROCESS_EXEC, 1006) \
    X(M_PROCESS_SIGNAL_NAME, 1007) \
    X(M_PROCESS_SIGNAL_NUMBER, 1008) \
    X(M_PROCESS_STDOUT_WRITE, 1009) \
    X(M_PROCESS_STDERR_WRITE, 1010) \
    X(M_PROCESS_POLL, 1011) \
    X(M_PROCESS_MAX, 1029) \
    /* host: dns 1030..1039. Names to addresses and addresses back to names. */ \
    X(M_DNS_MIN, 1030) \
    X(M_DNS_LOOKUP, 1030) \
    X(M_DNS_LOOKUP_ASYNC, 1031) \
    X(M_DNS_REVERSE, 1032) \
    X(M_DNS_REVERSE_ASYNC, 1033) \
    X(M_DNS_GET_SERVERS, 1034) \
    X(M_DNS_GET_RESULT_ORDER, 1035) \
    X(M_DNS_SET_RESULT_ORDER, 1036) \
    X(M_DNS_LOOKUP_SERVICE, 1037) \
    X(M_DNS_MAX, 1039) \
    /* host: log 1040..1059: structured logging, four levels with a */ \
    /* threshold, a text form and a JSON line form, stderr by default. The */ \
    /* block is pre-allocated per family so two threads adding host */ \
    /* namespaces never collide. */ \
    X(M_LOG_DEBUG, 1040) \
    X(M_LOG_INFO, 1041) \
    X(M_LOG_WARN, 1042) \
    X(M_LOG_ERROR, 1043) \
    X(M_LOG_SET_LEVEL, 1044) \
    X(M_LOG_GET_LEVEL, 1045) \
    X(M_LOG_SET_FORMAT, 1046) \
    X(M_LOG_SET_OUTPUT, 1047) \
    /* host: unicode 1080..1099. Normalization (NFC/NFD/NFKC/NFKD), the full */ \
    /* case mappings and folding, and a display width with a grapheme-safe */ \
    /* truncate. Tandem strings are UTF-8 with no normalization anywhere, so */ \
    /* equal-looking text is not equal until something asks for these. */ \
    X(M_UNICODE_NORMALIZE, 1080) \
    X(M_UNICODE_LOWER, 1081) \
    X(M_UNICODE_UPPER, 1082) \
    X(M_UNICODE_FOLD, 1083) \
    X(M_UNICODE_EQUAL_FOLD, 1084) \
    X(M_UNICODE_WIDTH, 1085) \
    X(M_UNICODE_TRUNCATE, 1086) \
    /* host: sqlite 1100..1149. The embedded database: open/close, exec for */ \
    /* the DDL and one-shot statements, prepare/bind/step/finalize for the */ \
    /* rest, and typed column reads. The system libsqlite3 is linked when the */ \
    /* machine has it; without it, every call answers an Error that says so. */ \
    X(M_SQLITE_OPEN, 1100) \
    X(M_SQLITE_CLOSE, 1101) \
    X(M_SQLITE_EXEC, 1102) \
    X(M_SQLITE_PREPARE, 1103) \
    X(M_SQLITE_BIND, 1104) \
    X(M_SQLITE_STEP, 1105) \
    X(M_SQLITE_COLUMN, 1106) \
    X(M_SQLITE_COLUMN_TYPE, 1107) \
    X(M_SQLITE_FINALIZE, 1108) \
    X(M_SQLITE_LAST_INSERT_ROWID, 1109) \
    X(M_SQLITE_CHANGES, 1110) \
    X(M_SQLITE_ERRMSG, 1111) \
    X(M_SQLITE_AVAILABLE, 1112) \
    X(M_SQLITE_VERSION, 1113) \
    X(M_SQLITE_OPEN_WITH, 1114) \
    X(M_SQLITE_COLUMN_BLOB, 1115) \
    X(M_SQLITE_COLUMN_COUNT, 1116) \
    X(M_SQLITE_COLUMN_NAME, 1117) \
    X(M_SQLITE_ERROR_CODE, 1118) \
    X(M_SQLITE_ERROR_NAME, 1119) \
    X(M_SQLITE_BIND_COUNT, 1120) \
    X(M_SQLITE_COLUMN_DECLTYPE, 1121) \
    X(M_SQLITE_RESET, 1122) \
    /* host: tui 1300..1349. The terminal as a grid. Raw mode and the */ \
    /* alternate screen, a cell framebuffer presented as the cells that */ \
    /* changed, and key events parsed out of the input bytes into a named */ \
    /* event. The model is the one OpenTUI's core has: a retained screen of */ \
    /* cells and input that is a record, not a stream of bytes. Laid out as */ \
    /* part of the runtime because a TUI is a platform surface, and the */ \
    /* runtime is where a platform surface lives. */ \
    X(M_TUI_START, 1300) \
    X(M_TUI_STOP, 1301) \
    X(M_TUI_ATTACHED, 1302) \
    X(M_TUI_SIZE, 1303) \
    X(M_TUI_RESIZE, 1304) \
    X(M_TUI_CLEAR, 1305) \
    X(M_TUI_TEXT, 1306) \
    X(M_TUI_BOX, 1307) \
    X(M_TUI_CURSOR, 1308) \
    X(M_TUI_PRESENT, 1309) \
    X(M_TUI_FEED, 1310) \
    X(M_TUI_KEY, 1311) \
    X(M_TUI_MOUSE, 1312) \
    X(M_TUI_RESTORE, 1313) \
    X(M_TUI_INPUT, 1314) \
    X(M_TUI_INPUT_KEY, 1315) \
    X(M_TUI_INPUT_DRAW, 1316) \
    X(M_TUI_INPUT_SET, 1317) \
    /* host: dyn 2200..2219. Loading a compiled Tandem library at run time: */ \
    /* open a library by path or by name, take a callable for one exported */ \
    /* symbol after checking its signature, and list what is loaded. The */ \
    /* surface is a real shared object, so this is the only place a running */ \
    /* program can gain code it did not link. */ \
    X(M_DYN_OPEN, 2200) \
    X(M_DYN_SYM, 2201) \
    X(M_DYN_VALUE, 2202) \
    X(M_DYN_LIBS, 2203)

#define TANDEM_HOST_ID_DECL(name, id) name = id,
enum {
    TANDEM_HOST_ID_LIST(TANDEM_HOST_ID_DECL)
};
#undef TANDEM_HOST_ID_DECL

// The name-to-id table, off by default so a translation unit that only needs the
// ids does not carry it. tests/hostids.c defines TANDEM_HOST_IDS_NAMES and walks
// it to prove no two entries share a value.
#ifdef TANDEM_HOST_IDS_NAMES
typedef struct { const char *name; int id; } TandemHostId;
static const TandemHostId TANDEM_HOST_IDS[] = {
#define TANDEM_HOST_ID_ROW(name, id) { #name, (int)(name) },
    TANDEM_HOST_ID_LIST(TANDEM_HOST_ID_ROW)
#undef TANDEM_HOST_ID_ROW
};
#define TANDEM_HOST_IDS_COUNT ((int)(sizeof TANDEM_HOST_IDS / sizeof TANDEM_HOST_IDS[0]))
#endif

// Every family bound either names an id that sits on it, or -- when no id is
// numbered at that value -- is the reserved top of the family's range, left for
// the first-come id allocator to fill later. The alias form is load-bearing: a define
// that restates a number can disagree with the id it is supposed to bound, and
// then the range check at the foot of this file is checking a coincidence. An
// alias cannot disagree. It also means growing a family never edits a number
// here, only the family's own rows.
#define M_STR_MIN M_STR_UPPER
#define M_STR_MAX M_STR_REPLACEALL
#define M_ARR_MIN M_ARR_PUSH
#define M_ARR_MAX M_ARR_FILL
#define M_HOST_MIN M_MATH_FLOOR
#define M_HOST_MAX M_PROMISE_REJECT
#define M_CORO_MIN M_CORO_NEXT
#define M_CORO_MAX M_CORO_RETURN
#define M_PROMISE_MIN M_PROMISE_THEN
#define M_PROMISE_MAX M_PROMISE_CATCH
#define M_NUM_MIN M_NUM_TOFIXED
#define M_NUM_MAX M_NUM_TOEXPONENTIAL
#define M_BOOL_MIN M_BOOL_TOSTRING
#define M_BOOL_MAX M_BOOL_TOSTRING
#define M_TUI_MIN M_TUI_START
#define M_TUI_MAX M_TUI_INPUT_SET
#define M_HOST2_MIN M_BASE64_ENCODE
#define M_HOST2_MAX M_CRYPTO_EQUAL
#define M_STR2_MIN M_STR_BYTELENGTH
#define M_STR2_MAX M_STR_GRAPHEMES
#define M_HOST3_MIN M_MEM_ALLOC
#define M_HOST3_MAX M_MEM_LIVE
#define M_NET_MIN 108
#define M_NET_MAX 131
#define M_NET2_MIN 1200
#define M_NET2_MAX 1239
#define M_HTTP_MIN 132
#define M_HTTP_MAX 147
#define M_HTTP2_MIN 1240
#define M_HTTP2_MAX 1269
#define M_WS_MIN M_WS_CONNECT
#define M_WS_MAX M_WS_IS_OPEN
#define M_WS2_MIN M_WS_ACCEPT_REQUEST
#define M_WS2_MAX 2079
#define M_H2_MIN 156
#define M_H2_MAX 163
#define M_FS_MIN M_FS_READ_FILE
#define M_FS_MAX M_FS_COPY_FILE_ASYNC
#define M_FS2_MIN 281
#define M_FS2_MAX 284
#define M_REGEX_MIN M_REGEX_TEST
#define M_REGEX_MAX M_REGEX_TOSTRING
#define M_STR3_MIN M_STR_MATCH
#define M_STR3_MAX M_STR_MATCH_ALL
#define M_STR_HTML_MIN M_STR_ANCHOR
#define M_STR_HTML_MAX M_STR_SUP
#define M_PROMISE2_MIN M_PROMISE_ALL_SETTLED
#define M_PROMISE2_MAX M_PROMISE_ANY
#define M_HOST4_MIN M_DATE_PARSE
#define M_HOST4_MAX M_ARR_FROM
#define M_GZIP_MIN 500
#define M_GZIP_MAX 519
#define M_TAR_MIN 3040
#define M_TAR_MAX 3059
#define M_ZIP_MIN 3060
#define M_ZIP_MAX 3079
#define M_LZ4_MIN 3080
#define M_LZ4_MAX 3099
#define M_SNAPPY_MIN 3100
#define M_SNAPPY_MAX 3119
#define M_ZSTD_MIN 3120
#define M_ZSTD_MAX 3139
#define M_XZ_MIN 3140
#define M_XZ_MAX 3159
#define M_CSV_MIN 3160
#define M_CSV_MAX 3179
#define M_TOML_MIN 3180
#define M_TOML_MAX 3199
#define M_CBOR_MIN 3200
#define M_CBOR_MAX 3219
#define M_MSGPACK_MIN 3220
#define M_MSGPACK_MAX 3239
#define M_YAML_MIN 3240
#define M_YAML_MAX 3259
#define M_PROTO_MIN 3260
#define M_PROTO_MAX 3279
#define M_MD_MIN 3280
#define M_MD_MAX 3299
#define M_TOON_MIN 3300
#define M_TOON_MAX 3319
#define M_CRUSH_MIN 3320
#define M_CRUSH_MAX 3339
#define M_JSTREAM_MIN 3340
#define M_JSTREAM_MAX 3359
#define M_ZLIB_MIN 1150
#define M_ZLIB_MAX 1159
#define M_STREAM_MIN 1160
#define M_STREAM_MAX 1179
#define M_IMAGE_MIN 1380
#define M_IMAGE_MAX 1399
#define M_CANVAS_MIN 1320
#define M_CANVAS_MAX 1379
#define M_PROCESS_MIN 1000
#define M_PROCESS_MAX 1029
#define M_DNS_MIN 1030
#define M_DNS_MAX 1039
#define M_LOG_MIN 1040
#define M_LOG_MAX 1059
#define M_UNICODE_MIN 1080
#define M_UNICODE_MAX 1099
#define M_SQLITE_MIN 1100
#define M_SQLITE_MAX 1149
#define M_DYN_MIN M_DYN_OPEN
#define M_DYN_MAX M_DYN_LIBS

// Each family bound names the id that sits on it, so a family that grows past
// its range fails here rather than in routing, where the failure looks like a
// wrong host method rather than a numbering mistake.
_Static_assert(M_STR_MIN == M_STR_UPPER && M_STR_MAX == M_STR_REPLACEALL, "m_str must stay 1..23");
_Static_assert(M_ARR_MIN == M_ARR_PUSH && M_ARR_MAX == M_ARR_FILL, "m_arr must stay 24..44");
_Static_assert(M_HOST_MIN == M_MATH_FLOOR && M_HOST_MAX == M_PROMISE_REJECT, "m_host must stay 45..66");
_Static_assert(M_CORO_MIN == M_CORO_NEXT && M_CORO_MAX == M_CORO_RETURN, "m_coro must stay 67..69");
_Static_assert(M_PROMISE_MIN == M_PROMISE_THEN && M_PROMISE_MAX == M_PROMISE_CATCH, "m_promise must stay 70..71");
_Static_assert(M_NUM_MIN == M_NUM_TOFIXED && M_NUM_MAX == M_NUM_TOEXPONENTIAL, "m_num must stay 72..75");
_Static_assert(M_BOOL_MIN == M_BOOL_TOSTRING && M_BOOL_MAX == M_BOOL_TOSTRING, "m_bool must stay 76..76");
_Static_assert(M_HOST2_MIN == M_BASE64_ENCODE && M_HOST2_MAX == M_CRYPTO_EQUAL, "m_host2 must stay 77..94");
_Static_assert(M_TUI_MIN == M_TUI_START && M_TUI_MAX == M_TUI_INPUT_SET, "m_tui must stay 1300..1317");
// m_image and m_canvas sit past m_tui and in front of the 2000 block: the two
// ranges may not overlap m_tui, which owns 1300..1313.
_Static_assert(M_IMAGE_MIN == M_IMAGE_DECODE && M_IMAGE_MAX == 1399, "m_image must stay 1380..1399");
_Static_assert(M_CANVAS_MIN == M_CANVAS_NEW && M_CANVAS_MAX == 1379, "m_canvas must stay 1320..1379");
_Static_assert(M_STR2_MIN == M_STR_BYTELENGTH && M_STR2_MAX == M_STR_GRAPHEMES, "m_str2 must stay 95..98");
_Static_assert(M_HOST3_MIN == M_MEM_ALLOC && M_HOST3_MAX == M_MEM_LIVE, "m_host3 must stay 99..107");
// m_net runs 108..131 with the top of the range reserved for more ids.
_Static_assert(M_NET_MIN == M_NET_LISTEN, "m_net must start at 108");
// m_net's second block runs 1200..1239, past the sqlite and stream blocks.
_Static_assert(M_NET2_MIN == M_NET_RECV_BYTES, "m_net2 must start at 1200");
// m_http runs 132..147 with the top of the range reserved for more ids.
_Static_assert(M_HTTP_MIN == M_HTTP_REQUEST, "m_http must start at 132");
// m_http's second block runs 1240..1269, past the net and stream blocks.
_Static_assert(M_HTTP2_MIN == M_HTTP_PARSE_DATE_HEADER, "m_http2 must start at 1240");
_Static_assert(M_WS_MIN == M_WS_CONNECT && M_WS_MAX == M_WS_IS_OPEN, "m_ws must stay 148..155");
_Static_assert(M_WS2_MIN == M_WS_ACCEPT_REQUEST && M_WS2_MAX == 2079,
               "m_ws2 must stay 2070..2079");
_Static_assert(M_RAW_MIN == M_BUF_GET_BYTE && M_RAW_MAX == M_BUF_SET_PTR,
               "the raw memory block must stay 2080..2089");
// m_h2 runs 156..163 with the top of the range reserved for more ids.
_Static_assert(M_H2_MIN == M_H2_CONNECT, "m_h2 must start at 156");
_Static_assert(M_FS_MIN == M_FS_READ_FILE && M_FS_MAX == M_FS_COPY_FILE_ASYNC, "m_fs must stay 164..254");
_Static_assert(M_REGEX_MIN == M_REGEX_TEST && M_REGEX_MAX == M_REGEX_TOSTRING, "m_regex must stay 255..261");
_Static_assert(M_STR3_MIN == M_STR_MATCH && M_STR3_MAX == M_STR_MATCH_ALL, "m_str3 must stay 262..263");
_Static_assert(M_STR_HTML_MIN == M_STR_ANCHOR && M_STR_HTML_MAX == M_STR_SUP,
               "the html wrapper block must stay 987..999");
_Static_assert(M_PROMISE2_MIN == M_PROMISE_ALL_SETTLED && M_PROMISE2_MAX == M_PROMISE_ANY, "m_promise2 must stay 264..266");
_Static_assert(M_HOST4_MIN == M_DATE_PARSE && M_HOST4_MAX == M_ARR_FROM, "m_host4 must stay 267..280");
// m_gzip runs 500..503 with the rest of its range reserved for more ids.
_Static_assert(M_GZIP_MIN == M_GZIP_COMPRESS, "m_gzip must start at 500");
// wave two's zlib block occupies 1150..1159; streams take 1160..1179.
_Static_assert(M_ZLIB_MIN == M_ZLIB_DEFLATE && M_ZLIB_MAX == 1159,
               "m_zlib must stay 1150..1159");
_Static_assert(M_STREAM_MIN == M_STREAM_READER && M_STREAM_MAX == 1179,
               "m_stream must stay 1160..1179");
// m_url is a block of its own, six entries from 980.
_Static_assert(M_URL_PARSE == 980 && M_URL_SEARCH_PARAMS == 986,
               "the url block must stay 980..986");
// m_path is a block of its own, ten entries from 970.
_Static_assert(M_PATH_SEP == 978 && M_PATH_DELIMITER == 979,
               "the path block must stay 970..979");

// m_process runs 1000..1029 with the top of the range reserved for more ids.
_Static_assert(M_PROCESS_MIN == M_PROCESS_EXIT, "m_process must start at 1000");
// m_dns runs 1030..1039 with the top of the range reserved for more ids.
_Static_assert(M_DNS_MIN == M_DNS_LOOKUP, "m_dns must start at 1030");
// The log, unicode and sqlite blocks each start on their first id,
// so a later family cannot be numbered over them.
_Static_assert(M_LOG_MIN == M_LOG_DEBUG, "m_log must start at 1040");
_Static_assert(M_UNICODE_MIN == M_UNICODE_NORMALIZE, "m_unicode must start at 1080");
_Static_assert(M_SQLITE_MIN == M_SQLITE_OPEN, "m_sqlite must start at 1100");
_Static_assert(M_DYN_MIN == M_DYN_OPEN && M_DYN_MAX == M_DYN_LIBS,
               "m_dyn must stay 2200..2203");
_Static_assert(M_CRYPTO2_MIN == M_CRYPTO2_RANDOM_UUID && M_CRYPTO2_MAX == M_CRYPTO2_SET_FIPS,
               "m_crypto2 must stay 2010..2016");
_Static_assert(M_ZLIB2_MIN == M_ZLIB2_DEFLATE_SYNC && M_ZLIB2_MAX == M_ZLIB2_CRC32C,
               "m_zlib2 must stay 2020..2027");
_Static_assert(M_FS_TEMP_MIN == M_FS_MKSTEMP && M_FS_TEMP_MAX == M_FS_MKSTEMP,
               "m_fs_temp is the one id the anonymous-file pair shares");
_Static_assert(M_OBJ2_MIN == M_OBJ2_IS_FROZEN && M_OBJ2_MAX == M_OBJ2_GET_OWN_DESCRIPTORS,
               "m_obj2 must stay 2040..2043");
_Static_assert(M_URL2_MIN == M_URL2_PATH_TO_FILE_URL && M_URL2_MAX == M_URL2_FILE_URL_TO_PATH,
               "m_url2 must stay 2050..2051");
_Static_assert(M_HTTP3_MIN == M_HTTP3_IS_VALID_HEADER_NAME &&
                   M_HTTP3_MAX == M_HTTP3_IS_VALID_HEADER_VALUE,
               "m_http3 must stay 2060..2061");

#endif
