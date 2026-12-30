// The builtin tables: ids, arities and result types.

#include "builtins.h"

#define RET_CONST(name, value)                                                \
    static Ty *name(Ty *self, Ty **args, int nargs) {                         \
        (void)self;                                                           \
        (void)args;                                                           \
        (void)nargs;                                                          \
        return value;                                                         \
    }

RET_CONST(ret_string, T_string)
RET_CONST(ret_number, T_f64)
RET_CONST(ret_boolean, T_boolean)
RET_CONST(ret_undefined, T_undefined)
RET_CONST(ret_unknown, T_unknown)
RET_CONST(ret_object, T_object)
RET_CONST(ret_word, T_word)
RET_CONST(ret_buffer, T_buffer)
RET_CONST(ret_ptr, T_ptr)
RET_CONST(ret_u8, T_u8)
RET_CONST(ret_u16, T_u16)
RET_CONST(ret_u32, T_u32)
static Ty *ret_number_undefined(Ty *self, Ty **args, int nargs) {
    (void)self;
    (void)args;
    (void)nargs;
    Ty *options[2] = {T_f64, T_undefined};
    return ty_union(options, 2);
}
static Ty *ret_string_array(Ty *self, Ty **args, int nargs) {
    (void)self;
    (void)args;
    (void)nargs;
    return ty_array(T_string);
}

static Ty *ret_unknown_array(Ty *self, Ty **args, int nargs) {
    (void)self;
    (void)args;
    (void)nargs;
    return ty_array(T_unknown);
}

static Ty *ret_number_array(Ty *self, Ty **args, int nargs) {
    (void)self;
    (void)args;
    (void)nargs;
    return ty_array(T_f64);
}

static Ty *ret_string_or_undefined(Ty *self, Ty **args, int nargs) {
    (void)self;
    (void)args;
    (void)nargs;
    Ty *options[2] = {T_string, T_undefined};
    return ty_union(options, 2);
}

static Ty *ret_string_or_null(Ty *self, Ty **args, int nargs) {
    (void)self;
    (void)args;
    (void)nargs;
    Ty *options[2] = {T_string, T_null};
    return ty_union(options, 2);
}

static Ty *ret_promise_unknown(Ty *self, Ty **args, int nargs) {
    (void)self;
    (void)args;
    (void)nargs;
    return ty_promise(T_unknown);
}

static Ty *ret_promise_array(Ty *self, Ty **args, int nargs) {
    (void)self;
    (void)args;
    (void)nargs;
    return ty_promise(ty_array(T_unknown));
}

#define RET_PROMISE(name, inner)                                              \
    static Ty *name(Ty *self, Ty **args, int nargs) {                         \
        (void)self;                                                           \
        (void)args;                                                           \
        (void)nargs;                                                          \
        return ty_promise(inner);                                              \
    }

RET_PROMISE(ret_promise_string, T_string)
RET_PROMISE(ret_promise_number, T_f64)
RET_PROMISE(ret_promise_boolean, T_boolean)
RET_PROMISE(ret_promise_object, T_object)
RET_PROMISE(ret_promise_undefined, T_undefined)
RET_PROMISE(ret_promise_number_array, ty_array(T_f64))

static Ty *elem_of(Ty *self) {
    if (!self) return T_unknown;
    if (self->k == TY_ARRAY) return self->elem;
    // A tuple has one type per position; as an iterable it yields their union.
    if (self->k == TY_TUPLE)
        return self->nelems ? ty_union(self->elems, self->nelems) : T_unknown;
    return T_unknown;
}

static Ty *ret_elem(Ty *self, Ty **args, int nargs) {
    (void)args;
    (void)nargs;
    return ty_array(elem_of(self));
}

static Ty *ret_elem_or_undefined(Ty *self, Ty **args, int nargs) {
    (void)args;
    (void)nargs;
    Ty *options[2] = {elem_of(self), T_undefined};
    return ty_union(options, 2);
}

static Ty *ret_string_or_undefined_elem(Ty *self, Ty **args, int nargs) {
    (void)self;
    (void)args;
    (void)nargs;
    Ty *options[2] = {T_string, T_undefined};
    return ty_union(options, 2);
}

// flatMap: a mapper that returns an array contributes its elements and one
// that returns anything else contributes the value, so the elements are not
// known.
static Ty *ret_mapped_flat(Ty *self, Ty **args, int nargs) {
    (void)self;
    (void)args;
    (void)nargs;
    return ty_array(T_unknown);
}

static Ty *ret_mapped(Ty *self, Ty **args, int nargs) {
    (void)self;
    Ty *cb = nargs > 0 ? args[0] : NULL;
    return ty_array(cb && cb->k == TY_FN ? cb->ret : T_unknown);
}

// Array.of builds an array from its arguments, so the element type is the
// first of them when the checker knows it.
static Ty *ret_of(Ty *self, Ty **args, int nargs) {
    (void)self;
    return ty_array(nargs > 0 && args[0] ? args[0] : T_unknown);
}

// Array.from keeps what it can prove about the source: an array or tuple
// gives its element type, a string gives strings, and an array-like is read
// through a dynamic length so its elements are unknown.
static Ty *ret_from(Ty *self, Ty **args, int nargs) {
    Ty *src = nargs > 0 ? args[0] : NULL;
    return ty_array(elem_of(src ? src : self));
}

// ---- builtin functions ---------------------------------------------------

static Ty *b_undefined(void) { return T_undefined; }
static Ty *b_boolean(void) { return T_boolean; }
static Ty *b_number(void) { return T_f64; }
static Ty *b_i64(void) { return T_i64; }
static Ty *b_string(void) { return T_string; }
static Ty *b_cstring(void) { return T_cstring; }
static Ty *b_promise(void) { return ty_promise(T_undefined); }
static Ty *b_any(void) { return T_unknown; }
static Ty *b_object(void) { return T_object; }

const BuiltinInfo BUILTINS[] = {
    // Printing writes the values it is given, so one is required: a call with
    // none is `println("")` misspelt rather than a different program.
    {"print", B_PRINT, 1, INT_MAX, b_undefined},
    {"println", B_PRINTLN, 1, INT_MAX, b_undefined},
    {"delay", B_DELAY, 1, 1, b_promise},
    {"assert", B_ASSERT, 1, 2, b_boolean},
    {"Number", B_NUMBER, 1, 1, b_number},
    {"String", B_STRING, 1, 1, b_string},
    {"Boolean", B_BOOLEAN, 1, 1, b_boolean},
    {"parseInt", B_PARSEINT, 1, 2, b_number},
    {"parseFloat", B_PARSEFLOAT, 1, 1, b_number},
    // Static methods of String and Number, reachable as `String.fromCharCode`
    // and friends. They are ordinary builtin functions once resolved.
    {"raw", B_STRINGRAW, 1, INT_MAX, b_string},
    {"fromCharCode", B_FROMCHARCODE, 0, INT_MAX, b_string},
    {"fromCodePoint", B_FROMCODEPOINT, 0, INT_MAX, b_string},
    // These three are reachable only as Number statics. Their bare names are
    // JavaScript globals with different rules -- `isFinite("1")` is true there
    // and `isNaN("abc")` too, because both coerce -- so a global of that name
    // here would answer differently and quietly. The dot cannot be typed as an
    // identifier, which is what makes the name static-only.
    {"Number.isInteger", B_ISINTEGER, 1, 1, b_boolean},
    {"Number.isFinite", B_ISFINITE, 1, 1, b_boolean},
    {"Number.isNaN", B_ISNAN, 1, 1, b_boolean},
    {"Number.isSafeInteger", B_ISSAFEINTEGER, 1, 1, b_boolean},
    {"structuredClone", B_STRUCTUREDCLONE, 1, 1, b_any},
    // `RegExp(pattern[, flags])` and `new RegExp(...)` both build one; the
    // object it returns is a literal's object, so `.test`, `.exec`, `.source`
    // and `.flags` are already there.
    {"RegExp", B_REGEXP, 0, 2, b_object},
    // RegExp.escape: the text a pattern reads as the string it came from.
    {"RegExp.escape", B_REGEXP_ESCAPE, 1, 1, b_string},
    // `cstr(s)` allocates a NUL-terminated copy the caller owns until
    // `cstrFree`; `cstrText(c)` copies the bytes back as a Tandem string.
    {"cstr", B_CSTR, 1, 1, b_cstring},
    {"cstrFree", B_CSTR_FREE, 1, 1, b_undefined},
    {"cstrText", B_CSTR_TEXT, 1, 1, b_string},
    {"readByte", B_READBYTE, 0, 0, b_i64},
    {"writeByte", B_WRITEBYTE, 1, 1, b_i64},
    // Timer callbacks: the timer is identified by the number it returns, and
    // any further arguments are passed through to the callback.
    {"setTimeout", B_SETTIMEOUT, 1, INT_MAX, b_number},
    {"setInterval", B_SETINTERVAL, 1, INT_MAX, b_number},
    {"clearTimeout", B_CLEARTIMEOUT, 1, 1, b_undefined},
    {"clearInterval", B_CLEARINTERVAL, 1, 1, b_undefined},
    // The four URI functions of ECMAScript. They are not the `url` namespace's
    // encoders: these leave the marks `- _ . ! ~ * ' ( )` bare, and
    // `encodeURI`/`decodeURI` keep the characters that give a URI its
    // structure, so a value and a URI stay distinguishable.
    {"encodeURI", B_ENCODEURI, 1, 1, b_string},
    {"encodeURIComponent", B_ENCODEURICOMPONENT, 1, 1, b_string},
    {"decodeURI", B_DECODEURI, 1, 1, b_string},
    {"decodeURIComponent", B_DECODEURICOMPONENT, 1, 1, b_string},
    {NULL, 0, 0, 0, NULL},
};

const int N_BUILTINS = (int)(sizeof(BUILTINS) / sizeof(BUILTINS[0])) - 1;

// ---- method ids (must match runtime/tandem.h) ----------------------------

#include "../runtime/hostmethods.h"

static const MethodInfo STR_METHODS[] = {
    {"toUpperCase", M_STR_UPPER, FAM_STR, ret_string, false},
    {"toLowerCase", M_STR_LOWER, FAM_STR, ret_string, false},
    {"trim", M_STR_TRIM, FAM_STR, ret_string, false},
    {"slice", M_STR_SLICE, FAM_STR, ret_string, false},
    {"includes", M_STR_INCLUDES, FAM_STR, ret_boolean, false},
    {"startsWith", M_STR_STARTS, FAM_STR, ret_boolean, false},
    {"endsWith", M_STR_ENDS, FAM_STR, ret_boolean, false},
    {"indexOf", M_STR_INDEXOF, FAM_STR, ret_number, false},
    {"split", M_STR_SPLIT, FAM_STR, ret_string_array, false},
    {"charAt", M_STR_CHARAT, FAM_STR, ret_string, false},
    {"charCodeAt", M_STR_CHARCODE, FAM_STR, ret_number, false},
    {"replace", M_STR_REPLACE, FAM_STR, ret_string, false},
    {"repeat", M_STR_REPEAT, FAM_STR, ret_string, false},
    {"concat", M_STR_CONCAT, FAM_STR, ret_string, false},
    {"at", M_STR_AT, FAM_STR, ret_string_or_undefined_elem, false},
    {"substr", M_STR_SUBSTR, FAM_STR, ret_string, false},
    {"substring", M_STR_SUBSTRING, FAM_STR, ret_string, false},
    {"padStart", M_STR_PADSTART, FAM_STR, ret_string, false},
    {"padEnd", M_STR_PADEND, FAM_STR, ret_string, false},
    {"trimStart", M_STR_TRIMSTART, FAM_STR, ret_string, false},
    {"trimEnd", M_STR_TRIMEND, FAM_STR, ret_string, false},
    {"lastIndexOf", M_STR_LASTINDEXOF, FAM_STR, ret_number, false},
    {"toLocaleString", M_STR_TOLOCALESTRING, FAM_STR, ret_string, false},
    {"toString", M_STR_TOSTRING, FAM_STR, ret_string, false},
    {"replaceAll", M_STR_REPLACEALL, FAM_STR, ret_string, false},
    {"match", M_STR_MATCH, FAM_STR, ret_unknown, false},
    {"search", M_STR_SEARCH, FAM_STR, ret_number, false},
    {"matchAll", M_STR_MATCH_ALL, FAM_STR, ret_unknown_array, false},
    {"byteLength", M_STR_BYTELENGTH, FAM_STR, ret_number, false},
    {"codePoints", M_STR_CODEPOINTS, FAM_STR, ret_number_array, false},
    {"codePointAt", M_STR_CODEPOINTAT, FAM_STR, ret_number, false},
    {"graphemes", M_STR_GRAPHEMES, FAM_STR, ret_string_array, false},
    {"normalize", M_STR_NORMALIZE, FAM_STR, ret_string, false},
    {"isWellFormed", M_STR_ISWELLFORMED, FAM_STR, ret_boolean, false},
    {"toWellFormed", M_STR_TOWELLFORMED, FAM_STR, ret_string, false},
    // trimLeft and trimRight are the reference's deprecated aliases: same
    // answers as trimStart and trimEnd, kept because reference code calls them.
    {"trimLeft", M_STR_TRIMLEFT, FAM_STR, ret_string, false},
    {"trimRight", M_STR_TRIMRIGHT, FAM_STR, ret_string, false},
    {"valueOf", M_STR_VALUEOF, FAM_STR, ret_string, false},
    {"anchor", M_STR_ANCHOR, FAM_STR, ret_string, false},
    {"big", M_STR_BIG, FAM_STR, ret_string, false},
    {"blink", M_STR_BLINK, FAM_STR, ret_string, false},
    {"bold", M_STR_BOLD, FAM_STR, ret_string, false},
    {"fixed", M_STR_FIXED, FAM_STR, ret_string, false},
    {"fontcolor", M_STR_FONTCOLOR, FAM_STR, ret_string, false},
    {"fontsize", M_STR_FONTSIZE, FAM_STR, ret_string, false},
    {"italics", M_STR_ITALICS, FAM_STR, ret_string, false},
    {"link", M_STR_LINK, FAM_STR, ret_string, false},
    {"small", M_STR_SMALL, FAM_STR, ret_string, false},
    {"strike", M_STR_STRIKE, FAM_STR, ret_string, false},
    {"sub", M_STR_SUB, FAM_STR, ret_string, false},
    {"sup", M_STR_SUP, FAM_STR, ret_string, false},
    {NULL, 0, FAM_STR, NULL, false},
};

