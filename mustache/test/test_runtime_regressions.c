#include "tinytest.h"

#include "json_parser.h"
#include "mustache.h"
#include "mustache_json.h"
#include "memory/buffer.h"

#include <stdlib.h>
#include <string.h>

typedef struct RUNTIME_PROVIDER_DATA {
  int root;
  int user;
  int user_name;
  int flag;
  int lambda;
  int fail_lambda;
  int fail_with_sentinel;
  int lambda_null_indexed;
  int lambda_leading_newline;
  int lambda_use_user_name;
  int lambda_echo_brackets;
  int lambda_calls;
  MUSTACHE_TEMPLATE *partial;
  MUSTACHE_TEMPLATE *partial_inner;
} RUNTIME_PROVIDER_DATA;

typedef struct PARSE_ERR_CAPTURE {
  int count;
  int first_code;
  int last_code;
} PARSE_ERR_CAPTURE;

static void capture_parse_error(int err_code, const char *msg, unsigned line, unsigned column,
                                void *parser_data) {
  PARSE_ERR_CAPTURE *cap = (PARSE_ERR_CAPTURE *)parser_data;
  (void)msg;
  (void)line;
  (void)column;
  if (!cap) return;
  if (cap->count == 0) cap->first_code = err_code;
  cap->last_code = err_code;
  cap->count++;
}

static void *runtime_get_root(void *provider_data) {
  return &((RUNTIME_PROVIDER_DATA *)provider_data)->root;
}

static void *runtime_get_child_by_name(void *node, const char *name, size_t size,
                                       void *provider_data) {
  RUNTIME_PROVIDER_DATA *data = (RUNTIME_PROVIDER_DATA *)provider_data;
  if (node == &data->root) {
    if (size == 6 && memcmp(name, "lambda", 6) == 0) return &data->lambda;
    if (size == 4 && memcmp(name, "user", 4) == 0) return &data->user;
    if (size == 4 && memcmp(name, "flag", 4) == 0) return data->flag ? &data->flag : NULL;
  } else if (node == &data->user) {
    if (size == 4 && memcmp(name, "name", 4) == 0) return &data->user_name;
  }
  return NULL;
}

static void *runtime_get_child_by_index(void *node, unsigned index, void *provider_data) {
  RUNTIME_PROVIDER_DATA *data = (RUNTIME_PROVIDER_DATA *)provider_data;
  if (node == &data->lambda && data->lambda_null_indexed) return NULL;
  return node && index == 0 ? node : NULL;
}

static int runtime_dump(void *node, int (*out_fn)(const char *, size_t, void *),
                        void *renderer_data, void *provider_data) {
  RUNTIME_PROVIDER_DATA *data = (RUNTIME_PROVIDER_DATA *)provider_data;
  if (node == &data->user_name) {
    return out_fn("Alice", 5, renderer_data);
  }
  return 0;
}

static MUSTACHE_TEMPLATE *runtime_get_partial(const char *name, size_t size,
                                              void *provider_data) {
  RUNTIME_PROVIDER_DATA *data = (RUNTIME_PROVIDER_DATA *)provider_data;
  if (size == 4 && memcmp(name, "self", 4) == 0) return data->partial;
  if (size == 5 && memcmp(name, "inner", 5) == 0) return data->partial_inner;
  return NULL;
}

static int runtime_is_lambda(void *node, void *provider_data) {
  return node == &((RUNTIME_PROVIDER_DATA *)provider_data)->lambda;
}

