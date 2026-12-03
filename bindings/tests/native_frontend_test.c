#include "fixtures/native_math.h"
#include <bindings/lua.h>
#include <bindings/quickjs.h>
#include <data_bind_typescript.h>
#include <lauxlib.h>
#include <string.h>
#include "tinytest.h"

SALTS_BIND_C_FUNCTION(int, native_add, (int, left), (int, right));
SALTS_BIND_C_FUNCTION(int, native_sum3, (int, a), (int, b), (int, c));
SALTS_BIND_C_FUNCTION(void, native_store, (int, value));
SALTS_BIND_C_FUNCTION0(int, native_load);
SALTS_BIND_C_FUNCTION(uint64_t, native_scale_u64, (uint64_t, value), (uint32_t, factor));

SALTS_BIND_C_FIELD(point_x, native_point, x, int);
SALTS_BIND_C_FIELD(point_y, native_point, y, int);

SALTS_BIND_C_METHOD(int64_t, native_c_counter_add, native_c_counter, (int64_t, left), (int32_t, right));
SALTS_BIND_C_METHOD0(int64_t, native_c_counter_read, native_c_counter);
SALTS_BIND_C_METHOD0(void, native_c_counter_reset, native_c_counter);
SALTS_BIND_C_FIELD(counter_value, native_c_counter, value, int64_t);
SALTS_BIND_C_CONST_FIELD(counter_id, native_c_counter, id, uint32_t);
SALTS_BIND_C_FIELD(counter_active, native_c_counter, active, bool);

SALTS_BIND_C_SIGNATURE(script_mix_sig, int64_t, (int64_t, base), (uint32_t, step), (bool, negate));
SALTS_BIND_C_SIGNATURE0(script_void_sig, void);

typedef struct c_ts_sink {
  char text[4096];
  size_t size;
} c_ts_sink;

static bool append_c_ts_sink(void *context, const char *chunk, size_t size) {
  c_ts_sink *sink = (c_ts_sink *)context;
  if (size >= sizeof(sink->text) - sink->size) return false;
  memcpy(sink->text + sink->size, chunk, size);
  sink->size += size;
  sink->text[sink->size] = '\0';
  return true;
}