static const MethodInfo ARR_METHODS[] = {
    {"push", M_ARR_PUSH, FAM_ARR, ret_number, false},
    {"pop", M_ARR_POP, FAM_ARR, ret_elem_or_undefined, false},
    {"shift", M_ARR_SHIFT, FAM_ARR, ret_elem_or_undefined, false},
    {"unshift", M_ARR_UNSHIFT, FAM_ARR, ret_number, false},
    {"map", M_ARR_MAP, FAM_ARR, ret_mapped, true},
    {"filter", M_ARR_FILTER, FAM_ARR, ret_elem, true},
    {"reduce", M_ARR_REDUCE, FAM_ARR, ret_unknown, true},
    {"forEach", M_ARR_FOREACH, FAM_ARR, ret_undefined, true},
    {"join", M_ARR_JOIN, FAM_ARR, ret_string, false},
    {"includes", M_ARR_INCLUDES, FAM_ARR, ret_boolean, false},
    {"indexOf", M_ARR_INDEXOF, FAM_ARR, ret_number, false},
    {"slice", M_ARR_SLICE, FAM_ARR, ret_elem, false},
    {"concat", M_ARR_CONCAT, FAM_ARR, ret_unknown_array, false},
    {"sort", M_ARR_SORT, FAM_ARR, ret_elem, true},
    {"reverse", M_ARR_REVERSE, FAM_ARR, ret_elem, false},
    {"find", M_ARR_FIND, FAM_ARR, ret_elem_or_undefined, true},
    {"some", M_ARR_SOME, FAM_ARR, ret_boolean, true},
    {"every", M_ARR_EVERY, FAM_ARR, ret_boolean, true},
    {"at", M_ARR_AT, FAM_ARR, ret_elem_or_undefined, false},
    {"flat", M_ARR_FLAT, FAM_ARR, ret_unknown_array, false},
    {"fill", M_ARR_FILL, FAM_ARR, ret_elem, false},
    {"flatMap", M_ARR_FLATMAP, FAM_ARR, ret_mapped_flat, true},
    {"splice", M_ARR_SPLICE, FAM_ARR, ret_unknown_array, false},
    {"copyWithin", M_ARR_COPYWITHIN, FAM_ARR, ret_elem, false},
    {"findIndex", M_ARR_FINDINDEX, FAM_ARR, ret_number, true},
    {"findLast", M_ARR_FINDLAST, FAM_ARR, ret_elem_or_undefined, true},
    {"findLastIndex", M_ARR_FINDLASTINDEX, FAM_ARR, ret_number, true},
    {"reduceRight", M_ARR_REDUCERIGHT, FAM_ARR, ret_unknown, true},
    {"lastIndexOf", M_ARR_LASTINDEXOF, FAM_ARR, ret_number, false},
    {"toString", M_ARR_TOSTRING, FAM_ARR, ret_string, false},
    // With no locale argument -- the only call this runtime can honour -- these
    // are toString: the reference's default defers to each element's own
    // toLocaleString, which is toString.
    {"toLocaleString", M_ARR_TOLOCALESTRING, FAM_ARR, ret_string, false},
    {"toReversed", M_ARR_TOREVERSED, FAM_ARR, ret_elem, false},
    {"toSorted", M_ARR_TOSORTED, FAM_ARR, ret_elem, true},
    // toSpliced and with are typed by the element, as fill is: the value they
    // insert has to be one the array could already hold.
    {"toSpliced", M_ARR_TOSPLICED, FAM_ARR, ret_elem, false},
    {"with", M_ARR_WITH, FAM_ARR, ret_elem, false},
    {NULL, 0, FAM_ARR, NULL, false},
};

static const MethodInfo NUM_METHODS[] = {
    {"toFixed", M_NUM_TOFIXED, FAM_NUM, ret_string, false},
    {"toString", M_NUM_TOSTRING, FAM_NUM, ret_string, false},
    {"toPrecision", M_NUM_TOPRECISION, FAM_NUM, ret_string, false},
    {"toExponential", M_NUM_TOEXPONENTIAL, FAM_NUM, ret_string, false},
    {"valueOf", M_NUM_VALUEOF, FAM_NUM, ret_number, false},
    {NULL, 0, FAM_NUM, NULL, false},
};

static const MethodInfo BOOL_METHODS[] = {
    {"toString", M_BOOL_TOSTRING, FAM_BOOL, ret_string, false},
    {"valueOf", M_BOOL_VALUEOF, FAM_BOOL, ret_boolean, false},
    {NULL, 0, FAM_BOOL, NULL, false},
};

static const MethodInfo CORO_METHODS[] = {
    {"next", M_CORO_NEXT, FAM_CORO, ret_object, false},
    {"send", M_CORO_SEND, FAM_CORO, ret_object, false},
    {"return", M_CORO_RETURN, FAM_CORO, ret_object, false},
    {NULL, 0, FAM_CORO, NULL, false},
};

static const MethodInfo PROMISE_INSTANCE_METHODS[] = {
    {"then", M_PROMISE_THEN, FAM_PROMISE, ret_promise_unknown, false},
    {"catch", M_PROMISE_CATCH, FAM_PROMISE, ret_promise_unknown, false},
    {"finally", M_PROMISE_FINALLY, FAM_PROMISE, ret_promise_unknown, false},
    {NULL, 0, FAM_PROMISE, NULL, false},
};

