#ifndef SALTS_BINDINGS_NATIVE_H
#define SALTS_BINDINGS_NATIVE_H

#include <bindings/module.h>
#include <cmeta/pp.h>

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* C11 declarations live in a separate binding TU. Native headers/definitions
 * remain ordinary C. Each (type, name) row supplies the type C cannot infer. */
#ifndef __cplusplus

#if CHAR_MIN < 0
#define SALTS_BIND_C_CHAR_DATA (&cmeta_data_int8)
#define SALTS_BIND_C_CHAR_TYPE (&cmeta_type_int8)
#else
#define SALTS_BIND_C_CHAR_DATA (&cmeta_data_uint8)
#define SALTS_BIND_C_CHAR_TYPE (&cmeta_type_uint8)
#endif

#if USHRT_MAX == UINT16_MAX
#define SALTS_BIND_C_SHORT_DATA (&cmeta_data_int16)
#define SALTS_BIND_C_SHORT_TYPE (&cmeta_type_int16)
#define SALTS_BIND_C_USHORT_DATA (&cmeta_data_uint16)
#define SALTS_BIND_C_USHORT_TYPE (&cmeta_type_uint16)
#elif USHRT_MAX == UINT32_MAX
#define SALTS_BIND_C_SHORT_DATA (&cmeta_data_int32)
#define SALTS_BIND_C_SHORT_TYPE (&cmeta_type_int32)
#define SALTS_BIND_C_USHORT_DATA (&cmeta_data_uint32)
#define SALTS_BIND_C_USHORT_TYPE (&cmeta_type_uint32)
#else
#error "Unsupported short width for C11 scalar binding"
#endif

#if UINT_MAX == UINT32_MAX
#define SALTS_BIND_C_UINT_DATA (&cmeta_data_uint32)
#define SALTS_BIND_C_UINT_TYPE (&cmeta_type_uint32)
#elif UINT_MAX == UINT16_MAX
#define SALTS_BIND_C_UINT_DATA (&cmeta_data_uint16)
#define SALTS_BIND_C_UINT_TYPE (&cmeta_type_uint16)
#elif UINT_MAX == UINT64_MAX
#define SALTS_BIND_C_UINT_DATA (&cmeta_data_uint64)
#define SALTS_BIND_C_UINT_TYPE (&cmeta_type_uint64)
#else
#error "Unsupported unsigned int width for C11 scalar binding"
#endif

#if ULONG_MAX == UINT64_MAX
#define SALTS_BIND_C_ULONG_DATA (&cmeta_data_uint64)
#define SALTS_BIND_C_ULONG_TYPE (&cmeta_type_uint64)
#elif ULONG_MAX == UINT32_MAX
#define SALTS_BIND_C_ULONG_DATA (&cmeta_data_uint32)
#define SALTS_BIND_C_ULONG_TYPE (&cmeta_type_uint32)
#else
#error "Unsupported unsigned long width for C11 scalar binding"
#endif

#if ULLONG_MAX == UINT64_MAX
#define SALTS_BIND_C_LLONG_DATA (&cmeta_data_int64)
#define SALTS_BIND_C_LLONG_TYPE (&cmeta_type_int64)
#define SALTS_BIND_C_ULLONG_DATA (&cmeta_data_uint64)
#define SALTS_BIND_C_ULLONG_TYPE (&cmeta_type_uint64)
#else
#error "Unsupported long long width for C11 scalar binding"
#endif

#define SALTS_BIND_C_VALUE_DATA(T) _Generic((T *)0, \
    _Bool *: &cmeta_data_bool, \
    char *: SALTS_BIND_C_CHAR_DATA, \
    signed char *: &cmeta_data_int8, \
    unsigned char *: &cmeta_data_uint8, \
    short *: SALTS_BIND_C_SHORT_DATA, \
    unsigned short *: SALTS_BIND_C_USHORT_DATA, \
    int *: &cmeta_data_int, \
    unsigned int *: SALTS_BIND_C_UINT_DATA, \
    long *: &cmeta_data_long, \
    unsigned long *: SALTS_BIND_C_ULONG_DATA, \
    long long *: SALTS_BIND_C_LLONG_DATA, \
    unsigned long long *: SALTS_BIND_C_ULLONG_DATA, \
    float *: &cmeta_data_float, \
    double *: &cmeta_data_double)