static int runtime_call_lambda(void *node, const char *text, size_t text_len, char **out_text,
                               size_t *out_len, void *provider_data) {
  RUNTIME_PROVIDER_DATA *data = (RUNTIME_PROVIDER_DATA *)provider_data;
  static const char result[] = "value";
  static char non_heap_sentinel[] = "do_not_free";
  (void)node;

  data->lambda_calls++;
  if (data->fail_with_sentinel) {
    *out_text = non_heap_sentinel;
    *out_len = sizeof(non_heap_sentinel) - 1;
    return -1;
  }
  if (data->fail_lambda) return -1;

  if (data->lambda_leading_newline) {
    *out_text = (char *)malloc(text_len + 2);
    if (!*out_text) return -1;
    (*out_text)[0] = '\n';
    if (text_len != 0) memcpy(*out_text + 1, text, text_len);
    (*out_text)[text_len + 1] = '\0';
    *out_len = text_len + 1;
    return 0;
  }
  if (data->lambda_echo_brackets) {
    *out_text = (char *)malloc(text_len + 3);
    if (!*out_text) return -1;
    (*out_text)[0] = '[';
    if (text_len != 0) memcpy(*out_text + 1, text, text_len);
    (*out_text)[text_len + 1] = ']';
    (*out_text)[text_len + 2] = '\0';
    *out_len = text_len + 2;
    return 0;
  }
  if (data->lambda_use_user_name) {
    static const char tpl[] = "Hi {{name}}";
    *out_text = (char *)malloc(sizeof(tpl));
    if (!*out_text) return -1;
    memcpy(*out_text, tpl, sizeof(tpl));
    *out_len = sizeof(tpl) - 1;
    return 0;
  }

  *out_text = (char *)malloc(sizeof(result));
  if (!*out_text) return -1;
  memcpy(*out_text, result, sizeof(result));
  *out_len = sizeof(result) - 1;
  return 0;
}

static MUSTACHE_DATAPROVIDER runtime_provider(void) {
  MUSTACHE_DATAPROVIDER provider = {
      runtime_dump,          runtime_get_root, runtime_get_child_by_name,
      runtime_get_child_by_index, runtime_get_partial, runtime_is_lambda,
      runtime_call_lambda};
  return provider;
}

static int failing_output(const char *output, size_t size, void *renderer_data) {
  (void)output;
  (void)size;
  (void)renderer_data;
  return -1;
}

static char *render_json_text(const char *template_text, const char *json_text) {
  json_value_t *json = json_parse(json_text, strlen(json_text));
  MUSTACHE_TEMPLATE *templ = NULL;
  MUSTACHE_STRING_RENDERER renderer = {0};
  char *result = NULL;
  int renderer_ready = 0;

  if (!json) return NULL;
  templ = mustache_compile(template_text, strlen(template_text), NULL, NULL, 0);
  if (!templ) goto cleanup;
  if (mustache_string_renderer_init(&renderer) != 0) goto cleanup;
  renderer_ready = 1;
  if (mustache_render_json(templ, json, &renderer.base, &renderer, NULL, NULL) != 0) goto cleanup;
  result = mustache_string_renderer_get(&renderer);

cleanup:
  if (renderer_ready) mustache_string_renderer_free(&renderer);
  mustache_release(templ);
  json_free(json);
  return result;
}