spec("External C binding declarations") {
  it("binds unrelated C source without the CMeta finite callable catalog") {
    const salts_binding_function functions[] = {
        SALTS_BIND_C_EXPORT(native_add), SALTS_BIND_C_EXPORT(native_sum3),
        SALTS_BIND_C_EXPORT(native_store), SALTS_BIND_C_EXPORT(native_load),
        SALTS_BIND_C_EXPORT_AS("scale_u64", native_scale_u64)};
    native_point point = {3, 4};
    native_c_counter counter = {100, 7u, true};
    const salts_binding_property properties[] = {point_x, point_y};
    const salts_binding_function counter_methods[] = {
        SALTS_BIND_C_EXPORT_AS("add", native_c_counter_add),
        SALTS_BIND_C_EXPORT_AS("read", native_c_counter_read),
        SALTS_BIND_C_EXPORT_AS("reset", native_c_counter_reset)};
    const salts_binding_property counter_properties[] = {
        counter_value, counter_id, counter_active};
    const salts_binding_native_object point_binding = {&point, NULL, 0, properties, 2};
    const salts_binding_native_object counter_binding = {
        &counter, counter_methods, 3, counter_properties, 3};
    const salts_binding_object objects[] = {
        {"point", NULL, &point_binding},
        {"counter", NULL, &counter_binding}};
    const salts_binding_module module = {functions, 5, objects, 2};
    const salts_lua_limits lua_limits = {8, 32, 4096};
    const salts_quickjs_limits js_limits = {8, 32, 4096};
    lua_State *lua = luaL_newstate();
    JSRuntime *runtime = JS_NewRuntime();
    JSContext *js = JS_NewContext(runtime);
    JSValue value = JS_UNDEFINED, global, result;
    int32_t number = 0;
    uint64_t big_u64 = 0u;
    int64_t big_i64 = 0;
    c_ts_sink ts = {{0}, 0u};
    const DataBindTypeScriptOptions ts_options = {"NativeC", 32, 8, 128, 4096};
    const char script[] = "native.native_sum3(10, 20, native.native_add(5, 7))";

    check_equal(salts_lua_push_module(lua, &module, lua_limits), CMETA_OK);
    lua_setglobal(lua, "native");
    check_equal(luaL_dostring(lua, "return native.native_sum3(10, 20, native.native_add(5, 7))"), LUA_OK);
    check_equal(lua_tointeger(lua, -1), (lua_Integer)42);
    check_equal(luaL_dostring(lua, "native.point.x = 9; return native.point.x + native.point.y"), LUA_OK);
    check_equal(lua_tointeger(lua, -1), (lua_Integer)13);
    check_equal(point.x, 9);
    check_equal(luaL_dostring(lua, "native.native_store(13); return native.native_load()"), LUA_OK);
    check_equal(lua_tointeger(lua, -1), (lua_Integer)13);
    check_equal(luaL_dostring(lua, "return native.scale_u64(1000000000, 5)"), LUA_OK);
    check_equal(lua_tointeger(lua, -1), (lua_Integer)5000000000LL);

    /* Pure C11 methods, fixed-width fields, dot 0-arg calls, and const fields in Lua */
    check_equal(luaL_dostring(lua, "return native.counter.id"), LUA_OK);
    check_equal(lua_tointeger(lua, -1), (lua_Integer)7);
    check_not_equal(luaL_dostring(lua, "native.counter.id = 99"), LUA_OK);
    check_equal(luaL_dostring(lua, "return native.counter:add(20, 5)"), LUA_OK);
    check_equal(lua_tointeger(lua, -1), (lua_Integer)125);
    check_equal(counter.value, 125);
    check_equal(luaL_dostring(lua, "native.counter.reset(); return native.counter:read()"), LUA_OK);
    check_equal(lua_tointeger(lua, -1), (lua_Integer)0);
    check_false(counter.active);
    check_equal(luaL_dostring(lua, "native.counter.active = true; return native.counter.active"), LUA_OK);
    check_true(lua_toboolean(lua, -1) != 0);
    check_true(counter.active);

    check_equal(salts_quickjs_push_module(js, &module, js_limits, &value), CMETA_OK);
    global = JS_GetGlobalObject(js);
    check_equal(JS_SetPropertyStr(js, global, "native", value), 1);
    JS_FreeValue(js, global);
    result = JS_Eval(js, script, sizeof(script) - 1, "native.js", JS_EVAL_TYPE_GLOBAL);
    check_false(JS_IsException(result));
    check_equal(JS_ToInt32(js, &number, result), 0);
    check_equal(number, 42);
    JS_FreeValue(js, result);
    {
      const char store[] = "native.native_store(21); native.native_load()";
      result = JS_Eval(js, store, sizeof(store) - 1, "store.js", JS_EVAL_TYPE_GLOBAL);
      check_false(JS_IsException(result));
      check_equal(JS_ToInt32(js, &number, result), 0);
      check_equal(number, 21);
      JS_FreeValue(js, result);
    }
    {
      const char write_field[] = "native.point.y = 8; native.point.x + native.point.y";
      result = JS_Eval(js, write_field, sizeof(write_field) - 1, "point.js", JS_EVAL_TYPE_GLOBAL);
      check_false(JS_IsException(result));
      check_equal(JS_ToInt32(js, &number, result), 0);
      check_equal(number, 17);
      check_equal(point.y, 8);
      JS_FreeValue(js, result);
    }
    {
      const char scale_js[] = "native.scale_u64(3000000000n, 3)";
      result = JS_Eval(js, scale_js, sizeof(scale_js) - 1, "scale.js", JS_EVAL_TYPE_GLOBAL);
      check_false(JS_IsException(result));
      check_equal(JS_ToBigUint64(js, &big_u64, result), 0);
      check_equal(big_u64, UINT64_C(9000000000));
      JS_FreeValue(js, result);
    }
    {
      const char counter_js[] = "native.counter.value = 50n; native.counter.add(10n, 4); native.counter.read()";
      result = JS_Eval(js, counter_js, sizeof(counter_js) - 1, "counter.js", JS_EVAL_TYPE_GLOBAL);
      check_false(JS_IsException(result));
      check_equal(JS_ToBigInt64(js, &big_i64, result), 0);
      check_equal(big_i64, INT64_C(64));
      check_equal(counter.value, INT64_C(64));
      JS_FreeValue(js, result);
    }
    {
      const char readonly_js[] = "'use strict'; native.counter.id = 88";
      result = JS_Eval(js, readonly_js, sizeof(readonly_js) - 1, "readonly.js", JS_EVAL_TYPE_GLOBAL);
      check_true(JS_IsException(result));
      JS_FreeValue(js, JS_GetException(js));
      check_equal(counter.id, 7u);
    }

    /* Emit TypeScript declarations directly from the pure C11 binding module */
    check_equal(data_bind_typescript_emit(&module, &ts_options, append_c_ts_sink, &ts), CMETA_OK);
    check_contains(ts.text, "\"scale_u64\": (arg0: bigint, arg1: number) => bigint;");
    check_contains(ts.text, "\"value\": bigint; readonly \"id\": number; \"active\": boolean;");
    check_contains(ts.text, "readonly \"add\": (arg0: bigint, arg1: number) => bigint;");
    check_contains(ts.text, "readonly \"reset\": () => void;");

    lua_close(lua);
    JS_FreeContext(js);
    JS_FreeRuntime(runtime);
  }

  it("calls Lua and QuickJS functions from pure C11 using SALTS_BIND_C_SIGNATURE") {
    const salts_lua_limits lua_limits = {8, 32, 4096};
    const salts_quickjs_limits js_limits = {8, 32, 4096};
    lua_State *lua = luaL_newstate();
    JSRuntime *runtime = JS_NewRuntime();
    JSContext *js = JS_NewContext(runtime);
    int64_t base = 40;
    uint32_t step = 2u;
    bool negate = true;
    const void *args[] = {&base, &step, &negate};
    int64_t out = 0;
    int top;
    JSValue fn;

    check_equal(luaL_dostring(lua, "return function(b, s, neg) local v = b + s; if neg then return -v end return v end"), LUA_OK);
    top = lua_gettop(lua);
    check_equal(salts_lua_call_script(lua, -1, &script_mix_sig, &out, args, 3u, lua_limits), CMETA_OK);
    check_equal(out, INT64_C(-42));
    check_equal(lua_gettop(lua), top);

    check_equal(luaL_dostring(lua, "called_void = false; return function() called_void = true end"), LUA_OK);
    check_equal(salts_lua_call_script(lua, -1, &script_void_sig, NULL, NULL, 0u, lua_limits), CMETA_OK);
    lua_getglobal(lua, "called_void");
    check_true(lua_toboolean(lua, -1) != 0);

    {
      const char js_src[] = "(function(b, s, neg) { const v = b + BigInt(s); return neg ? -v : v; })";
      fn = JS_Eval(js, js_src, sizeof(js_src) - 1, "mix.js", JS_EVAL_TYPE_GLOBAL);
      check_false(JS_IsException(fn));
      out = 0;
      check_equal(salts_quickjs_call_script(js, fn, &script_mix_sig, &out, args, 3u, js_limits), CMETA_OK);
      check_equal(out, INT64_C(-42));
      JS_FreeValue(js, fn);
    }
    {
      const char js_void[] = "(function() { globalThis.called_void = 1; })";
      JSValue global;
      JSValue prop;
      int32_t flag = 0;
      fn = JS_Eval(js, js_void, sizeof(js_void) - 1, "void.js", JS_EVAL_TYPE_GLOBAL);
      check_false(JS_IsException(fn));
      check_equal(salts_quickjs_call_script(js, fn, &script_void_sig, NULL, NULL, 0u, js_limits), CMETA_OK);
      JS_FreeValue(js, fn);
      global = JS_GetGlobalObject(js);
      prop = JS_GetPropertyStr(js, global, "called_void");
      check_equal(JS_ToInt32(js, &flag, prop), 0);
      check_equal(flag, 1);
      JS_FreeValue(js, prop);
      JS_FreeValue(js, global);
    }

    lua_close(lua);
    JS_FreeContext(js);
    JS_FreeRuntime(runtime);
  }
}