#define SALTS_BIND_C_DATA(T) _Generic((T *)0, \
    void *: (const cmeta_data_desc *)NULL, \
    _Bool *: &cmeta_data_bool, \
    char *: SALTS_BIND_C_CHAR_DATA, \
    signed char *: &cmeta_data_int8, \
    unsigned char *: &cmeta_data_uint8, \
    short *: SALTS_BIND_C_SHORT_DATA, \
    unsigned short *: SALTS_BIND_C_USHORT_DATA, \
    int *: &cmeta_data_int, \
    unsigned int *: SALTS_BIND_C_UINT_DATA, \
    long *: &cmeta_data_long, \
    unsigned long *: SALTS_BIND_C_ULONG_DATA, \
    long long *: SALTS_BIND_C_LLONG_DATA, \
    unsigned long long *: SALTS_BIND_C_ULLONG_DATA, \
    float *: &cmeta_data_float, \
    double *: &cmeta_data_double)

#define SALTS_BIND_C_VALUE_TYPE(T) _Generic((T *)0, \
    _Bool *: &cmeta_type_bool, \
    char *: SALTS_BIND_C_CHAR_TYPE, \
    signed char *: &cmeta_type_int8, \
    unsigned char *: &cmeta_type_uint8, \
    short *: SALTS_BIND_C_SHORT_TYPE, \
    unsigned short *: SALTS_BIND_C_USHORT_TYPE, \
    int *: &cmeta_type_int, \
    unsigned int *: SALTS_BIND_C_UINT_TYPE, \
    long *: &cmeta_type_long, \
    unsigned long *: SALTS_BIND_C_ULONG_TYPE, \
    long long *: SALTS_BIND_C_LLONG_TYPE, \
    unsigned long long *: SALTS_BIND_C_ULLONG_TYPE, \
    float *: &cmeta_type_float, \
    double *: &cmeta_type_double)

#define SALTS_BIND_C_TYPE(T) _Generic((T *)0, \
    void *: &cmeta_type_void, \
    _Bool *: &cmeta_type_bool, \
    char *: SALTS_BIND_C_CHAR_TYPE, \
    signed char *: &cmeta_type_int8, \
    unsigned char *: &cmeta_type_uint8, \
    short *: SALTS_BIND_C_SHORT_TYPE, \
    unsigned short *: SALTS_BIND_C_USHORT_TYPE, \
    int *: &cmeta_type_int, \
    unsigned int *: SALTS_BIND_C_UINT_TYPE, \
    long *: &cmeta_type_long, \
    unsigned long *: SALTS_BIND_C_ULONG_TYPE, \
    long long *: SALTS_BIND_C_LLONG_TYPE, \
    unsigned long long *: SALTS_BIND_C_ULLONG_TYPE, \
    float *: &cmeta_type_float, \
    double *: &cmeta_type_double)

#define SALTS_BIND_C_IS_UNQUALIFIED(T) \
    _Generic(((T *)0)[0], T: 1, default: 0)

#define SALTS_BIND_C_PARAM_DECL(row, ignored) \
    CMETA_PP_TUPLE_GET_0(row) CMETA_PP_TUPLE_GET_1(row)
#define SALTS_BIND_C_PARAM_RAW_TYPE(row, ignored) \
    CMETA_PP_TUPLE_GET_0(row)
#define SALTS_BIND_C_PARAM_META(row, ignored) \
    { sizeof(cmeta_param_desc), \
      CMETA_PP_STRINGIFY(CMETA_PP_TUPLE_GET_1(row)), \
      SALTS_BIND_C_VALUE_TYPE(CMETA_PP_TUPLE_GET_0(row)), \
      CMETA_PARAM_IN }
#define SALTS_BIND_C_PARAM_DATA(row, ignored) \
    SALTS_BIND_C_VALUE_DATA(CMETA_PP_TUPLE_GET_0(row))