static const MethodInfo MATH_METHODS[] = {
    {"floor", M_MATH_FLOOR, FAM_HOST, ret_number, false},
    {"ceil", M_MATH_CEIL, FAM_HOST, ret_number, false},
    {"round", M_MATH_ROUND, FAM_HOST, ret_number, false},
    {"trunc", M_MATH_TRUNC, FAM_HOST, ret_number, false},
    {"abs", M_MATH_ABS, FAM_HOST, ret_number, false},
    {"sqrt", M_MATH_SQRT, FAM_HOST, ret_number, false},
    {"pow", M_MATH_POW, FAM_HOST, ret_number, false},
    {"max", M_MATH_MAX, FAM_HOST, ret_number, false},
    {"min", M_MATH_MIN, FAM_HOST, ret_number, false},
    {"random", M_MATH_RANDOM, FAM_HOST, ret_number, false},
    {"sign", M_MATH_SIGN, FAM_HOST, ret_number, false},
    {"log", M_MATH_LOG, FAM_HOST, ret_number, false},
    {"exp", M_MATH_EXP, FAM_HOST, ret_number, false},
    {"sin", M_MATH_SIN, FAM_HOST, ret_number, false},
    {"cos", M_MATH_COS, FAM_HOST, ret_number, false},
    {"tan", M_MATH_TAN, FAM_HOST, ret_number, false},
    {"asin", M_MATH_ASIN, FAM_HOST, ret_number, false},
    {"acos", M_MATH_ACOS, FAM_HOST, ret_number, false},
    {"atan", M_MATH_ATAN, FAM_HOST, ret_number, false},
    {"atan2", M_MATH_ATAN2, FAM_HOST, ret_number, false},
    {"sinh", M_MATH_SINH, FAM_HOST, ret_number, false},
    {"cosh", M_MATH_COSH, FAM_HOST, ret_number, false},
    {"tanh", M_MATH_TANH, FAM_HOST, ret_number, false},
    {"asinh", M_MATH_ASINH, FAM_HOST, ret_number, false},
    {"acosh", M_MATH_ACOSH, FAM_HOST, ret_number, false},
    {"atanh", M_MATH_ATANH, FAM_HOST, ret_number, false},
    {"cbrt", M_MATH_CBRT, FAM_HOST, ret_number, false},
    {"hypot", M_MATH_HYPOT, FAM_HOST, ret_number, false},
    {"log2", M_MATH_LOG2, FAM_HOST, ret_number, false},
    {"log10", M_MATH_LOG10, FAM_HOST, ret_number, false},
    {"log1p", M_MATH_LOG1P, FAM_HOST, ret_number, false},
    {"expm1", M_MATH_EXPM1, FAM_HOST, ret_number, false},
    {"fround", M_MATH_FROUND, FAM_HOST, ret_number, false},
    {"imul", M_MATH_IMUL, FAM_HOST, ret_number, false},
    {"clz32", M_MATH_CLZ32, FAM_HOST, ret_number, false},
    {"f16round", M_MATH_F16ROUND, FAM_HOST, ret_number, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static const MethodInfo JSON_METHODS[] = {
    {"stringify", M_JSON_STRINGIFY, FAM_HOST, ret_string_or_undefined, false},
    {"parse", M_JSON_PARSE, FAM_HOST, ret_unknown, false},
    {"reader", M_JSTREAM_READER, FAM_HOST, ret_number, false},
    {"push", M_JSTREAM_PUSH, FAM_HOST, ret_unknown, false},
    {"next", M_JSTREAM_NEXT, FAM_HOST, ret_unknown, false},
    {"end", M_JSTREAM_END, FAM_HOST, ret_unknown, false},
    {"done", M_JSTREAM_DONE, FAM_HOST, ret_boolean, false},
    {"close", M_JSTREAM_CLOSE, FAM_HOST, ret_undefined, false},
    {"position", M_JSTREAM_POSITION, FAM_HOST, ret_object, false},
    {"writer", M_JSTREAM_WRITER, FAM_HOST, ret_number, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static const MethodInfo OBJECT_METHODS[] = {
    {"keys", M_OBJ_KEYS, FAM_HOST, ret_string_array, false},
    {"values", M_OBJ_VALUES, FAM_HOST, ret_unknown_array, false},
    {"entries", M_OBJ_ENTRIES, FAM_HOST, ret_unknown_array, false},
    {"hasOwn", M_OBJ_HASOWN, FAM_HOST, ret_boolean, false},
    {"assign", M_OBJ_ASSIGN, FAM_HOST, ret_object, false},
    {"fromEntries", M_OBJ_FROM_ENTRIES, FAM_HOST, ret_object, false},
    {"groupBy", M_OBJ_GROUPBY, FAM_HOST, ret_object, false},
    // `undefined` for a key the value does not own, so the answer is not an object.
    {"getOwnPropertyDescriptor", M_OBJ_GETOWNDESCRIPTOR, FAM_HOST, ret_unknown, false},
    // In this runtime the own keys of a plain object are already insertion
    // ordered and every field of a class instance is enumerable, so
    // getOwnPropertyNames answers what Object.keys answers. It exists for
    // compatibility with the reference, not because a program here can tell
    // them apart.
    {"getOwnPropertyNames", M_OBJ_GETOWNNAMES, FAM_HOST, ret_string_array, false},
    {"is", M_OBJ_IS, FAM_HOST, ret_boolean, false},
    // The reference's integrity predicates answer constants here, because
    // nothing in this language can change an object's integrity: no object is
    // frozen or sealed, and every object is extensible. They are typed as the
    // booleans they are, so a program that branches on one compiles and is
    // branching on nothing -- the divergence note says so.
    {"isFrozen", M_OBJ2_IS_FROZEN, FAM_HOST, ret_boolean, false},
    {"isSealed", M_OBJ2_IS_SEALED, FAM_HOST, ret_boolean, false},
    {"isExtensible", M_OBJ2_IS_EXTENSIBLE, FAM_HOST, ret_boolean, false},
    // The plural of getOwnPropertyDescriptor, over the same own keys.
    {"getOwnPropertyDescriptors", M_OBJ2_GET_OWN_DESCRIPTORS, FAM_HOST, ret_object, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static const MethodInfo ARRAY_STATIC_METHODS[] = {
    {"isArray", M_ARR_ISARRAY, FAM_HOST, ret_boolean, false},
    {"from", M_ARR_FROM, FAM_HOST, ret_from, false},
    {"fromAsync", M_ARR_FROM_ASYNC, FAM_HOST, ret_promise_array, false},
    {"of", M_ARR_OF, FAM_HOST, ret_of, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static const MethodInfo ENV_METHODS[] = {
    {"get", M_ENV_GET, FAM_HOST, ret_string_or_undefined, false},
    {"has", M_ENV_HAS, FAM_HOST, ret_boolean, false},
    {"all", M_ENV_ALL, FAM_HOST, ret_object, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static const MethodInfo PROMISE_METHODS[] = {
    {"all", M_PROMISE_ALL, FAM_HOST, ret_promise_array, false},
    {"allSettled", M_PROMISE_ALL_SETTLED, FAM_HOST, ret_promise_array, false},
    {"race", M_PROMISE_RACE, FAM_HOST, ret_promise_unknown, false},
    {"any", M_PROMISE_ANY, FAM_HOST, ret_promise_unknown, false},
    {"try", M_PROMISE_TRY, FAM_HOST, ret_promise_unknown, false},
    {"withResolvers", M_PROMISE_WITH_RESOLVERS, FAM_HOST, ret_unknown, false},
    {"resolve", M_PROMISE_RESOLVE, FAM_HOST, ret_promise_unknown, false},
    {"reject", M_PROMISE_REJECT, FAM_HOST, ret_promise_unknown, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static Ty *prop_number_array(void) { return ty_array(T_f64); }
static Ty *prop_string_array(void) { return ty_array(T_string); }
static Ty *prop_number(void) { return T_f64; }
static Ty *prop_boolean(void) { return T_boolean; }
static Ty *prop_string(void) { return T_string; }
static Ty *prop_object(void) { return T_object; }

// Math constants, registered beside its methods: the runtime answers the same
// four names when the object is read through `any`.
// Number's constants. A wrong one is silent everywhere at once, which is why
// each is pinned against the reference in a case.
static const struct {
    const char *name;
    double value;
} NUMBER_CONSTANTS[] = {
    {"EPSILON", 2.220446049250313e-16},
    {"MAX_SAFE_INTEGER", 9007199254740991.0},
    {"MIN_SAFE_INTEGER", -9007199254740991.0},
    {"MAX_VALUE", 1.7976931348623157e308},
    {"MIN_VALUE", 5e-324},
    {"NaN", 0.0 / 0.0},
    {"POSITIVE_INFINITY", 1.0 / 0.0},
    {"NEGATIVE_INFINITY", -1.0 / 0.0},
    {NULL, 0.0},
};

bool number_constant(const char *name, double *out) {
    for (int i = 0; NUMBER_CONSTANTS[i].name; i++) {
        if (strcmp(NUMBER_CONSTANTS[i].name, name) == 0) {
            *out = NUMBER_CONSTANTS[i].value;
            return true;
        }
    }
    return false;
}

static const PropInfo MATH_PROPS[] = {
    {"PI", prop_number}, {"E", prop_number}, {"LN2", prop_number},
    {"LN10", prop_number}, {"LOG2E", prop_number}, {"LOG10E", prop_number},
    {"SQRT2", prop_number}, {"SQRT1_2", prop_number}, {NULL, NULL},
};

static const PropInfo TERMINAL_PROPS[] = {
    {"size", prop_number_array},
    {"columns", prop_number},
    {"rows", prop_number},
    {"isTTY", prop_boolean},
    {NULL, NULL},
};

// POSIX constants, so C-style code can build flags and modes by name.
static const PropInfo FS_PROPS[] = {
    {"O_RDONLY", prop_number}, {"O_WRONLY", prop_number},
    {"O_RDWR", prop_number}, {"O_CREAT", prop_number},
    {"O_EXCL", prop_number}, {"O_TRUNC", prop_number},
    {"O_APPEND", prop_number}, {"O_NOFOLLOW", prop_number},
    {"O_CLOEXEC", prop_number}, {"O_SYNC", prop_number},
    {"O_DIRECTORY", prop_number},
    {"S_IRWXU", prop_number}, {"S_IRUSR", prop_number},
    {"S_IWUSR", prop_number}, {"S_IXUSR", prop_number},
    {"S_IRWXG", prop_number}, {"S_IRGRP", prop_number},
    {"S_IWGRP", prop_number}, {"S_IXGRP", prop_number},
    {"S_IRWXO", prop_number}, {"S_IROTH", prop_number},
    {"S_IWOTH", prop_number}, {"S_IXOTH", prop_number},
    {"F_OK", prop_number}, {"R_OK", prop_number}, {"W_OK", prop_number},
    {"X_OK", prop_number}, {"COPYFILE_EXCL", prop_number},
    {"COPYFILE_FICLONE", prop_number}, {"COPYFILE_FICLONE_FORCE", prop_number},
    {"S_IFMT", prop_number}, {"S_IFREG", prop_number}, {"S_IFDIR", prop_number},
    {"S_IFLNK", prop_number}, {"S_IFIFO", prop_number}, {"S_IFSOCK", prop_number},
    {"S_IFBLK", prop_number}, {"S_IFCHR", prop_number},
    {"promises", prop_object},
    {NULL, NULL},
};

static const MethodInfo BASE64_METHODS[] = {
    {"encode", M_BASE64_ENCODE, FAM_HOST, ret_string, false},
    {"decode", M_BASE64_DECODE, FAM_HOST, ret_string, false},
    {"encodeUrl", M_BASE64_ENCODE_URL, FAM_HOST, ret_string, false},
    {"decodeUrl", M_BASE64_DECODE_URL, FAM_HOST, ret_string, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// gzip: the container the runtime already reads, now written too.
static const MethodInfo GZIP_METHODS[] = {
    {"compress", M_GZIP_COMPRESS, FAM_HOST, ret_string, false},
    {"decompress", M_GZIP_DECOMPRESS, FAM_HOST, ret_string, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static const MethodInfo DNS_METHODS[] = {
    {"lookup", M_DNS_LOOKUP, FAM_HOST, ret_string_array, false},
    {"lookupAsync", M_DNS_LOOKUP_ASYNC, FAM_HOST, ret_promise_unknown, false},
    {"reverse", M_DNS_REVERSE, FAM_HOST, ret_string_array, false},
    {"getServers", M_DNS_GET_SERVERS, FAM_HOST, ret_string_array, false},
    {"getDefaultResultOrder", M_DNS_GET_RESULT_ORDER, FAM_HOST, ret_string, false},
    {"setDefaultResultOrder", M_DNS_SET_RESULT_ORDER, FAM_HOST, ret_undefined, false},
    {"lookupService", M_DNS_LOOKUP_SERVICE, FAM_HOST, ret_object, false},
    {"reverseAsync", M_DNS_REVERSE_ASYNC, FAM_HOST, ret_promise_unknown, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// stream: chunked reads and writes over a file descriptor. A handle is a
// number, so one can be stored, passed and closed like a descriptor.
static const MethodInfo STREAM_METHODS[] = {
    {"reader", M_STREAM_READER, FAM_HOST, ret_number, false},
    {"writer", M_STREAM_WRITER, FAM_HOST, ret_number, false},
    {"read", M_STREAM_READ, FAM_HOST, ret_string_or_null, false},
    {"write", M_STREAM_WRITE, FAM_HOST, ret_number, false},
    {"flush", M_STREAM_FLUSH, FAM_HOST, ret_number, false},
    {"close", M_STREAM_CLOSE, FAM_HOST, ret_undefined, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// zlib: the container forms of the DEFLATE encoder gzip already uses.
static const MethodInfo ZLIB_METHODS[] = {
    {"deflate", M_ZLIB_DEFLATE, FAM_HOST, ret_string, false},
    {"inflate", M_ZLIB_INFLATE, FAM_HOST, ret_string, false},
    {"deflateRaw", M_ZLIB_DEFLATE_RAW, FAM_HOST, ret_string, false},
    {"inflateRaw", M_ZLIB_INFLATE_RAW, FAM_HOST, ret_string, false},
    // The reference's spellings of the four above, plus the two gzip calls and
    // the two checksums. `deflateSync(text)` and `deflate(text)` are one code
    // path, which is the claim the case makes.
    {"deflateSync", M_ZLIB2_DEFLATE_SYNC, FAM_HOST, ret_string, false},
    {"inflateSync", M_ZLIB2_INFLATE_SYNC, FAM_HOST, ret_string, false},
    {"deflateRawSync", M_ZLIB2_DEFLATE_RAW_SYNC, FAM_HOST, ret_string, false},
    {"inflateRawSync", M_ZLIB2_INFLATE_RAW_SYNC, FAM_HOST, ret_string, false},
    {"gzipSync", M_ZLIB2_GZIP_SYNC, FAM_HOST, ret_string, false},
    {"gunzipSync", M_ZLIB2_GUNZIP_SYNC, FAM_HOST, ret_string, false},
    {"crc32", M_ZLIB2_CRC32, FAM_HOST, ret_number, false},
    {"crc32c", M_ZLIB2_CRC32C, FAM_HOST, ret_number, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// tar: an archive read into entries behind a handle, and written back out.
// `entry` answers the metadata and `data` the file's bytes, so listing a large
// archive does not copy every member's contents.
static const MethodInfo TAR_METHODS[] = {
    {"read", M_TAR_READ, FAM_HOST, ret_number, false},
    {"count", M_TAR_COUNT, FAM_HOST, ret_number, false},
    {"entry", M_TAR_ENTRY, FAM_HOST, ret_object, false},
    {"data", M_TAR_DATA, FAM_HOST, ret_string, false},
    {"find", M_TAR_FIND, FAM_HOST, ret_number, false},
    {"close", M_TAR_CLOSE, FAM_HOST, ret_undefined, false},
    {"write", M_TAR_WRITE, FAM_HOST, ret_string, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// zip: an archive read through its central directory, behind a handle, and
// written back out with stored or deflated members.
static const MethodInfo ZIP_METHODS[] = {
    {"read", M_ZIP_READ, FAM_HOST, ret_number, false},
    {"count", M_ZIP_COUNT, FAM_HOST, ret_number, false},
    {"entry", M_ZIP_ENTRY, FAM_HOST, ret_object, false},
    {"data", M_ZIP_DATA, FAM_HOST, ret_string, false},
    {"find", M_ZIP_FIND, FAM_HOST, ret_number, false},
    {"close", M_ZIP_CLOSE, FAM_HOST, ret_undefined, false},
    {"write", M_ZIP_WRITE, FAM_HOST, ret_string, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// lz4: the frame format around the block format.
static const MethodInfo LZ4_METHODS[] = {
    {"compress", M_LZ4_COMPRESS, FAM_HOST, ret_string, false},
    {"decompress", M_LZ4_DECOMPRESS, FAM_HOST, ret_string, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// snappy: the raw block format.
static const MethodInfo SNAPPY_METHODS[] = {
    {"compress", M_SNAPPY_COMPRESS, FAM_HOST, ret_string, false},
    {"decompress", M_SNAPPY_DECOMPRESS, FAM_HOST, ret_string, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// zstd: the system libzstd's frame format.
static const MethodInfo ZSTD_METHODS[] = {
    {"compress", M_ZSTD_COMPRESS, FAM_HOST, ret_string, false},
    {"decompress", M_ZSTD_DECOMPRESS, FAM_HOST, ret_string, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// crush: the .cr container v1 and its LZ engine.
static const MethodInfo CRUSH_METHODS[] = {
    {"compress", M_CRUSH_COMPRESS, FAM_HOST, ret_string, false},
    {"decompress", M_CRUSH_DECOMPRESS, FAM_HOST, ret_string, false},
    {"compressDir", M_CRUSH_COMPRESS_DIR, FAM_HOST, ret_string, false},
    {"list", M_CRUSH_LIST, FAM_HOST, ret_unknown_array, false},
    {"extract", M_CRUSH_EXTRACT, FAM_HOST, ret_unknown_array, false},
    {"extractTo", M_CRUSH_EXTRACT_TO, FAM_HOST, ret_number, false},
    {"compressFile", M_CRUSH_COMPRESS_FILE, FAM_HOST, ret_number, false},
    {"extractFiles", M_CRUSH_EXTRACT_FILES, FAM_HOST, ret_number, false},
    {"readRange", M_CRUSH_READ_RANGE, FAM_HOST, ret_string, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// xz: the system liblzma's .xz stream.
static const MethodInfo XZ_METHODS[] = {
    {"compress", M_XZ_COMPRESS, FAM_HOST, ret_string, false},
    {"decompress", M_XZ_DECOMPRESS, FAM_HOST, ret_string, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// csv: records of fields, read into rows and written back out.
static const MethodInfo CSV_METHODS[] = {
    {"parse", M_CSV_PARSE, FAM_HOST, ret_unknown, false},
    {"stringify", M_CSV_STRINGIFY, FAM_HOST, ret_string, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// toml: a document read into the objects a program already walks.
static const MethodInfo TOML_METHODS[] = {
    {"parse", M_TOML_PARSE, FAM_HOST, ret_unknown, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// cbor: the value model written as one binary item.
static const MethodInfo CBOR_METHODS[] = {
    {"encode", M_CBOR_ENCODE, FAM_HOST, ret_string, false},
    {"decode", M_CBOR_DECODE, FAM_HOST, ret_unknown, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// msgpack: the value model written in the wire's type-byte form.
static const MethodInfo MSGPACK_METHODS[] = {
    {"encode", M_MSGPACK_ENCODE, FAM_HOST, ret_string, false},
    {"decode", M_MSGPACK_DECODE, FAM_HOST, ret_unknown, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// yaml: the block subset documents are written in.
static const MethodInfo YAML_METHODS[] = {
    {"parse", M_YAML_PARSE, FAM_HOST, ret_unknown, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// proto: the protocol buffers wire format, driven by a schema object.
static const MethodInfo PROTO_METHODS[] = {
    {"encode", M_PROTO_ENCODE, FAM_HOST, ret_string, false},
    {"decode", M_PROTO_DECODE, FAM_HOST, ret_unknown, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// md: Markdown rendered to HTML.
static const MethodInfo MD_METHODS[] = {
    {"toHtml", M_MD_TOHTML, FAM_HOST, ret_string, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// toon: the Token-Oriented Object Notation document format.
static const MethodInfo TOON_METHODS[] = {
    {"parse", M_TOON_PARSE, FAM_HOST, ret_unknown, false},
    {"stringify", M_TOON_STRINGIFY, FAM_HOST, ret_string, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static const MethodInfo PROCESS_METHODS[] = {
    {"exit", M_PROCESS_EXIT, FAM_HOST, ret_undefined, false},
    {"cwd", M_PROCESS_CWD, FAM_HOST, ret_string, false},
    {"chdir", M_PROCESS_CHDIR, FAM_HOST, ret_undefined, false},
    {"kill", M_PROCESS_KILL, FAM_HOST, ret_boolean, false},
    {"spawn", M_PROCESS_SPAWN, FAM_HOST, ret_number, false},
    {"wait", M_PROCESS_WAIT, FAM_HOST, ret_object, false},
    {"poll", M_PROCESS_POLL, FAM_HOST, ret_object, false},
    {"exec", M_PROCESS_EXEC, FAM_HOST, ret_object, false},
    {"signalName", M_PROCESS_SIGNAL_NAME, FAM_HOST, ret_string_or_undefined, false},
    {"signalNumber", M_PROCESS_SIGNAL_NUMBER, FAM_HOST, ret_number_undefined, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// process.stdout and process.stderr are one method each; they are registered
// so a typed program sees them, and the runtime answers them on the same tags.
static const MethodInfo STDOUT_METHODS[] = {
    {"write", M_PROCESS_STDOUT_WRITE, FAM_HOST, ret_number, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static const MethodInfo STDERR_METHODS[] = {
    {"write", M_PROCESS_STDERR_WRITE, FAM_HOST, ret_number, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static const MethodInfo CRYPTO_METHODS[] = {
    {"md5", M_CRYPTO_MD5, FAM_HOST, ret_string, false},
    {"sha1", M_CRYPTO_SHA1, FAM_HOST, ret_string, false},
    {"sha256", M_CRYPTO_SHA256, FAM_HOST, ret_string, false},
    {"sha512", M_CRYPTO_SHA512, FAM_HOST, ret_string, false},
    {"hash", M_CRYPTO_HASH, FAM_HOST, ret_string, false},
    {"hmac", M_CRYPTO_HMAC, FAM_HOST, ret_string, false},
    {"pbkdf2", M_CRYPTO_PBKDF2, FAM_HOST, ret_string, false},
    {"randomBytes", M_CRYPTO_RANDOM_BYTES, FAM_HOST, ret_number_array, false},
    {"randomHex", M_CRYPTO_RANDOM_HEX, FAM_HOST, ret_string, false},
    {"randomInt", M_CRYPTO_RANDOM_INT, FAM_HOST, ret_number, false},
    {"uuid", M_CRYPTO_UUID, FAM_HOST, ret_string, false},
    {"aesEncrypt", M_CRYPTO_AES_ENCRYPT, FAM_HOST, ret_string, false},
    {"aesDecrypt", M_CRYPTO_AES_DECRYPT, FAM_HOST, ret_string, false},
    {"equal", M_CRYPTO_EQUAL, FAM_HOST, ret_boolean, false},
    // The reference's spelling of what this tree already answers, and the four
    // names it answers nothing for: a digest name is a string in both, and the
    // derived key is the hex string every other digest here answers rather than
    // a buffer.
    {"randomUUID", M_CRYPTO2_RANDOM_UUID, FAM_HOST, ret_string, false},
    {"pbkdf2Sync", M_CRYPTO2_PBKDF2_SYNC, FAM_HOST, ret_string, false},
    {"hkdfSync", M_CRYPTO2_HKDF_SYNC, FAM_HOST, ret_string, false},
    {"timingSafeEqual", M_CRYPTO2_TIMING_SAFE_EQUAL, FAM_HOST, ret_boolean, false},
    {"getHashes", M_CRYPTO2_GET_HASHES, FAM_HOST, ret_string_array, false},
    {"getFips", M_CRYPTO2_GET_FIPS, FAM_HOST, ret_number, false},
    {"setFips", M_CRYPTO2_SET_FIPS, FAM_HOST, ret_undefined, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// Structured logging: the four level methods share one implementation in the
// runtime and differ only in the id, so the table is the whole surface.
static const MethodInfo LOG_METHODS[] = {
    {"debug", M_LOG_DEBUG, FAM_HOST, ret_undefined, false},
    {"info", M_LOG_INFO, FAM_HOST, ret_undefined, false},
    {"warn", M_LOG_WARN, FAM_HOST, ret_undefined, false},
    {"error", M_LOG_ERROR, FAM_HOST, ret_undefined, false},
    {"setLevel", M_LOG_SET_LEVEL, FAM_HOST, ret_undefined, false},
    {"level", M_LOG_GET_LEVEL, FAM_HOST, ret_string, false},
    {"setFormat", M_LOG_SET_FORMAT, FAM_HOST, ret_undefined, false},
    {"setOutput", M_LOG_SET_OUTPUT, FAM_HOST, ret_undefined, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// Unicode text: normalization, case mapping and width. The string methods of
// the same name that already exist are per-code-point; these are the ones that
// need whole-text state (decomposition, folding, grapheme clusters).
static const MethodInfo UNICODE_METHODS[] = {
    {"normalize", M_UNICODE_NORMALIZE, FAM_HOST, ret_string, false},
    {"lower", M_UNICODE_LOWER, FAM_HOST, ret_string, false},
    {"upper", M_UNICODE_UPPER, FAM_HOST, ret_string, false},
    {"fold", M_UNICODE_FOLD, FAM_HOST, ret_string, false},
    {"equalFold", M_UNICODE_EQUAL_FOLD, FAM_HOST, ret_boolean, false},
    {"width", M_UNICODE_WIDTH, FAM_HOST, ret_number, false},
    {"truncate", M_UNICODE_TRUNCATE, FAM_HOST, ret_string, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// The embedded database. Handles are numbers, so the result types are the
// ordinary ones; `column` answers whatever the stored type is.
static const MethodInfo SQLITE_METHODS[] = {
    {"open", M_SQLITE_OPEN, FAM_HOST, ret_number, false},
    {"close", M_SQLITE_CLOSE, FAM_HOST, ret_undefined, false},
    {"exec", M_SQLITE_EXEC, FAM_HOST, ret_number, false},
    {"prepare", M_SQLITE_PREPARE, FAM_HOST, ret_number, false},
    {"bind", M_SQLITE_BIND, FAM_HOST, ret_undefined, false},
    {"step", M_SQLITE_STEP, FAM_HOST, ret_boolean, false},
    {"column", M_SQLITE_COLUMN, FAM_HOST, ret_unknown, false},
    {"columnType", M_SQLITE_COLUMN_TYPE, FAM_HOST, ret_string, false},
    {"finalize", M_SQLITE_FINALIZE, FAM_HOST, ret_undefined, false},
    {"lastInsertRowid", M_SQLITE_LAST_INSERT_ROWID, FAM_HOST, ret_number, false},
    {"changes", M_SQLITE_CHANGES, FAM_HOST, ret_number, false},
    {"errmsg", M_SQLITE_ERRMSG, FAM_HOST, ret_string, false},
    {"available", M_SQLITE_AVAILABLE, FAM_HOST, ret_boolean, false},
    {"version", M_SQLITE_VERSION, FAM_HOST, ret_string, false},
    {"openWith", M_SQLITE_OPEN_WITH, FAM_HOST, ret_number, false},
    {"columnBlob", M_SQLITE_COLUMN_BLOB, FAM_HOST, ret_number_array, false},
    {"columnCount", M_SQLITE_COLUMN_COUNT, FAM_HOST, ret_number, false},
    {"columnName", M_SQLITE_COLUMN_NAME, FAM_HOST, ret_string, false},
    {"errorCode", M_SQLITE_ERROR_CODE, FAM_HOST, ret_number, false},
    {"errorName", M_SQLITE_ERROR_NAME, FAM_HOST, ret_string, false},
    {"bindCount", M_SQLITE_BIND_COUNT, FAM_HOST, ret_number, false},
    {"columnDeclType", M_SQLITE_COLUMN_DECLTYPE, FAM_HOST, ret_string, false},
    {"reset", M_SQLITE_RESET, FAM_HOST, ret_undefined, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// Manual memory: explicit allocation and release, checked at run time.
static const MethodInfo URL_METHODS[] = {
    {"parse", M_URL_PARSE, FAM_HOST, ret_object, false},
    {"format", M_URL_FORMAT, FAM_HOST, ret_string, false},
    {"encode", M_URL_ENCODE, FAM_HOST, ret_string, false},
    {"decode", M_URL_DECODE, FAM_HOST, ret_string, false},
    {"encodeComponent", M_URL_ENCODE_COMPONENT, FAM_HOST, ret_string, false},
    {"decodeComponent", M_URL_DECODE_COMPONENT, FAM_HOST, ret_string, false},
    {"searchParams", M_URL_SEARCH_PARAMS, FAM_HOST, ret_object, false},
    // The reference's file-URL pair. `pathToFileURL` answers the parsed URL this
    // runtime answers for every URL -- there is no URL class here -- and
    // `fileURLToPath` takes that object or the href it carries.
    {"pathToFileURL", M_URL2_PATH_TO_FILE_URL, FAM_HOST, ret_object, false},
    {"fileURLToPath", M_URL2_FILE_URL_TO_PATH, FAM_HOST, ret_string, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static const MethodInfo PATH_METHODS[] = {
    {"join", M_PATH_JOIN, FAM_HOST, ret_string, false},
    {"resolve", M_PATH_RESOLVE, FAM_HOST, ret_string, false},
    {"basename", M_PATH_BASENAME, FAM_HOST, ret_string, false},
    {"dirname", M_PATH_DIRNAME, FAM_HOST, ret_string, false},
    {"extname", M_PATH_EXTNAME, FAM_HOST, ret_string, false},
    {"normalize", M_PATH_NORMALIZE, FAM_HOST, ret_string, false},
    {"relative", M_PATH_RELATIVE, FAM_HOST, ret_string, false},
    {"isAbsolute", M_PATH_ISABSOLUTE, FAM_HOST, ret_boolean, false},
    {"sep", M_PATH_SEP, FAM_HOST, ret_string, false},
    {"delimiter", M_PATH_DELIMITER, FAM_HOST, ret_string, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// The namespace a running program loads compiled libraries through. `open`
// answers a handle; `sym` and `value` answer a callable or a constant after the
// signature in the library's manifest has been checked against the one the
// caller states; `libs` answers what is loaded. See docs/dynamic-libraries.md.
static const MethodInfo DYN_METHODS[] = {
    {"open", M_DYN_OPEN, FAM_HOST, ret_object, false},
    {"sym", M_DYN_SYM, FAM_HOST, ret_object, false},
    {"value", M_DYN_VALUE, FAM_HOST, ret_object, false},
    {"libs", M_DYN_LIBS, FAM_HOST, ret_object, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static const MethodInfo MEMORY_METHODS[] = {
    {"alloc", M_MEM_ALLOC, FAM_HOST, ret_buffer, false},
    {"free", M_MEM_FREE, FAM_HOST, ret_undefined, false},
    {"read", M_MEM_READ, FAM_HOST, ret_number, false},
    {"write", M_MEM_WRITE, FAM_HOST, ret_undefined, false},
    {"readString", M_MEM_READ_STRING, FAM_HOST, ret_string, false},
    {"writeString", M_MEM_WRITE_STRING, FAM_HOST, ret_undefined, false},
    {"size", M_MEM_SIZE, FAM_HOST, ret_number, false},
    // A view over memory a C function owns: bounded access, never freed by
    // memory.free. The call and the pointer conversion are unsafe-only.
    {"view", M_MEM_VIEW, FAM_HOST, ret_buffer, false},
    {"collect", M_MEM_COLLECT, FAM_HOST, ret_undefined, false},
    {"liveBytes", M_MEM_LIVE, FAM_HOST, ret_number, false},
    {"stats", M_MEM_STATS, FAM_HOST, ret_object, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// A buffer's typed access: the widths the tagged value layout holds, read and
// written in little-endian byte order. The value is a `word` at 64 bits and a
// number of the named unsigned width below it; the buffer checks that the whole
// access sits inside its length.
static const MethodInfo BUF_METHODS[] = {
    {"getByte", M_BUF_GET_BYTE, FAM_HOST, ret_u8, false},
    {"setByte", M_BUF_SET_BYTE, FAM_HOST, ret_undefined, false},
    {"getU16", M_BUF_GET_U16, FAM_HOST, ret_u16, false},
    {"setU16", M_BUF_SET_U16, FAM_HOST, ret_undefined, false},
    {"getU32", M_BUF_GET_U32, FAM_HOST, ret_u32, false},
    {"setU32", M_BUF_SET_U32, FAM_HOST, ret_undefined, false},
    {"getWord", M_BUF_GET_WORD, FAM_HOST, ret_word, false},
    {"setWord", M_BUF_SET_WORD, FAM_HOST, ret_undefined, false},
    {"ptr", M_BUF_PTR, FAM_HOST, ret_ptr, false},
    {"getPtr", M_BUF_GET_PTR, FAM_HOST, ret_ptr, false},
    {"setPtr", M_BUF_SET_PTR, FAM_HOST, ret_undefined, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// TCP sockets: descriptors are plain numbers, so they compose with the rest
// of the language.
static const MethodInfo NET_METHODS[] = {
    {"listen", M_NET_LISTEN, FAM_HOST, ret_number, false},
    {"accept", M_NET_ACCEPT, FAM_HOST, ret_number, false},
    {"connect", M_NET_CONNECT, FAM_HOST, ret_number, false},
    {"send", M_NET_SEND, FAM_HOST, ret_number, false},
    {"recv", M_NET_RECV, FAM_HOST, ret_string, false},
    {"close", M_NET_CLOSE, FAM_HOST, ret_undefined, false},
    {"localPort", M_NET_LOCAL_PORT, FAM_HOST, ret_number, false},
    {"setTimeout", M_NET_SET_TIMEOUT, FAM_HOST, ret_undefined, false},
    {"udpBind", M_NET_UDP_BIND, FAM_HOST, ret_number, false},
    {"udpConnect", M_NET_UDP_CONNECT, FAM_HOST, ret_number, false},
    {"udpSend", M_NET_UDP_SEND, FAM_HOST, ret_number, false},
    {"udpRecv", M_NET_UDP_RECV, FAM_HOST, ret_object, false},
    {"resolve", M_NET_RESOLVE, FAM_HOST, ret_string_array, false},
    {"shutdown", M_NET_SHUTDOWN, FAM_HOST, ret_undefined, false},
    {"peerAddress", M_NET_PEER_ADDRESS, FAM_HOST, ret_object, false},
    {"localAddress", M_NET_LOCAL_ADDRESS, FAM_HOST, ret_object, false},
    {"setBroadcast", M_NET_SET_BROADCAST, FAM_HOST, ret_undefined, false},
    {"resolveMx", M_NET_RESOLVE_MX, FAM_HOST, ret_unknown_array, false},
    {"resolveTxt", M_NET_RESOLVE_TXT, FAM_HOST, ret_string_array, false},
    {"resolveSrv", M_NET_RESOLVE_SRV, FAM_HOST, ret_unknown_array, false},
    {"isIP", M_NET_ISIP, FAM_HOST, ret_number, false},
    {"isIPv4", M_NET_ISIPV4, FAM_HOST, ret_boolean, false},
    {"isIPv6", M_NET_ISIPV6, FAM_HOST, ret_boolean, false},
    {"sendBytes", M_NET_SEND_BYTES, FAM_HOST, ret_number, false},
    {"recvBytes", M_NET_RECV_BYTES, FAM_HOST, ret_number_array, false},
    {"available", M_NET_AVAILABLE, FAM_HOST, ret_number, false},
    {"isConnected", M_NET_IS_CONNECTED, FAM_HOST, ret_boolean, false},
    {"socketType", M_NET_SOCKET_TYPE, FAM_HOST, ret_string, false},
    {"listenUnix", M_NET_LISTEN_UNIX, FAM_HOST, ret_number, false},
    {"connectUnix", M_NET_CONNECT_UNIX, FAM_HOST, ret_number, false},
    {"udpSendBytes", M_NET_UDP_SEND_BYTES, FAM_HOST, ret_number, false},
    {"udpRecvBytes", M_NET_UDP_RECV_BYTES, FAM_HOST, ret_object, false},
    {"noDelay", M_NET_NO_DELAY, FAM_HOST, ret_boolean, false},
    {"setNoDelay", M_NET_SET_NO_DELAY, FAM_HOST, ret_undefined, false},
    {"keepAlive", M_NET_KEEP_ALIVE, FAM_HOST, ret_boolean, false},
    {"setKeepAlive", M_NET_SET_KEEP_ALIVE, FAM_HOST, ret_undefined, false},
    {"ttl", M_NET_TTL, FAM_HOST, ret_number, false},
    {"setTtl", M_NET_SET_TTL, FAM_HOST, ret_undefined, false},
    {"recvBuffer", M_NET_RECV_BUFFER, FAM_HOST, ret_number, false},
    {"sendBuffer", M_NET_SEND_BUFFER, FAM_HOST, ret_number, false},
    {"setRecvBuffer", M_NET_SET_RECV_BUFFER, FAM_HOST, ret_undefined, false},
    {"setSendBuffer", M_NET_SET_SEND_BUFFER, FAM_HOST, ret_undefined, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static const MethodInfo HTTP_METHODS[] = {
    {"request", M_HTTP_REQUEST, FAM_HOST, ret_object, false},
    {"get", M_HTTP_GET, FAM_HOST, ret_object, false},
    {"post", M_HTTP_POST, FAM_HOST, ret_object, false},
    {"listen", M_HTTP_LISTEN, FAM_HOST, ret_number, false},
    {"serve", M_HTTP_SERVE, FAM_HOST, ret_undefined, true},
    {"serveOnce", M_HTTP_SERVE_ONCE, FAM_HOST, ret_object, true},
    {"urlEncode", M_HTTP_URL_ENCODE, FAM_HOST, ret_string, false},
    {"urlDecode", M_HTTP_URL_DECODE, FAM_HOST, ret_string, false},
    {"put", M_HTTP_PUT, FAM_HOST, ret_object, false},
    {"patch", M_HTTP_PATCH, FAM_HOST, ret_object, false},
    {"delete", M_HTTP_DELETE, FAM_HOST, ret_object, false},
    {"head", M_HTTP_HEAD, FAM_HOST, ret_object, false},
    {"statusText", M_HTTP_STATUS_TEXT, FAM_HOST, ret_string, false},
    {"validateHeaderName", M_HTTP_VALIDATE_HEADER_NAME, FAM_HOST, ret_undefined, false},
    {"validateHeaderValue", M_HTTP_VALIDATE_HEADER_VALUE, FAM_HOST, ret_undefined, false},
    // The reference's own validity questions, which answer instead of throwing.
    // The two `validate*` names above refuse a bad header by raising it; these
    // answer the same question as a boolean, through the same character test.
    {"isValidHeaderName", M_HTTP3_IS_VALID_HEADER_NAME, FAM_HOST, ret_boolean, false},
    {"isValidHeaderValue", M_HTTP3_IS_VALID_HEADER_VALUE, FAM_HOST, ret_boolean, false},
    {"dateHeader", M_HTTP_DATE_HEADER, FAM_HOST, ret_string, false},
    {"parseDateHeader", M_HTTP_PARSE_DATE_HEADER, FAM_HOST, ret_number, false},
    {"parseCookie", M_HTTP_PARSE_COOKIE, FAM_HOST, ret_object, false},
    {"header", M_HTTP_HEADER, FAM_HOST, ret_string, false},
    {"parseSetCookie", M_HTTP_PARSE_SET_COOKIE, FAM_HOST, ret_object, false},
    {"formatSetCookie", M_HTTP_FORMAT_SET_COOKIE, FAM_HOST, ret_string, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// WebSocket connections are addressed by their socket descriptor, like the
// TCP ones they are built on.
static const MethodInfo WS_METHODS[] = {
    {"connect", M_WS_CONNECT, FAM_HOST, ret_number, false},
    {"accept", M_WS_ACCEPT, FAM_HOST, ret_number, false},
    {"acceptRequest", M_WS_ACCEPT_REQUEST, FAM_HOST, ret_number, false},
    {"send", M_WS_SEND, FAM_HOST, ret_number, false},
    {"sendBinary", M_WS_SEND_BINARY, FAM_HOST, ret_number, false},
    {"recv", M_WS_RECV, FAM_HOST, ret_string, false},
    {"ping", M_WS_PING, FAM_HOST, ret_undefined, false},
    {"close", M_WS_CLOSE, FAM_HOST, ret_undefined, false},
    {"isOpen", M_WS_IS_OPEN, FAM_HOST, ret_boolean, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// Explicit HTTP/2 sessions: several streams share one connection.
static const MethodInfo H2_METHODS[] = {
    {"connect", M_H2_CONNECT, FAM_HOST, ret_number, false},
    {"request", M_H2_REQUEST, FAM_HOST, ret_number, false},
    {"read", M_H2_READ, FAM_HOST, ret_object, false},
    {"close", M_H2_CLOSE, FAM_HOST, ret_undefined, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// Filesystem: the Node-shaped names are synchronous, exactly like their
// *Sync aliases; the fd-based calls mirror the C/POSIX API.
static const MethodInfo FS_METHODS[] = {
    {"scanLoad", M_FS_SCAN_LOAD, FAM_HOST, ret_string, false},
    {"scanRelease", M_FS_SCAN_RELEASE, FAM_HOST, ret_undefined, false},
    {"readFile", M_FS_READ_FILE, FAM_HOST, ret_string, false},
    {"readFileSync", M_FS_READ_FILE, FAM_HOST, ret_string, false},
    {"readFileBytes", M_FS_READ_FILE_BYTES, FAM_HOST, ret_number_array, false},
    {"writeFile", M_FS_WRITE_FILE, FAM_HOST, ret_undefined, false},
    {"writeFileSync", M_FS_WRITE_FILE, FAM_HOST, ret_undefined, false},
    {"appendFile", M_FS_APPEND_FILE, FAM_HOST, ret_undefined, false},
    {"appendFileSync", M_FS_APPEND_FILE, FAM_HOST, ret_undefined, false},
    {"exists", M_FS_EXISTS, FAM_HOST, ret_boolean, false},
    {"existsSync", M_FS_EXISTS, FAM_HOST, ret_boolean, false},
    {"stat", M_FS_STAT, FAM_HOST, ret_object, false},
    {"statSync", M_FS_STAT, FAM_HOST, ret_object, false},
    {"lstat", M_FS_LSTAT, FAM_HOST, ret_object, false},
    {"lstatSync", M_FS_LSTAT, FAM_HOST, ret_object, false},
    {"access", M_FS_ACCESS, FAM_HOST, ret_boolean, false},
    {"accessSync", M_FS_ACCESS, FAM_HOST, ret_boolean, false},
    {"mkdir", M_FS_MKDIR, FAM_HOST, ret_undefined, false},
    {"mkdirSync", M_FS_MKDIR, FAM_HOST, ret_undefined, false},
    {"mkdtemp", M_FS_MKDTEMP, FAM_HOST, ret_string, false},
    {"mkdtempSync", M_FS_MKDTEMP, FAM_HOST, ret_string, false},
    // An anonymous file answers two things at once -- where it is and how to read
    // it -- so this is an object, as the reference's `{ path, fd }` is.
    {"mkstemp", M_FS_MKSTEMP, FAM_HOST, ret_object, false},
    {"mkstempSync", M_FS_MKSTEMP, FAM_HOST, ret_object, false},
    {"readdir", M_FS_READDIR, FAM_HOST, ret_unknown_array, false},
    {"readdirSync", M_FS_READDIR, FAM_HOST, ret_unknown_array, false},
    {"rmdir", M_FS_RMDIR, FAM_HOST, ret_undefined, false},
    {"rmdirSync", M_FS_RMDIR, FAM_HOST, ret_undefined, false},
    {"rm", M_FS_RM, FAM_HOST, ret_undefined, false},
    {"rmSync", M_FS_RM, FAM_HOST, ret_undefined, false},
    {"unlink", M_FS_UNLINK, FAM_HOST, ret_undefined, false},
    {"unlinkSync", M_FS_UNLINK, FAM_HOST, ret_undefined, false},
    {"rename", M_FS_RENAME, FAM_HOST, ret_undefined, false},
    {"renameSync", M_FS_RENAME, FAM_HOST, ret_undefined, false},
    {"copyFile", M_FS_COPY_FILE, FAM_HOST, ret_undefined, false},
    {"copyFileSync", M_FS_COPY_FILE, FAM_HOST, ret_undefined, false},
    {"cp", M_FS_CP, FAM_HOST, ret_undefined, false},
    {"cpSync", M_FS_CP, FAM_HOST, ret_undefined, false},
    {"realpath", M_FS_REALPATH, FAM_HOST, ret_string, false},
    {"realpathSync", M_FS_REALPATH, FAM_HOST, ret_string, false},
    {"readlink", M_FS_READLINK, FAM_HOST, ret_string, false},
    {"readlinkSync", M_FS_READLINK, FAM_HOST, ret_string, false},
    {"symlink", M_FS_SYMLINK, FAM_HOST, ret_undefined, false},
    {"symlinkSync", M_FS_SYMLINK, FAM_HOST, ret_undefined, false},
    {"link", M_FS_LINK, FAM_HOST, ret_undefined, false},
    {"linkSync", M_FS_LINK, FAM_HOST, ret_undefined, false},
    {"chmod", M_FS_CHMOD, FAM_HOST, ret_undefined, false},
    {"chmodSync", M_FS_CHMOD, FAM_HOST, ret_undefined, false},
    {"chown", M_FS_CHOWN, FAM_HOST, ret_undefined, false},
    {"chownSync", M_FS_CHOWN, FAM_HOST, ret_undefined, false},
    {"lchown", M_FS_LCHOWN, FAM_HOST, ret_undefined, false},
    {"lchownSync", M_FS_LCHOWN, FAM_HOST, ret_undefined, false},
    {"utimes", M_FS_UTIMES, FAM_HOST, ret_undefined, false},
    {"utimesSync", M_FS_UTIMES, FAM_HOST, ret_undefined, false},
    {"lutimes", M_FS_LUTIMES, FAM_HOST, ret_undefined, false},
    // The reference's `*Sync` spellings of the three descriptor and link-metadata
    // calls above. They are the same dispatch, so they cannot disagree.
    {"fchmodSync", M_FS_FCHMOD, FAM_HOST, ret_undefined, false},
    {"futimesSync", M_FS_FUTIMES, FAM_HOST, ret_undefined, false},
    {"lutimesSync", M_FS_LUTIMES, FAM_HOST, ret_undefined, false},
    {"truncate", M_FS_TRUNCATE, FAM_HOST, ret_undefined, false},
    {"truncateSync", M_FS_TRUNCATE, FAM_HOST, ret_undefined, false},
    {"open", M_FS_OPEN, FAM_HOST, ret_number, false},
    {"openSync", M_FS_OPEN, FAM_HOST, ret_number, false},
    {"close", M_FS_CLOSE, FAM_HOST, ret_undefined, false},
    {"closeSync", M_FS_CLOSE, FAM_HOST, ret_undefined, false},
    {"read", M_FS_READ, FAM_HOST, ret_string, false},
    {"readSync", M_FS_READ, FAM_HOST, ret_string, false},
    {"readBytes", M_FS_READ_BYTES, FAM_HOST, ret_number_array, false},
    {"write", M_FS_WRITE, FAM_HOST, ret_number, false},
    {"writeSync", M_FS_WRITE, FAM_HOST, ret_number, false},
    {"fstat", M_FS_FSTAT, FAM_HOST, ret_object, false},
    {"fstatSync", M_FS_FSTAT, FAM_HOST, ret_object, false},
    {"fsync", M_FS_FSYNC, FAM_HOST, ret_undefined, false},
    {"fsyncSync", M_FS_FSYNC, FAM_HOST, ret_undefined, false},
    {"fdatasync", M_FS_FDATASYNC, FAM_HOST, ret_undefined, false},
    {"fdatasyncSync", M_FS_FDATASYNC, FAM_HOST, ret_undefined, false},
    {"ftruncate", M_FS_FTRUNCATE, FAM_HOST, ret_undefined, false},
    {"ftruncateSync", M_FS_FTRUNCATE, FAM_HOST, ret_undefined, false},
    {"fchmod", M_FS_FCHMOD, FAM_HOST, ret_undefined, false},
    {"fchown", M_FS_FCHOWN, FAM_HOST, ret_undefined, false},
    {"futimes", M_FS_FUTIMES, FAM_HOST, ret_undefined, false},
    {"lseek", M_FS_LSEEK, FAM_HOST, ret_number, false},
    {"lseekSync", M_FS_LSEEK, FAM_HOST, ret_number, false},
    {"statfs", M_FS_STATFS, FAM_HOST, ret_object, false},
    {"statfsSync", M_FS_STATFS, FAM_HOST, ret_object, false},
    {"readv", M_FS_READV, FAM_HOST, ret_number, false},
    {"readvSync", M_FS_READV, FAM_HOST, ret_number, false},
    {"writev", M_FS_WRITEV, FAM_HOST, ret_number, false},
    {"writevSync", M_FS_WRITEV, FAM_HOST, ret_number, false},
    {"glob", M_FS_GLOB, FAM_HOST, ret_string_array, false},
    {"globSync", M_FS_GLOB, FAM_HOST, ret_string_array, false},
    {"constants", M_FS_CONSTANTS, FAM_HOST, ret_object, false},
    {"watch", M_FS_WATCH, FAM_HOST, ret_number, false},
    {"watchRead", M_FS_WATCH_READ, FAM_HOST, ret_unknown_array, false},
    {"watchClose", M_FS_WATCH_CLOSE, FAM_HOST, ret_undefined, false},
    {"watchFile", M_FS_WATCH_FILE, FAM_HOST, ret_undefined, false},
    {"unwatchFile", M_FS_UNWATCH_FILE, FAM_HOST, ret_undefined, false},
    {"cwd", M_FS_CWD, FAM_HOST, ret_string, false},
    {"getcwd", M_FS_CWD, FAM_HOST, ret_string, false},
    {"chdir", M_FS_CHDIR, FAM_HOST, ret_undefined, false},
    {"umask", M_FS_UMASK, FAM_HOST, ret_number, false},
    {"sync", M_FS_SYNC, FAM_HOST, ret_undefined, false},
    {"syncfs", M_FS_SYNCFS, FAM_HOST, ret_undefined, false},
    {"fallocate", M_FS_FALLOCATE, FAM_HOST, ret_undefined, false},
    {"mkfifo", M_FS_MKFIFO, FAM_HOST, ret_undefined, false},
    {"getxattr", M_FS_GETXATTR, FAM_HOST, ret_string, false},
    {"setxattr", M_FS_SETXATTR, FAM_HOST, ret_undefined, false},
    {"listxattr", M_FS_LISTXATTR, FAM_HOST, ret_string_array, false},
    {"removexattr", M_FS_REMOVEXATTR, FAM_HOST, ret_undefined, false},
    {"fgetxattr", M_FS_FGETXATTR, FAM_HOST, ret_string, false},
    {"fsetxattr", M_FS_FSETXATTR, FAM_HOST, ret_undefined, false},
    {"flistxattr", M_FS_FLISTXATTR, FAM_HOST, ret_string_array, false},
    {"fremovexattr", M_FS_FREMOVEXATTR, FAM_HOST, ret_undefined, false},
    {"opendir", M_FS_OPENDIR, FAM_HOST, ret_number, false},
    {"readFileAsync", M_FS_READ_FILE_ASYNC, FAM_HOST, ret_promise_string, false},
    {"readFileBytesAsync", M_FS_READ_FILE_BYTES_ASYNC, FAM_HOST, ret_promise_number_array, false},
    {"writeFileAsync", M_FS_WRITE_FILE_ASYNC, FAM_HOST, ret_promise_undefined, false},
    {"appendFileAsync", M_FS_APPEND_FILE_ASYNC, FAM_HOST, ret_promise_undefined, false},
    {"statAsync", M_FS_STAT_ASYNC, FAM_HOST, ret_promise_object, false},
    {"lstatAsync", M_FS_LSTAT_ASYNC, FAM_HOST, ret_promise_object, false},
    {"readdirAsync", M_FS_READDIR_ASYNC, FAM_HOST, ret_promise_array, false},
    {"mkdirAsync", M_FS_MKDIR_ASYNC, FAM_HOST, ret_promise_undefined, false},
    {"mkdtempAsync", M_FS_MKDTEMP_ASYNC, FAM_HOST, ret_promise_string, false},
    {"unlinkAsync", M_FS_UNLINK_ASYNC, FAM_HOST, ret_promise_undefined, false},
    {"renameAsync", M_FS_RENAME_ASYNC, FAM_HOST, ret_promise_undefined, false},
    {"realpathAsync", M_FS_REALPATH_ASYNC, FAM_HOST, ret_promise_string, false},
    {"readlinkAsync", M_FS_READLINK_ASYNC, FAM_HOST, ret_promise_string, false},
    {"chmodAsync", M_FS_CHMOD_ASYNC, FAM_HOST, ret_promise_undefined, false},
    {"truncateAsync", M_FS_TRUNCATE_ASYNC, FAM_HOST, ret_promise_undefined, false},
    {"openAsync", M_FS_OPEN_ASYNC, FAM_HOST, ret_promise_number, false},
    {"closeAsync", M_FS_CLOSE_ASYNC, FAM_HOST, ret_promise_undefined, false},
    {"readAsync", M_FS_READ_ASYNC, FAM_HOST, ret_promise_string, false},
    {"readBytesAsync", M_FS_READ_BYTES_ASYNC, FAM_HOST, ret_promise_number_array, false},
    {"writeAsync", M_FS_WRITE_ASYNC, FAM_HOST, ret_promise_number, false},
    {"fstatAsync", M_FS_FSTAT_ASYNC, FAM_HOST, ret_promise_object, false},
    {"fsyncAsync", M_FS_FSYNC_ASYNC, FAM_HOST, ret_promise_undefined, false},
    {"ftruncateAsync", M_FS_FTRUNCATE_ASYNC, FAM_HOST, ret_promise_undefined, false},
    {"statfsAsync", M_FS_STATFS_ASYNC, FAM_HOST, ret_promise_object, false},
    {"rmAsync", M_FS_RM_ASYNC, FAM_HOST, ret_promise_undefined, false},
    {"accessAsync", M_FS_ACCESS_ASYNC, FAM_HOST, ret_promise_boolean, false},
    {"copyFileAsync", M_FS_COPY_FILE_ASYNC, FAM_HOST, ret_promise_undefined, false},
    {"scanFilesAsync", M_FS_SCAN_FILES_ASYNC, FAM_HOST, ret_promise_object, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// The process and system surface: C/POSIX process calls plus the Node
// `process`, `os` and `child_process` shapes.
static const MethodInfo OS_METHODS[] = {
    {"getpid", M_OS_GETPID, FAM_HOST, ret_number, false},
    {"getppid", M_OS_GETPPID, FAM_HOST, ret_number, false},
    {"getpgrp", M_OS_GETPGRP, FAM_HOST, ret_number, false},
    {"getpgid", M_OS_GETPGID, FAM_HOST, ret_number, false},
    {"setpgid", M_OS_SETPGID, FAM_HOST, ret_undefined, false},
    {"getsid", M_OS_GETSID, FAM_HOST, ret_number, false},
    {"setsid", M_OS_SETSID, FAM_HOST, ret_number, false},
    {"getuid", M_OS_GETUID, FAM_HOST, ret_number, false},
    {"geteuid", M_OS_GETEUID, FAM_HOST, ret_number, false},
    {"getgid", M_OS_GETGID, FAM_HOST, ret_number, false},
    {"getegid", M_OS_GETEGID, FAM_HOST, ret_number, false},
    {"getgroups", M_OS_GETGROUPS, FAM_HOST, ret_number_array, false},
    {"setuid", M_OS_SETUID, FAM_HOST, ret_undefined, false},
    {"seteuid", M_OS_SETEUID, FAM_HOST, ret_undefined, false},
    {"setgid", M_OS_SETGID, FAM_HOST, ret_undefined, false},
    {"setegid", M_OS_SETEGID, FAM_HOST, ret_undefined, false},
    {"setgroups", M_OS_SETGROUPS, FAM_HOST, ret_undefined, false},
    {"getlogin", M_OS_GETLOGIN, FAM_HOST, ret_string_or_undefined, false},
    {"uname", M_OS_UNAME, FAM_HOST, ret_object, false},
    {"hostname", M_OS_HOSTNAME, FAM_HOST, ret_string, false},
    {"sethostname", M_OS_SETHOSTNAME, FAM_HOST, ret_undefined, false},
    {"cwd", M_OS_CWD, FAM_HOST, ret_string, false},
    {"getcwd", M_OS_CWD, FAM_HOST, ret_string, false},
    {"chdir", M_OS_CHDIR, FAM_HOST, ret_undefined, false},
    {"umask", M_OS_UMASK, FAM_HOST, ret_number, false},
    {"nice", M_OS_NICE, FAM_HOST, ret_number, false},
    {"getpriority", M_OS_GETPRIORITY, FAM_HOST, ret_number, false},
    {"getPriority", M_OS_GETPRIORITY, FAM_HOST, ret_number, false},
    {"setpriority", M_OS_SETPRIORITY, FAM_HOST, ret_undefined, false},
    {"setPriority", M_OS_SETPRIORITY, FAM_HOST, ret_undefined, false},
    {"uptime", M_OS_UPTIME, FAM_HOST, ret_number, false},
    {"loadavg", M_OS_LOADAVG, FAM_HOST, ret_number_array, false},
    {"totalmem", M_OS_TOTALMEM, FAM_HOST, ret_number, false},
    {"freemem", M_OS_FREEMEM, FAM_HOST, ret_number, false},
    {"cpus", M_OS_CPUS, FAM_HOST, ret_unknown_array, false},
    {"availableParallelism", M_OS_AVAILABLE_PARALLELISM, FAM_HOST, ret_number, false},
    {"cpuUsage", M_OS_CPU_USAGE, FAM_HOST, ret_object, false},
    {"memoryUsage", M_OS_MEMORY_USAGE, FAM_HOST, ret_object, false},
    {"resourceUsage", M_OS_RESOURCE_USAGE, FAM_HOST, ret_object, false},
    {"times", M_OS_TIMES, FAM_HOST, ret_object, false},
    {"userInfo", M_OS_USER_INFO, FAM_HOST, ret_object, false},
    {"networkInterfaces", M_OS_NETWORK_INTERFACES, FAM_HOST, ret_object, false},
    {"hrtime", M_OS_HRTIME, FAM_HOST, ret_number_array, false},
    {"hrtimeBigint", M_OS_HRTIME_BIGINT, FAM_HOST, ret_string, false},
    {"endianness", M_OS_ENDIANNESS, FAM_HOST, ret_string, false},
    {"type", M_OS_TYPE, FAM_HOST, ret_string, false},
    {"machine", M_OS_MACHINE, FAM_HOST, ret_string, false},
    {"kernelRelease", M_OS_KERNEL_RELEASE, FAM_HOST, ret_string, false},
    {"kernelVersion", M_OS_KERNEL_VERSION, FAM_HOST, ret_string, false},
    {"sysconf", M_OS_SYSCONF, FAM_HOST, ret_number, false},
    {"getrlimit", M_OS_GETRLIMIT, FAM_HOST, ret_object, false},
    {"setrlimit", M_OS_SETRLIMIT, FAM_HOST, ret_undefined, false},
    {"getrusage", M_OS_GETRUSAGE, FAM_HOST, ret_object, false},
    {"exit", M_OS_EXIT, FAM_HOST, ret_undefined, false},
    {"abort", M_OS_ABORT, FAM_HOST, ret_undefined, false},
    {"kill", M_OS_KILL, FAM_HOST, ret_undefined, false},
    {"raise", M_OS_RAISE, FAM_HOST, ret_undefined, false},
    {"signal", M_OS_SIGNAL, FAM_HOST, ret_number, false},
    {"onSignal", M_OS_ON_SIGNAL, FAM_HOST, ret_undefined, false},
    {"offSignal", M_OS_OFF_SIGNAL, FAM_HOST, ret_undefined, false},
    {"pendingSignals", M_OS_PENDING_SIGNALS, FAM_HOST, ret_number_array, false},
    {"sigprocmask", M_OS_SIGPROCMASK, FAM_HOST, ret_number_array, false},
    {"alarm", M_OS_ALARM, FAM_HOST, ret_number, false},
    {"pause", M_OS_PAUSE, FAM_HOST, ret_undefined, false},
    {"setExitCode", M_OS_SET_EXIT_CODE, FAM_HOST, ret_undefined, false},
    {"getenv", M_OS_GETENV, FAM_HOST, ret_string_or_undefined, false},
    {"setenv", M_OS_SETENV, FAM_HOST, ret_boolean, false},
    {"unsetenv", M_OS_UNSETENV, FAM_HOST, ret_undefined, false},
    {"clearenv", M_OS_CLEARENV, FAM_HOST, ret_undefined, false},
    {"environ", M_OS_ENVIRON, FAM_HOST, ret_object, false},
    {"system", M_OS_SYSTEM, FAM_HOST, ret_number, false},
    {"popen", M_OS_POPEN, FAM_HOST, ret_number, false},
    {"pclose", M_OS_PCLOSE, FAM_HOST, ret_number, false},
    {"execSync", M_OS_EXEC_SYNC, FAM_HOST, ret_string, false},
    {"execFileSync", M_OS_EXEC_FILE_SYNC, FAM_HOST, ret_string, false},
    {"spawnSync", M_OS_SPAWN_SYNC, FAM_HOST, ret_object, false},
    {"exec", M_OS_EXEC, FAM_HOST, ret_promise_unknown, false},
    {"execFile", M_OS_EXEC_FILE, FAM_HOST, ret_promise_unknown, false},
    {"spawn", M_OS_SPAWN, FAM_HOST, ret_promise_unknown, false},
    {"spawnAttached", M_OS_SPAWN_ATTACHED, FAM_HOST, ret_number, false},
    {"fork", M_OS_FORK, FAM_HOST, ret_number, false},
    {"execv", M_OS_EXECV, FAM_HOST, ret_undefined, false},
    {"execve", M_OS_EXECVE, FAM_HOST, ret_undefined, false},
    {"execvp", M_OS_EXECVP, FAM_HOST, ret_undefined, false},
    {"execvpe", M_OS_EXECVPE, FAM_HOST, ret_undefined, false},
    {"execl", M_OS_EXECL, FAM_HOST, ret_undefined, false},
    {"execlp", M_OS_EXECLP, FAM_HOST, ret_undefined, false},
    {"wait", M_OS_WAIT, FAM_HOST, ret_object, false},
    {"waitpid", M_OS_WAITPID, FAM_HOST, ret_object, false},
    {"pipe", M_OS_PIPE, FAM_HOST, ret_number_array, false},
    {"dup", M_OS_DUP, FAM_HOST, ret_number, false},
    {"dup2", M_OS_DUP2, FAM_HOST, ret_number, false},
    {"close", M_OS_CLOSE, FAM_HOST, ret_undefined, false},
    {"decodeStatus", M_OS_DECODE_STATUS, FAM_HOST, ret_object, false},
    {"setTitle", M_OS_SET_TITLE, FAM_HOST, ret_undefined, false},
    {"emitWarning", M_OS_EMIT_WARNING, FAM_HOST, ret_undefined, false},
    {"nextTick", M_OS_NEXT_TICK, FAM_HOST, ret_undefined, true},
    {"onExit", M_OS_ON_EXIT, FAM_HOST, ret_undefined, true},
    {"isatty", M_OS_ISATTY, FAM_HOST, ret_boolean, false},
    {"ttyname", M_OS_TTYNAME, FAM_HOST, ret_string_or_undefined, false},
    {"getpwnam", M_OS_GETPWNAM, FAM_HOST, ret_object, false},
    {"getpwuid", M_OS_GETPWUID, FAM_HOST, ret_object, false},
    {"getgrnam", M_OS_GETGRNAM, FAM_HOST, ret_object, false},
    {"getgrgid", M_OS_GETGRGID, FAM_HOST, ret_object, false},
    {"constrainedMemory", M_OS_CONSTRAINED_MEMORY, FAM_HOST, ret_number, false},
    {"availableMemory", M_OS_AVAILABLE_MEMORY, FAM_HOST, ret_number, false},
    {"loadEnvFile", M_OS_LOAD_ENV_FILE, FAM_HOST, ret_undefined, false},
    {"homedir", M_OS_HOMEDIR, FAM_HOST, ret_string, false},
    {"tmpdir", M_OS_TMPDIR, FAM_HOST, ret_string, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// The program's own view of itself. Everything here is the same reading as its
// `os` twin; stdout and stderr are the two objects that carry `write`.
static const PropInfo PROCESS_PROPS[] = {
    {"pid", prop_number},
    {"ppid", prop_number},
    {"argv", prop_string_array},
    {"argv0", prop_string},
    {"execPath", prop_string},
    {"execArgv", prop_string_array},
    {"platform", prop_string},
    {"arch", prop_string},
    {"env", prop_object},
    {"release", prop_string},
    {"version", prop_string},
    {"versions", prop_object},
    {"title", prop_string},
    {"exitCode", prop_number},
    {"signals", prop_object},
    {"stdout", prop_object},
    {"stderr", prop_object},
    {"devNull", prop_string},
    {"EOL", prop_string},
    {NULL, NULL},
};

static const PropInfo OS_PROPS[] = {
    {"pid", prop_number},
    {"ppid", prop_number},
    {"argv0", prop_string},
    {"exitCode", prop_number},
    {"stdin", prop_object},
    {"stdout", prop_object},
    {"stderr", prop_object},
    {"platform", prop_string},
    {"arch", prop_string},
    {"argv", prop_string_array},
    {"execPath", prop_string},
    {"execArgv", prop_string_array},
    {"env", prop_object},
    {"version", prop_string},
    {"versions", prop_object},
    {"release", prop_string},
    {"title", prop_string},
    {"devNull", prop_string},
    {"EOL", prop_string},
    {"constants", prop_object},
    {"WNOHANG", prop_number},
    {"WUNTRACED", prop_number},
    {"WCONTINUED", prop_number},
    {"SIGINT", prop_number},
    {"SIGTERM", prop_number},
    {"SIGKILL", prop_number},
    {"SIGSEGV", prop_number},
    {"SIGBUS", prop_number},
    {"SIGCHLD", prop_number},
    {"SIGPIPE", prop_number},
    {"SIGHUP", prop_number},
    {"SIGQUIT", prop_number},
    {"SIGALRM", prop_number},
    {"SIGUSR1", prop_number},
    {"SIGUSR2", prop_number},
    {"PRIO_PROCESS", prop_number},
    {"PRIO_PGRP", prop_number},
    {"PRIO_USER", prop_number},
    {"RUSAGE_SELF", prop_number},
    {"RUSAGE_CHILDREN", prop_number},
    {NULL, NULL},
};

// The terminal as a grid: a frame of cells, presented as the cells that changed,
// and key events parsed into a named record. Positions are cells the caller
// names; nothing here lays anything out.
static const MethodInfo TUI_METHODS[] = {
    {"start", M_TUI_START, FAM_HOST, ret_boolean, false},
    {"stop", M_TUI_STOP, FAM_HOST, ret_undefined, false},
    {"attached", M_TUI_ATTACHED, FAM_HOST, ret_boolean, false},
    {"size", M_TUI_SIZE, FAM_HOST, ret_number_array, false},
    {"resize", M_TUI_RESIZE, FAM_HOST, ret_undefined, false},
    {"clear", M_TUI_CLEAR, FAM_HOST, ret_undefined, false},
    {"text", M_TUI_TEXT, FAM_HOST, ret_undefined, false},
    {"box", M_TUI_BOX, FAM_HOST, ret_undefined, false},
    {"cursor", M_TUI_CURSOR, FAM_HOST, ret_undefined, false},
    {"present", M_TUI_PRESENT, FAM_HOST, ret_string, false},
    {"feed", M_TUI_FEED, FAM_HOST, ret_undefined, false},
    {"key", M_TUI_KEY, FAM_HOST, ret_object, false},
    {"mouse", M_TUI_MOUSE, FAM_HOST, ret_boolean, false},
    {"restore", M_TUI_RESTORE, FAM_HOST, ret_string, false},
    {"input", M_TUI_INPUT, FAM_HOST, ret_object, false},
    {"inputKey", M_TUI_INPUT_KEY, FAM_HOST, ret_boolean, false},
    {"inputDraw", M_TUI_INPUT_DRAW, FAM_HOST, ret_undefined, false},
    {"inputSet", M_TUI_INPUT_SET, FAM_HOST, ret_undefined, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// image: the codecs, the resampler and pixel access. An image is a handle.
static const MethodInfo IMAGE_METHODS[] = {
    {"decode", M_IMAGE_DECODE, FAM_HOST, ret_number, false},
    {"decodeFile", M_IMAGE_DECODE_FILE, FAM_HOST, ret_number, false},
    {"format", M_IMAGE_FORMAT, FAM_HOST, ret_string, false},
    {"info", M_IMAGE_INFO, FAM_HOST, ret_object, false},
    {"size", M_IMAGE_SIZE, FAM_HOST, ret_number_array, false},
    {"width", M_IMAGE_WIDTH, FAM_HOST, ret_number, false},
    {"height", M_IMAGE_HEIGHT, FAM_HOST, ret_number, false},
    {"create", M_IMAGE_CREATE, FAM_HOST, ret_number, false},
    {"fromRGBA", M_IMAGE_FROM_RGBA, FAM_HOST, ret_number, false},
    {"toRGBA", M_IMAGE_TO_RGBA, FAM_HOST, ret_string, false},
    {"getPixel", M_IMAGE_GET_PIXEL, FAM_HOST, ret_number_array, false},
    {"setPixel", M_IMAGE_SET_PIXEL, FAM_HOST, ret_undefined, false},
    {"fill", M_IMAGE_FILL, FAM_HOST, ret_undefined, false},
    {"resize", M_IMAGE_RESIZE, FAM_HOST, ret_number, false},
    {"crop", M_IMAGE_CROP, FAM_HOST, ret_number, false},
    {"encode", M_IMAGE_ENCODE, FAM_HOST, ret_string, false},
    {"save", M_IMAGE_SAVE, FAM_HOST, ret_number, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// canvas: the 2D drawing surface and text, behind its own handle.
static const MethodInfo CANVAS_METHODS[] = {
    {"new", M_CANVAS_NEW, FAM_HOST, ret_number, false},
    {"width", M_CANVAS_WIDTH, FAM_HOST, ret_number, false},
    {"height", M_CANVAS_HEIGHT, FAM_HOST, ret_number, false},
    {"toImage", M_CANVAS_TO_IMAGE, FAM_HOST, ret_number, false},
    {"encode", M_CANVAS_ENCODE, FAM_HOST, ret_string, false},
    {"getPixel", M_CANVAS_GET_PIXEL, FAM_HOST, ret_number_array, false},
    {"setPixel", M_CANVAS_SET_PIXEL, FAM_HOST, ret_undefined, false},
    {"save", M_CANVAS_SAVE, FAM_HOST, ret_undefined, false},
    {"restore", M_CANVAS_RESTORE, FAM_HOST, ret_undefined, false},
    {"translate", M_CANVAS_TRANSLATE, FAM_HOST, ret_undefined, false},
    {"scale", M_CANVAS_SCALE, FAM_HOST, ret_undefined, false},
    {"rotate", M_CANVAS_ROTATE, FAM_HOST, ret_undefined, false},
    {"transform", M_CANVAS_TRANSFORM, FAM_HOST, ret_undefined, false},
    {"setTransform", M_CANVAS_SET_TRANSFORM, FAM_HOST, ret_undefined, false},
    {"setFill", M_CANVAS_SET_FILL, FAM_HOST, ret_undefined, false},
    {"setStroke", M_CANVAS_SET_STROKE, FAM_HOST, ret_undefined, false},
    {"linearGradient", M_CANVAS_LINEAR_GRADIENT, FAM_HOST, ret_undefined, false},
    {"radialGradient", M_CANVAS_RADIAL_GRADIENT, FAM_HOST, ret_undefined, false},
    {"setLineWidth", M_CANVAS_SET_LINE_WIDTH, FAM_HOST, ret_undefined, false},
    {"setLineJoin", M_CANVAS_SET_LINE_JOIN, FAM_HOST, ret_undefined, false},
    {"setLineCap", M_CANVAS_SET_LINE_CAP, FAM_HOST, ret_undefined, false},
    {"setMiterLimit", M_CANVAS_SET_MITER_LIMIT, FAM_HOST, ret_undefined, false},
    {"setGlobalAlpha", M_CANVAS_SET_GLOBAL_ALPHA, FAM_HOST, ret_undefined, false},
    {"beginPath", M_CANVAS_BEGIN_PATH, FAM_HOST, ret_undefined, false},
    {"moveTo", M_CANVAS_MOVE_TO, FAM_HOST, ret_undefined, false},
    {"lineTo", M_CANVAS_LINE_TO, FAM_HOST, ret_undefined, false},
    {"quadTo", M_CANVAS_QUAD_TO, FAM_HOST, ret_undefined, false},
    {"cubicTo", M_CANVAS_CUBIC_TO, FAM_HOST, ret_undefined, false},
    {"arc", M_CANVAS_ARC, FAM_HOST, ret_undefined, false},
    {"ellipse", M_CANVAS_ELLIPSE, FAM_HOST, ret_undefined, false},
    {"closePath", M_CANVAS_CLOSE_PATH, FAM_HOST, ret_undefined, false},
    {"rect", M_CANVAS_RECT, FAM_HOST, ret_undefined, false},
    {"roundRect", M_CANVAS_ROUND_RECT, FAM_HOST, ret_undefined, false},
    {"fill", M_CANVAS_FILL, FAM_HOST, ret_undefined, false},
    {"stroke", M_CANVAS_STROKE, FAM_HOST, ret_undefined, false},
    {"clip", M_CANVAS_CLIP, FAM_HOST, ret_undefined, false},
    {"fillRect", M_CANVAS_FILL_RECT, FAM_HOST, ret_undefined, false},
    {"strokeRect", M_CANVAS_STROKE_RECT, FAM_HOST, ret_undefined, false},
    {"clearRect", M_CANVAS_CLEAR_RECT, FAM_HOST, ret_undefined, false},
    {"drawImage", M_CANVAS_DRAW_IMAGE, FAM_HOST, ret_undefined, false},
    {"loadFont", M_CANVAS_LOAD_FONT, FAM_HOST, ret_number, false},
    {"fontInfo", M_CANVAS_FONT_INFO, FAM_HOST, ret_object, false},
    {"fonts", M_CANVAS_FONTS, FAM_HOST, ret_string_array, false},
    {"setFont", M_CANVAS_SET_FONT, FAM_HOST, ret_undefined, false},
    {"setTextAlign", M_CANVAS_SET_TEXT_ALIGN, FAM_HOST, ret_undefined, false},
    {"setTextBaseline", M_CANVAS_SET_TEXT_BASELINE, FAM_HOST, ret_undefined, false},
    {"measureText", M_CANVAS_MEASURE_TEXT, FAM_HOST, ret_object, false},
    {"fillText", M_CANVAS_FILL_TEXT, FAM_HOST, ret_undefined, false},
    {"strokeText", M_CANVAS_STROKE_TEXT, FAM_HOST, ret_undefined, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static const HostInfo HOSTS[] = {
    {"Math", HOST_MATH, MATH_METHODS, MATH_PROPS, false},
    {"JSON", HOST_JSON, JSON_METHODS, NULL, false},
    {"Promise", HOST_PROMISE, PROMISE_METHODS, NULL, false},
    {"tui", HOST_TUI, TUI_METHODS, NULL, false},
    {"image", HOST_IMAGE, IMAGE_METHODS, NULL, false},
    {"canvas", HOST_CANVAS, CANVAS_METHODS, NULL, false},
    {"terminal", HOST_TERMINAL, NULL, TERMINAL_PROPS, false},
    {"base64", HOST_BASE64, BASE64_METHODS, NULL, false},
    {"gzip", HOST_GZIP, GZIP_METHODS, NULL, false},
    {"stream", HOST_STREAM, STREAM_METHODS, NULL, false},
    {"zlib", HOST_ZLIB, ZLIB_METHODS, NULL, false},
    {"tar", HOST_TAR, TAR_METHODS, NULL, false},
    {"zip", HOST_ZIP, ZIP_METHODS, NULL, false},
    {"lz4", HOST_LZ4, LZ4_METHODS, NULL, false},
    {"snappy", HOST_SNAPPY, SNAPPY_METHODS, NULL, false},
    {"zstd", HOST_ZSTD, ZSTD_METHODS, NULL, false},
    {"xz", HOST_XZ, XZ_METHODS, NULL, false},
    {"crush", HOST_CRUSH, CRUSH_METHODS, NULL, false},
    {"csv", HOST_CSV, CSV_METHODS, NULL, false},
    {"toml", HOST_TOML, TOML_METHODS, NULL, false},
    {"cbor", HOST_CBOR, CBOR_METHODS, NULL, false},
    {"msgpack", HOST_MSGPACK, MSGPACK_METHODS, NULL, false},
    {"yaml", HOST_YAML, YAML_METHODS, NULL, false},
    {"proto", HOST_PROTO, PROTO_METHODS, NULL, false},
    {"md", HOST_MD, MD_METHODS, NULL, false},
    {"TOON", HOST_TOON, TOON_METHODS, NULL, false},
    {"crypto", HOST_CRYPTO, CRYPTO_METHODS, NULL, false},
    {"memory", HOST_MEMORY, MEMORY_METHODS, NULL, false},
    {"log", HOST_LOG, LOG_METHODS, NULL, false},
    {"unicode", HOST_UNICODE, UNICODE_METHODS, NULL, false},
    {"sqlite", HOST_SQLITE, SQLITE_METHODS, NULL, true},
    {"net", HOST_NET, NET_METHODS, NULL, false},
    {"http", HOST_HTTP, HTTP_METHODS, NULL, false},
    {"ws", HOST_WS, WS_METHODS, NULL, false},
    {"h2", HOST_H2, H2_METHODS, NULL, false},
    {"fs", HOST_FS, FS_METHODS, FS_PROPS, false},
    {"path", HOST_PATH, PATH_METHODS, NULL, false},
    {"dyn", HOST_DYN, DYN_METHODS, NULL, false},
    {"url", HOST_URL, URL_METHODS, NULL, false},
    {"os", HOST_OS, OS_METHODS, OS_PROPS, false},
    {"process", HOST_PROCESS, PROCESS_METHODS, PROCESS_PROPS, false},
    {"dns", HOST_DNS, DNS_METHODS, NULL, false},
    {"Object", HOST_OBJECT, OBJECT_METHODS, NULL, false},
    {"Array", HOST_ARRAY, ARRAY_STATIC_METHODS, NULL, false},
    {"env", HOST_ENV, ENV_METHODS, NULL, true},
    {"argv", -1, NULL, NULL, false},
    {"Map", -1, NULL, NULL, true},
    {"Set", -1, NULL, NULL, true},
    {"URLSearchParams", -1, NULL, NULL, true},
    {NULL, 0, NULL, NULL, false},
};

static const MethodInfo *const ALL_TABLES[] = {
    STR_METHODS, ARR_METHODS, NUM_METHODS, BOOL_METHODS, CORO_METHODS,
    PROMISE_INSTANCE_METHODS, MATH_METHODS, JSON_METHODS,
    PROMISE_METHODS, BASE64_METHODS, GZIP_METHODS, ZLIB_METHODS, STREAM_METHODS,
    TAR_METHODS,
    ZIP_METHODS,
    LZ4_METHODS,
    SNAPPY_METHODS,
    ZSTD_METHODS,
    XZ_METHODS,
    CRUSH_METHODS,
    CSV_METHODS,
    TOML_METHODS,
    CBOR_METHODS,
    MSGPACK_METHODS,
    YAML_METHODS,
    PROTO_METHODS,
    MD_METHODS,
    TOON_METHODS,
    CRYPTO_METHODS, MEMORY_METHODS, BUF_METHODS,
    IMAGE_METHODS, CANVAS_METHODS,
    CRYPTO_METHODS, MEMORY_METHODS,    NET_METHODS, HTTP_METHODS, WS_METHODS, H2_METHODS, FS_METHODS, PATH_METHODS,
    URL_METHODS, OS_METHODS, LOG_METHODS, PROCESS_METHODS, STDOUT_METHODS, DYN_METHODS,
    STDERR_METHODS, DNS_METHODS, OBJECT_METHODS, ARRAY_STATIC_METHODS,
    ENV_METHODS, UNICODE_METHODS, SQLITE_METHODS, NULL,
};

static const MethodInfo *find_in(const MethodInfo *table, const char *name) {
    if (!table) return NULL;
    for (const MethodInfo *m = table; m->name; m++) {
        if (strcmp(m->name, name) == 0) return m;
    }
    return NULL;
}

const MethodInfo *method_for_type(Ty *t, const char *name) {
    switch (t->k) {
        case TY_STRING: return find_in(STR_METHODS, name);
        case TY_ARRAY:
        case TY_TUPLE: return find_in(ARR_METHODS, name);
        case TY_NUMBER: return find_in(NUM_METHODS, name);
        case TY_BOOLEAN: return find_in(BOOL_METHODS, name);
        case TY_COROUTINE: return find_in(CORO_METHODS, name);
        case TY_PROMISE: return find_in(PROMISE_INSTANCE_METHODS, name);
        case TY_BUFFER: return find_in(BUF_METHODS, name);
        default: return NULL;
    }
}

// ---- arity ---------------------------------------------------------------
//
// `push()` and `unshift()` append the values they are given, so a call with
// no arguments is a mistake rather than a no-op: it reads as "append this"
// with nothing to append. Their runtime bodies accept the empty list, which
// is why the count is checked here.

static const MethodArity METHOD_ARITIES[] = {
    // ---- the arithmetic half of `Math` ----------------------------------
    //
    // Every one of these converts its arguments with `tandem_to_number`, which
    // refuses a string at run time. A call that cannot work is refused here
    // instead, so the mistake is a compile error rather than a panic on the
    // line that happens to run first.
    {M_MATH_FLOOR, 1, 1, "n"},
    {M_MATH_CEIL, 1, 1, "n"},
    {M_MATH_ROUND, 1, 1, "n"},
    {M_MATH_TRUNC, 1, 1, "n"},
    {M_MATH_ABS, 1, 1, "n"},
    {M_MATH_SQRT, 1, 1, "n"},
    {M_MATH_SIGN, 1, 1, "n"},
    {M_MATH_LOG, 1, 1, "n"},
    {M_MATH_LOG2, 1, 1, "n"},
    {M_MATH_LOG10, 1, 1, "n"},
    {M_MATH_LOG1P, 1, 1, "n"},
    {M_MATH_EXP, 1, 1, "n"},
    {M_MATH_EXPM1, 1, 1, "n"},
    {M_MATH_SIN, 1, 1, "n"},
    {M_MATH_COS, 1, 1, "n"},
    {M_MATH_TAN, 1, 1, "n"},
    {M_MATH_ASIN, 1, 1, "n"},
    {M_MATH_ACOS, 1, 1, "n"},
    {M_MATH_ATAN, 1, 1, "n"},
    {M_MATH_SINH, 1, 1, "n"},
    {M_MATH_COSH, 1, 1, "n"},
    {M_MATH_TANH, 1, 1, "n"},
    {M_MATH_ASINH, 1, 1, "n"},
    {M_MATH_ACOSH, 1, 1, "n"},
    {M_MATH_ATANH, 1, 1, "n"},
    {M_MATH_CBRT, 1, 1, "n"},
    {M_MATH_FROUND, 1, 1, "n"},
    {M_MATH_CLZ32, 1, 1, "n"},
    {M_MATH_POW, 2, 2, "nn"},
    {M_MATH_ATAN2, 2, 2, "nn"},
    {M_MATH_IMUL, 2, 2, "nn"},
    {M_MATH_RANDOM, 0, 0, NULL},
    // These three take any number of arguments in the reference, and a call
    // wider than the six slots of the host dispatch reaches the runtime through
    // its argv form. The sixteen positions below are the ones the checker can
    // type here; every argument past them is still refused by the runtime, which
    // is where all of them were refused before this table existed.
    // ---- the calls that panicked instead of refusing ----
    //
    // Each of these reads a number out of a slot with `tandem_to_number` and
    // always panicked when it found something else, so the mistake could only
    // be found by running the program. They are stated here instead, and a
    // caller who meant a converted value is told so with `Number(x)`. A '?'
    // position is one no letter describes -- a buffer, or a string that is
    // already converted below the dispatch -- and the check passes it.
    {M_MEM_WRITE, 3, INT_MAX, "?nn"},
    {M_MEM_WRITE_STRING, 3, INT_MAX, "?ns"},
    {M_MEM_READ_STRING, 3, INT_MAX, "?nn"},
    {M_CRYPTO_PBKDF2, 5, INT_MAX, "sssnn"},
    // The reference puts the digest last and the derived-key length before it,
    // so a call written in its order is refused here rather than reading the
    // digest as a length in the runtime.
    {M_CRYPTO2_PBKDF2_SYNC, 5, 5, "ssnns"},
    {M_CRYPTO2_HKDF_SYNC, 5, 5, "ssssn"},
    {M_CRYPTO2_TIMING_SAFE_EQUAL, 2, 2, "ss"},
    {M_CRYPTO2_SET_FIPS, 1, 1, "b"},
    {M_CRYPTO2_RANDOM_UUID, 0, 0, NULL},
    {M_CRYPTO2_GET_HASHES, 0, 0, NULL},
    {M_CRYPTO2_GET_FIPS, 0, 0, NULL},
    {M_ZLIB2_DEFLATE_SYNC, 1, 2, "sn"},
    {M_ZLIB2_INFLATE_SYNC, 1, 1, "s"},
    {M_ZLIB2_DEFLATE_RAW_SYNC, 1, 2, "sn"},
    {M_ZLIB2_INFLATE_RAW_SYNC, 1, 1, "s"},
    {M_ZLIB2_GZIP_SYNC, 1, 1, "s"},
    {M_ZLIB2_GUNZIP_SYNC, 1, 1, "s"},
    {M_ZLIB2_CRC32, 1, 2, "sn"},
    {M_ZLIB2_CRC32C, 1, 2, "sn"},
    {M_FS_MKSTEMP, 1, 1, "s"},
    {M_DNS_GET_SERVERS, 0, 0, NULL},
    {M_DNS_GET_RESULT_ORDER, 0, 0, NULL},
    {M_DNS_SET_RESULT_ORDER, 1, 1, "s"},
    {M_DNS_LOOKUP_SERVICE, 2, 2, "sn"},
    {M_UNICODE_TRUNCATE, 2, INT_MAX, "sn"},

    {M_MATH_MAX, 0, INT_MAX, "nnnnnnnnnnnnnnnn"},
    {M_MATH_MIN, 0, INT_MAX, "nnnnnnnnnnnnnnnn"},
    {M_MATH_HYPOT, 0, INT_MAX, "nnnnnnnnnnnnnnnn"},

    {M_ARR_PUSH, 1, INT_MAX, NULL},
    {M_ARR_UNSHIFT, 1, INT_MAX, NULL},

    // Typed buffer access: a number offset and, for a store, a value of the
    // slot's type. 'w' is a word; the narrower slots take a number and the
    // run time checks the range.
    {M_BUF_GET_BYTE, 1, 1, "n"},
    {M_BUF_SET_BYTE, 2, 2, "nn"},
    {M_BUF_GET_U16, 1, 1, "n"},
    {M_BUF_SET_U16, 2, 2, "nn"},
    {M_BUF_GET_U32, 1, 1, "n"},
    {M_BUF_SET_U32, 2, 2, "nn"},
    {M_BUF_GET_WORD, 1, 1, "n"},
    {M_BUF_SET_WORD, 2, 2, "nw"},
    {M_BUF_PTR, 0, 0, NULL},
    {M_MEM_VIEW, 2, 2, "qn"},
    {M_BUF_GET_PTR, 1, 1, "n"},
    {M_BUF_SET_PTR, 2, 2, "nq"},

    // ---- the fs read/write paths ----------------------------------------
    //
    // The runtime states each of these itself, with a hard `fs_need` or an
    // `arg_path`, and raises when a call breaks it. A call that cannot work
    // is refused here instead; the arity and the argument kinds below are
    // read off runtime/fs.c, not guessed.
    {M_FS_READ_FILE, 1, INT_MAX, "s"},
    {M_FS_READ_FILE_BYTES, 1, INT_MAX, "s"},
    {M_FS_WRITE_FILE, 2, INT_MAX, "sd"},
    {M_FS_APPEND_FILE, 2, INT_MAX, "sd"},
    {M_FS_EXISTS, 1, INT_MAX, "s"},
    {M_FS_STAT, 1, INT_MAX, "s"},
    {M_FS_LSTAT, 1, INT_MAX, "s"},
    {M_FS_ACCESS, 1, INT_MAX, "s"},
    {M_FS_MKDIR, 1, INT_MAX, "s"},
    {M_FS_READDIR, 1, INT_MAX, "p"},
    {M_FS_UNLINK, 1, INT_MAX, "s"},
    {M_FS_RMDIR, 1, INT_MAX, "s"},
    {M_FS_REALPATH, 1, INT_MAX, "s"},
    {M_FS_READLINK, 1, INT_MAX, "s"},
    {M_FS_RENAME, 2, INT_MAX, "ss"},
    {M_FS_COPY_FILE, 2, INT_MAX, "ss"},
    {M_FS_SYMLINK, 2, INT_MAX, "ss"},
    {M_FS_RM, 1, INT_MAX, "s"},

    // ---- the http request and serve paths -------------------------------
    //
    // http is deliberately looser than fs at the run time, and the table
    // says only what runtime/net.c actually refuses:
    //
    //   * every positional here goes through `str_arg`, which is
    //     `tandem_str_from_value` -- a number, a boolean or an array is
    //     stringified, never rejected. So `http.get(1)` fetches "1" and is
    //     left alone: no `s` letters on the url, method, body or headers.
    //   * a request with a missing url becomes the literal "undefined" and
    //     then fails at the url parser, so the counts below are the arities
    //     whose absence cannot work.
    //   * `resolve_port` panics unless the port is already a number, which
    //     is why `listen` has an `n`.
    //   * the serve descriptor goes through `num_arg(v, -1)` and an accept
    //     on -1 fails, and the handler goes through `tandem_call`, which
    //     panics "is not a function": `n` and `f` for `serve`/`serveOnce`.
    //   * the options object is not checked at all. `http_options` ignores
    //     anything that is not an object map, coerces a known key and
    //     ignores an unknown one, so any letter here would refuse calls the
    //     run time honours.
    {M_HTTP_REQUEST, 2, INT_MAX, NULL},
    {M_HTTP_GET, 1, INT_MAX, NULL},
    {M_HTTP_POST, 1, INT_MAX, NULL},
    {M_HTTP_PUT, 1, INT_MAX, NULL},
    {M_HTTP_PATCH, 1, INT_MAX, NULL},
    {M_HTTP_DELETE, 1, INT_MAX, NULL},
    {M_HTTP_HEAD, 1, INT_MAX, NULL},
    {M_HTTP_LISTEN, 1, INT_MAX, "n"},
    {M_HTTP_SERVE, 2, INT_MAX, "nf"},
    {M_HTTP_SERVE_ONCE, 2, INT_MAX, "nf"},
    {M_HTTP_URL_ENCODE, 1, INT_MAX, NULL},
    {M_HTTP_URL_DECODE, 1, INT_MAX, NULL},
    // The two validity questions take one argument each. A second one is the
    // reference's `options` for a relaxed mode, which is a mode this runtime does
    // not have: refused here rather than read and ignored.
    {M_HTTP3_IS_VALID_HEADER_NAME, 1, 1, "s"},
    // A value may be a number, which the throwing validator accepts too.
    {M_HTTP3_IS_VALID_HEADER_VALUE, 1, 1, NULL},
};

const MethodArity *method_arity(int id) {
    int n = (int)(sizeof METHOD_ARITIES / sizeof METHOD_ARITIES[0]);
    for (int i = 0; i < n; i++)
        if (METHOD_ARITIES[i].id == id) return &METHOD_ARITIES[i];
    return NULL;
}

const MethodInfo *method_by_id(int id) {
    for (int i = 0; ALL_TABLES[i]; i++) {
        for (const MethodInfo *m = ALL_TABLES[i]; m->name; m++) {
            if (m->id == id) return m;
        }
    }
    return NULL;
}

const HostInfo *host_info(const char *name) {
    for (const HostInfo *h = HOSTS; h->name; h++) {
        if (strcmp(h->name, name) == 0) return h;
    }
    return NULL;
}

const HostInfo *host_by_id(int id) {
    for (const HostInfo *h = HOSTS; h->name; h++) {
        if (h->id == id) return h;
    }
    return NULL;
}

const MethodInfo *host_method(const HostInfo *h, const char *name) {
    return h ? find_in(h->methods, name) : NULL;
}

const PropInfo *host_prop(const HostInfo *h, const char *name) {
    if (!h || !h->props) return NULL;
    for (const PropInfo *p = h->props; p->name; p++) {
        if (strcmp(p->name, name) == 0) return p;
    }
    return NULL;
}