spec("mustache runtime regressions") {
  it("preserves section tails across variable-length jump boundaries") {
    char template_text[384];
    char expected[304];
    const char *openers[] = {"L{{#items}}", "L{{^items}}"};
    const char *values[] = {"{\"items\":[]}", "{\"items\":[1]}"};
    size_t section, filled, padding;
    for (section = 0u; section < 2u; ++section) {
      for (filled = 0u; filled < 2u; ++filled) {
        for (padding = 0u; padding <= 300u; ++padding) {
          const char *opener = openers[section];
          size_t prefix = strlen(opener);
          char *result;
          int matches;
          memcpy(template_text, opener, prefix);
          memset(template_text + prefix, 'x', padding);
          memcpy(template_text + prefix + padding, "{{/items}}R", sizeof("{{/items}}R"));
          expected[0] = 'L';
          if (section != filled) {
            memset(expected + 1u, 'x', padding);
            expected[padding + 1u] = 'R';
            expected[padding + 2u] = '\0';
          } else {
            memcpy(expected, "LR", sizeof("LR"));
          }
          result = render_json_text(template_text, values[filled]);
          matches = result != NULL && strcmp(result, expected) == 0;
          free(result);
          check_true(matches);
        }
      }
    }
  }

  it("preserves delimiter whitespace and rejects malformed delimiter pairs") {
    static const struct { const char *source; int valid; } cases[] = {
      {"{{=<% %>=}}", 1}, {"{{=<%\t%>=}}", 1},
      {"{{=<%\v%>=}}", 1}, {"{{=<%\f%>=}}", 1},
      {"{{=<% }}=}}", 1},
      {"{{= =}}", 0}, {"{{=}}", 0}, {"{{=a=b c=}}", 0},
      {"{{=a b=c=}}", 0}, {"{{=<% %=>=}}", 0}, {"{{=a b c=}}", 0}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
      MUSTACHE_TEMPLATE *templ = mustache_compile(cases[i].source, strlen(cases[i].source),
                                                  NULL, NULL, 0);
      int valid = templ != NULL;
      if (templ != NULL) mustache_release(templ);
      check_equal(valid, cases[i].valid);
    }
  }

  it("rejects dangling tag openers at EOF and permits openers inside comments") {
    static const char *unclosed_cases[] = {
      "{{", "Hello {{", "Hello {{name", "{{#sec", "{{=", "{{!unclosed", "{{!\nmultiline unclosed"
    };
    MUSTACHE_PARSER parser = {capture_parse_error};
    for (size_t i = 0; i < sizeof(unclosed_cases) / sizeof(unclosed_cases[0]); ++i) {
      PARSE_ERR_CAPTURE cap = {0};
      MUSTACHE_TEMPLATE *templ =
          mustache_compile(unclosed_cases[i], strlen(unclosed_cases[i]), &parser, &cap, 0);
      check_null(templ);
      if (templ) mustache_release(templ);
      check_greater(cap.count, 0);
      check_equal(cap.first_code, MUSTACHE_ERR_DANGLINGTAGOPENER);
    }

    PARSE_ERR_CAPTURE empty_delim_cap = {0};
    MUSTACHE_TEMPLATE *empty_delim = mustache_compile("{{=}}", 5, &parser, &empty_delim_cap, 0);
    check_null(empty_delim);
    check_equal(empty_delim_cap.first_code, MUSTACHE_ERR_INCOMPATIBLETAGCLOSER);

    char *comment_out = render_json_text("123{{! comment with {{foo and {{#bar }}456",
                                         "{\"foo\":\"NO\"}");
    check_not_null(comment_out);
    if (comment_out) check_equal(comment_out, "123456");
    free(comment_out);
  }

  it("accepts empty null-pointer views and rejects unsupported compile flags") {
    MUSTACHE_TEMPLATE *empty_c = mustache_compile(NULL, 0, NULL, NULL, 0);
    vstr empty_view = {NULL, 0};
    MUSTACHE_TEMPLATE *empty_v = mustache_compile_v(empty_view, NULL, NULL, 0);
    MUSTACHE_TEMPLATE *bad_flags = mustache_compile("ok", 2, NULL, NULL, 1u);

    check_not_null(empty_c);
    check_not_null(empty_v);
    check_null(bad_flags);

    mustache_release(empty_c);
    mustache_release(empty_v);
    mustache_release(bad_flags);
  }

  it("does not call the renderer for empty indentation") {
    static const char template_text[] = "{{!comment}}";
    MUSTACHE_TEMPLATE *templ = mustache_compile(template_text, sizeof(template_text) - 1,
                                                NULL, NULL, 0);
    MUSTACHE_DATAPROVIDER provider = runtime_provider();
    MUSTACHE_RENDERER renderer = {failing_output, failing_output};
    RUNTIME_PROVIDER_DATA data = {0};

    check_not_null(templ);
    int result = mustache_process(templ, &renderer, NULL, &provider, &data);
    mustache_release(templ);
    check_equal(result, 0);
  }

  describe("arena renderer") {
    it("should reserve the full escaped quote plus terminator") {
      mem_pool_t pool = {0};
      MUSTACHE_STRING_RENDERER_ARENA renderer = {0};
      char *prefix = NULL;
      char *result = NULL;
      size_t prefix_len = 0;
      int pool_ready = 0;
      int renderer_ready = 0;

      pool_ready = mem_init(&pool, 0) == 0;
      check(pool_ready);
      if (pool_ready) {
        renderer_ready = mustache_string_renderer_init_arena(&renderer, &pool, 1024) == 0;
        check(renderer_ready);
      }
      if (renderer_ready) check_greater(renderer.buffer->capacity, 5);

      if (renderer_ready && renderer.buffer->capacity > 5) {
        prefix_len = renderer.buffer->capacity - 5;
        prefix = (char *)malloc(prefix_len);
        check_not_null(prefix);
      }
      if (prefix) {
        memset(prefix, 'a', prefix_len);
        check_equal(renderer.base.out_verbatim(prefix, prefix_len, &renderer), 0);
        check_equal(renderer.base.out_escaped("\"", 1, &renderer), 0);
        check_equal(renderer.buffer->used, prefix_len + 6);
        result = mustache_string_renderer_get_arena(&renderer);
        check_not_null(result);
        if (result) check_equal(result + prefix_len, "&quot;", 6);
      }

      free(prefix);
      if (renderer_ready) mustache_string_renderer_free_arena(&renderer);
      if (pool_ready) mem_destroy(&pool);
    }

    it("should reject a missing arena") {
      MUSTACHE_STRING_RENDERER_ARENA renderer;
      check_not_equal(mustache_string_renderer_init_arena(&renderer, NULL, 16), 0);
    }

    it("should escape mixed SIMD spans identically in string and arena renderers") {
      char input[160];
      MUSTACHE_STRING_RENDERER str_renderer = {0};
      MUSTACHE_STRING_RENDERER_ARENA arena_renderer = {0};
      mem_pool_t pool = {0};
      char *s_out = NULL;
      char *a_out = NULL;

      memset(input, 'm', 64);
      memcpy(input + 64, "<tag attr=\"a&b\" single='c'>", 27);
      memset(input + 91, 'n', 68);
      input[159] = '\0';

      check_equal(mustache_string_renderer_init(&str_renderer), 0);
      check_equal(mem_init(&pool, 0), 0);
      check_equal(mustache_string_renderer_init_arena(&arena_renderer, &pool, 64), 0);

      check_equal(str_renderer.base.out_escaped(input, 159, &str_renderer), 0);
      check_equal(arena_renderer.base.out_escaped(input, 159, &arena_renderer), 0);

      s_out = mustache_string_renderer_get(&str_renderer);
      a_out = mustache_string_renderer_get_arena(&arena_renderer);
      check_not_null(s_out);
      check_not_null(a_out);
      if (s_out && a_out) {
        check_equal(s_out, a_out);
        check_contains(s_out, "&lt;tag attr=&quot;a&amp;b&quot; single=&#39;c&#39;&gt;");
      }

      free(s_out);
      mustache_string_renderer_free(&str_renderer);
      mustache_string_renderer_free_arena(&arena_renderer);
      mem_destroy(&pool);
    }
  }

  describe("JSON provider") {
    it("should preserve large JSON integer text") {
      char *result = render_json_text("{{signed}}|{{unsigned}}",
                                      "{\"signed\":9007199254740993,"
                                      "\"unsigned\":18446744073709551615}");
      check_not_null(result);
      if (result) check_equal(result, "9007199254740993|18446744073709551615");
      free(result);
    }

    it("should resolve names without allocating a C string in arena mode") {
      static const char template_text[] = "{{answer}}";
      static const char json_text[] = "{\"answer\":\"ok\"}";
      json_value_t *json = json_parse(json_text, sizeof(json_text) - 1);
      MUSTACHE_TEMPLATE *templ = mustache_compile(template_text, sizeof(template_text) - 1,
                                                  NULL, NULL, 0);
      MUSTACHE_JSON_PROVIDER provider = {0};
      MUSTACHE_STRING_RENDERER renderer = {0};
      mem_pool_t pool = {0};
      char *result = NULL;
      int pool_ready = 0;
      int provider_ready = 0;
      int renderer_ready = 0;

      check_not_null(json);
      check_not_null(templ);
      pool_ready = mem_init(&pool, 0) == 0;
      check(pool_ready);
      if (pool_ready) {
        provider_ready =
            mustache_json_provider_init_arena(&provider, json, NULL, NULL, &pool) == 0;
        check(provider_ready);
      }
      renderer_ready = mustache_string_renderer_init(&renderer) == 0;
      check(renderer_ready);
      if (json && templ && provider_ready && renderer_ready) {
        check_equal(mustache_process(templ, &renderer.base, &renderer, &provider.base, &provider),
                     0);
        result = mustache_string_renderer_get(&renderer);
        check_not_null(result);
        if (result) check_equal(result, "ok");
      }

      free(result);
      if (renderer_ready) mustache_string_renderer_free(&renderer);
      if (pool_ready) mem_destroy(&pool);
      mustache_release(templ);
      json_free(json);
    }
  }

  describe("failure propagation") {
    it("should propagate lambda callback failures") {
      static const char template_text[] = "{{lambda}}";
      MUSTACHE_TEMPLATE *templ = mustache_compile(template_text, sizeof(template_text) - 1,
                                                  NULL, NULL, 0);
      MUSTACHE_DATAPROVIDER provider = runtime_provider();
      RUNTIME_PROVIDER_DATA data = {0};
      MUSTACHE_STRING_RENDERER renderer = {0};
      int renderer_ready;

      data.fail_lambda = 1;
      check_not_null(templ);
      renderer_ready = mustache_string_renderer_init(&renderer) == 0;
      check(renderer_ready);
      if (templ && renderer_ready) {
        check_not_equal(mustache_process(templ, &renderer.base, &renderer, &provider, &data), 0);
      }
      if (renderer_ready) mustache_string_renderer_free(&renderer);
      mustache_release(templ);
    }

    it("should propagate section lambda callback failures") {
      static const char template_text[] = "{{#lambda}}content{{/lambda}}";
      MUSTACHE_TEMPLATE *templ = mustache_compile(template_text, sizeof(template_text) - 1,
                                                  NULL, NULL, 0);
      MUSTACHE_DATAPROVIDER provider = runtime_provider();
      RUNTIME_PROVIDER_DATA data = {0};
      MUSTACHE_STRING_RENDERER renderer = {0};
      int renderer_ready;

      data.fail_lambda = 1;
      check_not_null(templ);
      renderer_ready = mustache_string_renderer_init(&renderer) == 0;
      check(renderer_ready);
      if (templ && renderer_ready) {
        check_not_equal(mustache_process(templ, &renderer.base, &renderer, &provider, &data), 0);
      }
      if (renderer_ready) mustache_string_renderer_free(&renderer);
      mustache_release(templ);
    }

    it("should propagate output failures after lambda rendering") {
      static const char template_text[] = "{{lambda}}";
      MUSTACHE_TEMPLATE *templ = mustache_compile(template_text, sizeof(template_text) - 1,
                                                  NULL, NULL, 0);
      MUSTACHE_DATAPROVIDER provider = runtime_provider();
      MUSTACHE_RENDERER renderer = {failing_output, failing_output};
      RUNTIME_PROVIDER_DATA data = {0};

      check_not_null(templ);
      if (templ) check_not_equal(mustache_process(templ, &renderer, NULL, &provider, &data), 0);
      mustache_release(templ);
    }
  }

  describe("render depth") {
    it("should stop self-recursive partials at the configured limit") {
      static const char template_text[] = "{{>self}}";
      MUSTACHE_TEMPLATE *templ = mustache_compile(template_text, sizeof(template_text) - 1,
                                                  NULL, NULL, 0);
      MUSTACHE_DATAPROVIDER provider = runtime_provider();
      RUNTIME_PROVIDER_DATA data = {0};
      MUSTACHE_STRING_RENDERER renderer = {0};
      int renderer_ready;

      data.partial = templ;
      check_not_null(templ);
      renderer_ready = mustache_string_renderer_init(&renderer) == 0;
      check(renderer_ready);
      if (templ && renderer_ready) {
        check_not_equal(mustache_process_ex(templ, &renderer.base, &renderer, &provider, &data, 4), 0);
      }
      if (renderer_ready) mustache_string_renderer_free(&renderer);
      mustache_release(templ);
    }
  }

  describe("lambdas and partial indentation") {
    it("treats lambdas in inverted sections as truthy without calling them") {
      static const char template_text[] = "<{{^lambda}}fallback{{/lambda}}>";
      MUSTACHE_TEMPLATE *templ = mustache_compile(template_text, sizeof(template_text) - 1,
                                                  NULL, NULL, 0);
      MUSTACHE_DATAPROVIDER provider = runtime_provider();
      RUNTIME_PROVIDER_DATA data = {0};
      MUSTACHE_STRING_RENDERER renderer = {0};
      char *result = NULL;
      int renderer_ready;

      data.lambda_null_indexed = 1;
      check_not_null(templ);
      renderer_ready = mustache_string_renderer_init(&renderer) == 0;
      check(renderer_ready);
      if (templ && renderer_ready) {
        check_equal(mustache_process(templ, &renderer.base, &renderer, &provider, &data), 0);
        check_equal(data.lambda_calls, 0);
        result = mustache_string_renderer_get(&renderer);
        check_not_null(result);
        if (result) check_equal(result, "<>");
      }
      free(result);
      if (renderer_ready) mustache_string_renderer_free(&renderer);
      mustache_release(templ);
    }

    it("preserves enclosing section context and leading newlines in lambdas") {
      static const char interp_tpl[] = "{{#user}}{{lambda}}{{/user}}";
      static const char sec_tpl[] =
          "{{! ignore {{= @ @ = }}{{= | | =}}|#user||#lambda||name||/lambda||/user|";
      MUSTACHE_DATAPROVIDER provider = runtime_provider();
      MUSTACHE_TEMPLATE *t1 = mustache_compile(interp_tpl, sizeof(interp_tpl) - 1, NULL, NULL, 0);
      MUSTACHE_TEMPLATE *t2 = mustache_compile(sec_tpl, sizeof(sec_tpl) - 1, NULL, NULL, 0);

      check_not_null(t1);
      check_not_null(t2);

      if (t1) {
        RUNTIME_PROVIDER_DATA data = {0};
        MUSTACHE_STRING_RENDERER renderer = {0};
        char *result = NULL;
        data.lambda_use_user_name = 1;
        if (mustache_string_renderer_init(&renderer) == 0) {
          check_equal(mustache_process(t1, &renderer.base, &renderer, &provider, &data), 0);
          result = mustache_string_renderer_get(&renderer);
          check_not_null(result);
          if (result) check_equal(result, "Hi Alice");
          free(result);
          mustache_string_renderer_free(&renderer);
        }
      }

      if (t2) {
        RUNTIME_PROVIDER_DATA data = {0};
        MUSTACHE_STRING_RENDERER renderer = {0};
        char *result = NULL;
        data.lambda_leading_newline = 1;
        if (mustache_string_renderer_init(&renderer) == 0) {
          check_equal(mustache_process(t2, &renderer.base, &renderer, &provider, &data), 0);
          result = mustache_string_renderer_get(&renderer);
          check_not_null(result);
          if (result) check_equal(result, "\nAlice");
          free(result);
          mustache_string_renderer_free(&renderer);
        }
      }

      mustache_release(t1);
      mustache_release(t2);
    }

    it("does not free lambda out_text when call_lambda fails") {
      static const char template_text[] = "{{lambda}}";
      MUSTACHE_TEMPLATE *templ = mustache_compile(template_text, sizeof(template_text) - 1,
                                                  NULL, NULL, 0);
      MUSTACHE_DATAPROVIDER provider = runtime_provider();
      RUNTIME_PROVIDER_DATA data = {0};
      MUSTACHE_STRING_RENDERER renderer = {0};
      int renderer_ready;

      data.fail_with_sentinel = 1;
      check_not_null(templ);
      renderer_ready = mustache_string_renderer_init(&renderer) == 0;
      check(renderer_ready);
      if (templ && renderer_ready) {
        check_not_equal(mustache_process(templ, &renderer.base, &renderer, &provider, &data), 0);
      }
      if (renderer_ready) mustache_string_renderer_free(&renderer);
      mustache_release(templ);
    }

    it("indents partials without leaking standalone whitespace or indenting inline partials") {
      static const char host_tpl[] = "  {{>self}}";
      static const char standalone_sub[] =
          "{{! comment }}\n  {{#flag}}\nbody\n  {{/flag}}\n  {{>inner}}";
      static const char inline_sub[] = "head {{>inner}} tail\nnext";
      static const char inner_tpl[] = "x\ny";
      MUSTACHE_DATAPROVIDER provider = runtime_provider();
      MUSTACHE_TEMPLATE *host = mustache_compile(host_tpl, sizeof(host_tpl) - 1, NULL, NULL, 0);
      MUSTACHE_TEMPLATE *sub1 =
          mustache_compile(standalone_sub, sizeof(standalone_sub) - 1, NULL, NULL, 0);
      MUSTACHE_TEMPLATE *sub2 =
          mustache_compile(inline_sub, sizeof(inline_sub) - 1, NULL, NULL, 0);
      MUSTACHE_TEMPLATE *inner = mustache_compile(inner_tpl, sizeof(inner_tpl) - 1, NULL, NULL, 0);

      check_not_null(host);
      check_not_null(sub1);
      check_not_null(sub2);
      check_not_null(inner);

      if (host && sub1 && inner) {
        RUNTIME_PROVIDER_DATA data = {0};
        MUSTACHE_STRING_RENDERER renderer = {0};
        char *result = NULL;
        data.flag = 1;
        data.partial = sub1;
        data.partial_inner = inner;
        if (mustache_string_renderer_init(&renderer) == 0) {
          check_equal(mustache_process(host, &renderer.base, &renderer, &provider, &data), 0);
          result = mustache_string_renderer_get(&renderer);
          check_not_null(result);
          if (result) check_equal(result, "  body\n    x\n    y");
          free(result);
          mustache_string_renderer_free(&renderer);
        }
      }

      if (host && sub2 && inner) {
        RUNTIME_PROVIDER_DATA data = {0};
        MUSTACHE_STRING_RENDERER renderer = {0};
        char *result = NULL;
        data.partial = sub2;
        data.partial_inner = inner;
        if (mustache_string_renderer_init(&renderer) == 0) {
          check_equal(mustache_process(host, &renderer.base, &renderer, &provider, &data), 0);
          result = mustache_string_renderer_get(&renderer);
          check_not_null(result);
          if (result) check_equal(result, "  head x\ny tail\n  next");
          free(result);
          mustache_string_renderer_free(&renderer);
        }
      }

      mustache_release(inner);
      mustache_release(sub2);
      mustache_release(sub1);
      mustache_release(host);
    }
  }
}