#define SALTS_BIND_C_LOAD_ARG(index, row, ignored) \
    typedef CMETA_PP_TUPLE_GET_0(row) CMETA_PP_CAT(salts_arg_t_, index); \
    _Static_assert(SALTS_BIND_C_IS_UNQUALIFIED(CMETA_PP_CAT(salts_arg_t_, index)), \
        "Binding parameter type must be unqualified"); \
    CMETA_PP_CAT(salts_arg_t_, index) CMETA_PP_CAT(salts_arg_, index); \
    if (args[index] == NULL) return CMETA_INVALID_ARGUMENT; \
    memcpy(&CMETA_PP_CAT(salts_arg_, index), args[index], \
           sizeof(CMETA_PP_CAT(salts_arg_, index)));

#define SALTS_BIND_C_PASS_ARG(index, row, ignored) \
    CMETA_PP_SEP_COMMA(index) CMETA_PP_CAT(salts_arg_, index)

#define SALTS_BIND_C_CALL_FREE_0(R, F, N, ...) \
    typedef R salts_ret_t; \
    _Static_assert(SALTS_BIND_C_IS_UNQUALIFIED(salts_ret_t), \
        "Binding return type must be unqualified"); \
    salts_ret_t salts_ret; \
    if (out == NULL) return CMETA_INVALID_ARGUMENT; \
    salts_ret = F(CMETA_PP_MAP_I_N(N, SALTS_BIND_C_PASS_ARG, ~, __VA_ARGS__)); \
    memcpy(out, &salts_ret, sizeof(salts_ret));
#define SALTS_BIND_C_CALL_FREE_1(R, F, N, ...) \
    (void)out; \
    F(CMETA_PP_MAP_I_N(N, SALTS_BIND_C_PASS_ARG, ~, __VA_ARGS__));

#define SALTS_BIND_C_CALL_FREE0_0(R, F) \
    typedef R salts_ret_t; \
    _Static_assert(SALTS_BIND_C_IS_UNQUALIFIED(salts_ret_t), \
        "Binding return type must be unqualified"); \
    salts_ret_t salts_ret; \
    if (out == NULL) return CMETA_INVALID_ARGUMENT; \
    salts_ret = F(); \
    memcpy(out, &salts_ret, sizeof(salts_ret));
#define SALTS_BIND_C_CALL_FREE0_1(R, F) \
    (void)out; \
    F();

#define SALTS_BIND_C_CALL_METHOD_0(R, F, N, ...) \
    typedef R salts_ret_t; \
    _Static_assert(SALTS_BIND_C_IS_UNQUALIFIED(salts_ret_t), \
        "Binding return type must be unqualified"); \
    salts_ret_t salts_ret; \
    if (out == NULL) return CMETA_INVALID_ARGUMENT; \
    salts_ret = F(salts_self, CMETA_PP_MAP_I_N(N, SALTS_BIND_C_PASS_ARG, ~, __VA_ARGS__)); \
    memcpy(out, &salts_ret, sizeof(salts_ret));
#define SALTS_BIND_C_CALL_METHOD_1(R, F, N, ...) \
    (void)out; \
    F(salts_self, CMETA_PP_MAP_I_N(N, SALTS_BIND_C_PASS_ARG, ~, __VA_ARGS__));

#define SALTS_BIND_C_CALL_METHOD0_0(R, F) \
    typedef R salts_ret_t; \
    _Static_assert(SALTS_BIND_C_IS_UNQUALIFIED(salts_ret_t), \
        "Binding return type must be unqualified"); \
    salts_ret_t salts_ret; \
    if (out == NULL) return CMETA_INVALID_ARGUMENT; \
    salts_ret = F(salts_self); \
    memcpy(out, &salts_ret, sizeof(salts_ret));
#define SALTS_BIND_C_CALL_METHOD0_1(R, F) \
    (void)out; \
    F(salts_self);

#define SALTS_BIND_C_SIGNATURE(Name, R, ...) \
    _Static_assert(CMETA_PP_IS_VOID(R) == _Generic((R *)0, void *: 1, default: 0), \
        "Void return type must be spelled 'void'"); \
    static const cmeta_param_desc Name##__param_meta[] = { \
        CMETA_PP_MAP_COMMA(SALTS_BIND_C_PARAM_META, ~, __VA_ARGS__) }; \
    static const cmeta_function_desc Name##__function_meta = { \
        sizeof(cmeta_function_desc), #Name, SALTS_BIND_C_TYPE(R), \
        Name##__param_meta, CMETA_PP_NARG(__VA_ARGS__), \
        CMETA_EFFECT_UNKNOWN, CMETA_PROP_NONE, CMETA_RESULT_UNKNOWN }; \
    static const cmeta_data_desc *const Name##__param_data[] = { \
        CMETA_PP_MAP_COMMA(SALTS_BIND_C_PARAM_DATA, ~, __VA_ARGS__) }; \
    static const cmeta_function_data_desc Name = { \
        sizeof(cmeta_function_data_desc), &Name##__function_meta, \
        SALTS_BIND_C_DATA(R), Name##__param_data, CMETA_PP_NARG(__VA_ARGS__) }

#define SALTS_BIND_C_SIGNATURE0(Name, R) \
    _Static_assert(CMETA_PP_IS_VOID(R) == _Generic((R *)0, void *: 1, default: 0), \
        "Void return type must be spelled 'void'"); \
    static const cmeta_function_desc Name##__function_meta = { \
        sizeof(cmeta_function_desc), #Name, SALTS_BIND_C_TYPE(R), \
        NULL, 0u, CMETA_EFFECT_UNKNOWN, CMETA_PROP_NONE, CMETA_RESULT_UNKNOWN }; \
    static const cmeta_function_data_desc Name = { \
        sizeof(cmeta_function_data_desc), &Name##__function_meta, \
        SALTS_BIND_C_DATA(R), NULL, 0u }

#define SALTS_BIND_C_FUNCTION(R, F, ...) \
    R F(CMETA_PP_MAP_COMMA(SALTS_BIND_C_PARAM_DECL, ~, __VA_ARGS__)); \
    _Static_assert(_Generic(&F, \
        R (*)(CMETA_PP_MAP_COMMA(SALTS_BIND_C_PARAM_RAW_TYPE, ~, __VA_ARGS__)): 1, \
        default: 0), "Binding signature must exactly match native C function"); \
    SALTS_BIND_C_SIGNATURE(F##__binding_data, R, __VA_ARGS__); \
    static cmeta_status F##__binding_invoke( \
        void *context, void *out, const void *const *args, size_t count) { \
        (void)context; \
        if (count != CMETA_PP_NARG(__VA_ARGS__) || args == NULL) \
            return CMETA_INVALID_ARGUMENT; \
        CMETA_PP_MAP_I_N(CMETA_PP_NARG(__VA_ARGS__), SALTS_BIND_C_LOAD_ARG, ~, __VA_ARGS__) \
        CMETA_PP_CAT(SALTS_BIND_C_CALL_FREE_, CMETA_PP_IS_VOID(R))( \
            R, F, CMETA_PP_NARG(__VA_ARGS__), __VA_ARGS__) \
        return CMETA_OK; \
    } \
    static const salts_binding_native F##__binding = { \
        &F##__binding_data, F##__binding_invoke }

#define SALTS_BIND_C_FUNCTION0(R, F) \
    R F(void); \
    _Static_assert(_Generic(&F, R (*)(void): 1, default: 0), \
        "Binding signature must exactly match native C function"); \
    SALTS_BIND_C_SIGNATURE0(F##__binding_data, R); \
    static cmeta_status F##__binding_invoke( \
        void *context, void *out, const void *const *args, size_t count) { \
        (void)context; (void)args; \
        if (count != 0u) return CMETA_INVALID_ARGUMENT; \
        CMETA_PP_CAT(SALTS_BIND_C_CALL_FREE0_, CMETA_PP_IS_VOID(R))(R, F) \
        return CMETA_OK; \
    } \
    static const salts_binding_native F##__binding = { \
        &F##__binding_data, F##__binding_invoke }

#define SALTS_BIND_C_METHOD(R, F, Self, ...) \
    _Static_assert(SALTS_BIND_C_IS_UNQUALIFIED(Self), \
        "Pass the unqualified struct type for Self; const receivers are accepted automatically"); \
    _Static_assert(_Generic(&F, \
        R (*)(Self *, CMETA_PP_MAP_COMMA(SALTS_BIND_C_PARAM_RAW_TYPE, ~, __VA_ARGS__)): 1, \
        R (*)(const Self *, CMETA_PP_MAP_COMMA(SALTS_BIND_C_PARAM_RAW_TYPE, ~, __VA_ARGS__)): 1, \
        default: 0), \
        "Binding method signature must match Self * or const Self * receiver and parameter types"); \
    SALTS_BIND_C_SIGNATURE(F##__binding_data, R, __VA_ARGS__); \
    static cmeta_status F##__binding_invoke( \
        void *context, void *out, const void *const *args, size_t count) { \
        Self *salts_self = (Self *)context; \
        if (salts_self == NULL || count != CMETA_PP_NARG(__VA_ARGS__) || args == NULL) \
            return CMETA_INVALID_ARGUMENT; \
        CMETA_PP_MAP_I_N(CMETA_PP_NARG(__VA_ARGS__), SALTS_BIND_C_LOAD_ARG, ~, __VA_ARGS__) \
        CMETA_PP_CAT(SALTS_BIND_C_CALL_METHOD_, CMETA_PP_IS_VOID(R))( \
            R, F, CMETA_PP_NARG(__VA_ARGS__), __VA_ARGS__) \
        return CMETA_OK; \
    } \
    static const salts_binding_native F##__binding = { \
        &F##__binding_data, F##__binding_invoke }

#define SALTS_BIND_C_METHOD0(R, F, Self) \
    _Static_assert(SALTS_BIND_C_IS_UNQUALIFIED(Self), \
        "Pass the unqualified struct type for Self; const receivers are accepted automatically"); \
    _Static_assert(_Generic(&F, \
        R (*)(Self *): 1, \
        R (*)(const Self *): 1, \
        default: 0), \
        "Binding method signature must match Self * or const Self * receiver"); \
    SALTS_BIND_C_SIGNATURE0(F##__binding_data, R); \
    static cmeta_status F##__binding_invoke( \
        void *context, void *out, const void *const *args, size_t count) { \
        Self *salts_self = (Self *)context; \
        (void)args; \
        if (salts_self == NULL || count != 0u) return CMETA_INVALID_ARGUMENT; \
        CMETA_PP_CAT(SALTS_BIND_C_CALL_METHOD0_, CMETA_PP_IS_VOID(R))(R, F) \
        return CMETA_OK; \
    } \
    static const salts_binding_native F##__binding = { \
        &F##__binding_data, F##__binding_invoke }

#define SALTS_BIND_C_FUNCTION_DATA(F) (&F##__binding_data)
#define SALTS_BIND_C_EXPORT_AS(Alias, F) { (Alias), NULL, &F##__binding, NULL }
#define SALTS_BIND_C_EXPORT(F) SALTS_BIND_C_EXPORT_AS(#F, F)

/* Mutable or read-only scalar fields of an existing C struct; member type is
 * checked at compile time. The resulting property table and instance remain borrowed. */
#define SALTS_BIND_C_FIELD(Name, Object, Field, Type) \
    _Static_assert(SALTS_BIND_C_IS_UNQUALIFIED(Object), \
        "Binding object type must be unqualified"); \
    _Static_assert(SALTS_BIND_C_IS_UNQUALIFIED(Type), \
        "Use SALTS_BIND_C_CONST_FIELD for read-only fields"); \
    _Static_assert(_Generic(&((Object *)0)->Field, Type *: 1, default: 0), \
        "Binding field type must exactly match the native mutable member"); \
    static const cmeta_param_desc Name##__param = { \
        sizeof(cmeta_param_desc), "value", SALTS_BIND_C_VALUE_TYPE(Type), CMETA_PARAM_IN }; \
    static const cmeta_data_desc *const Name##__values[] = {SALTS_BIND_C_VALUE_DATA(Type)}; \
    static const cmeta_function_desc Name##__get_function = { \
        sizeof(cmeta_function_desc), #Name ".get", SALTS_BIND_C_VALUE_TYPE(Type), \
        NULL, 0u, CMETA_EFFECT_UNKNOWN, CMETA_PROP_NONE, CMETA_RESULT_VALUE }; \
    static const cmeta_function_desc Name##__set_function = { \
        sizeof(cmeta_function_desc), #Name ".set", &cmeta_type_void, \
        &Name##__param, 1u, CMETA_EFFECT_STATEFUL, CMETA_PROP_NONE, CMETA_RESULT_UNKNOWN }; \
    static const cmeta_function_data_desc Name##__get_data = { \
        sizeof(cmeta_function_data_desc), &Name##__get_function, \
        SALTS_BIND_C_VALUE_DATA(Type), NULL, 0u }; \
    static const cmeta_function_data_desc Name##__set_data = { \
        sizeof(cmeta_function_data_desc), &Name##__set_function, \
        NULL, Name##__values, 1u }; \
    static cmeta_status Name##__get( \
        void *context, void *out, const void *const *args, size_t count) { \
        Type salts_value; \
        (void)args; \
        if (context == NULL || out == NULL || count != 0u) return CMETA_INVALID_ARGUMENT; \
        salts_value = ((const Object *)context)->Field; \
        memcpy(out, &salts_value, sizeof(salts_value)); \
        return CMETA_OK; \
    } \
    static cmeta_status Name##__set( \
        void *context, void *out, const void *const *args, size_t count) { \
        Type salts_value; \
        (void)out; \
        if (context == NULL || count != 1u || args == NULL || args[0] == NULL) \
            return CMETA_INVALID_ARGUMENT; \
        memcpy(&salts_value, args[0], sizeof(salts_value)); \
        ((Object *)context)->Field = salts_value; \
        return CMETA_OK; \
    } \
    static const salts_binding_native Name##__getter = {&Name##__get_data, Name##__get}; \
    static const salts_binding_native Name##__setter = {&Name##__set_data, Name##__set}; \
    static const salts_binding_property Name = {#Field, &Name##__getter, &Name##__setter}

#define SALTS_BIND_C_CONST_FIELD(Name, Object, Field, Type) \
    _Static_assert(SALTS_BIND_C_IS_UNQUALIFIED(Object), \
        "Binding object type must be unqualified"); \
    _Static_assert(SALTS_BIND_C_IS_UNQUALIFIED(Type), \
        "Pass the unqualified value type to SALTS_BIND_C_CONST_FIELD"); \
    _Static_assert(_Generic(&((const Object *)0)->Field, const Type *: 1, default: 0), \
        "Binding field type must match the native member"); \
    static const cmeta_function_desc Name##__get_function = { \
        sizeof(cmeta_function_desc), #Name ".get", SALTS_BIND_C_VALUE_TYPE(Type), \
        NULL, 0u, CMETA_EFFECT_UNKNOWN, CMETA_PROP_NONE, CMETA_RESULT_VALUE }; \
    static const cmeta_function_data_desc Name##__get_data = { \
        sizeof(cmeta_function_data_desc), &Name##__get_function, \
        SALTS_BIND_C_VALUE_DATA(Type), NULL, 0u }; \
    static cmeta_status Name##__get( \
        void *context, void *out, const void *const *args, size_t count) { \
        Type salts_value; \
        (void)args; \
        if (context == NULL || out == NULL || count != 0u) return CMETA_INVALID_ARGUMENT; \
        salts_value = ((const Object *)context)->Field; \
        memcpy(out, &salts_value, sizeof(salts_value)); \
        return CMETA_OK; \
    } \
    static const salts_binding_native Name##__getter = {&Name##__get_data, Name##__get}; \
    static const salts_binding_property Name = {#Field, &Name##__getter, NULL}

#endif /* !__cplusplus */
#endif /* SALTS_BINDINGS_NATIVE_H */
