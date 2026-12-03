#include "tinytest.h"

#include "mustache.h"
#include "mustache_xml.h"
#include <xml_parser/xml_parser.h>

#include <stdlib.h>
#include <string.h>

static char *render_xml_text(const char *template_text, const char *xml_text) {
  xml_document document = {0};
  MUSTACHE_TEMPLATE *templ = NULL;
  MUSTACHE_STRING_RENDERER renderer = {0};
  char *result = NULL;
  int renderer_ready = 0;

  if (xml_parse(&document, xml_text, strlen(xml_text), NULL, NULL) != SALTS_XML_OK)
    return NULL;
  templ = mustache_compile(template_text, strlen(template_text), NULL, NULL, 0);
  if (!templ) goto cleanup;
  if (mustache_string_renderer_init(&renderer) != 0) goto cleanup;
  renderer_ready = 1;
  if (mustache_render_xml(templ, (void *)xml_document_root(&document).impl,
                          &renderer.base, &renderer, NULL, NULL) != 0)
    goto cleanup;
  result = mustache_string_renderer_get(&renderer);

cleanup:
  if (renderer_ready) mustache_string_renderer_free(&renderer);
  mustache_release(templ);
  xml_document_destroy(&document);
  return result;
}

spec("mustache XML integration") {
  describe("name matching") {
    it("should preserve XML element and attribute case") {
      char *result = render_xml_text("{{Foo}}|{{foo}}|{{FOO}}|{{Name}}|{{name}}",
                                     "<root Name=\"Upper\" name=\"lower\">"
                                     "<Foo>A</Foo><foo>B</foo></root>");
      check_not_null(result);
      if (result) check_equal(result, "A|B||Upper|lower");
      free(result);
    }

    it("should not merge equal local names from different namespaces") {
      char *result = render_xml_text("{{a:item}}|{{b:item}}|{{item}}",
                                     "<root xmlns:a=\"urn:a\" xmlns:b=\"urn:b\">"
                                     "<a:item>A</a:item><b:item>B</b:item></root>");
      check_not_null(result);
      if (result) check_equal(result, "A|B|");
      free(result);
    }
  }

  describe("repeated elements") {
    it("should iterate exact-name siblings") {
      char *result = render_xml_text("{{#item}}{{.}},{{/item}}",
                                     "<root><item>A</item><item>B</item></root>");
      check_not_null(result);
      if (result) check_equal(result, "A,B,");
      free(result);
    }

    it("should reuse surrogate lists across repeated lookups") {
      xml_document document = {0};
      static const char xml_text[] =
          "<root><pass>1</pass><pass>2</pass><item>A</item><item>B</item></root>";
      static const char template_text[] = "{{#pass}}{{#item}}{{.}}{{/item}}|{{/pass}}";
      MUSTACHE_TEMPLATE *templ = NULL;
      MUSTACHE_XML_PROVIDER provider = {0};
      MUSTACHE_STRING_RENDERER renderer = {0};
      char *result = NULL;

      check_equal(xml_parse(&document, xml_text, sizeof(xml_text) - 1, NULL, NULL), SALTS_XML_OK);
      templ = mustache_compile(template_text, sizeof(template_text) - 1, NULL, NULL, 0);
      check_not_null(templ);
      if (document.impl && templ) {
        check_equal(mustache_xml_provider_init(&provider, (void *)xml_document_root(&document).impl,
                                               NULL, NULL),
                    0);
        check_equal(mustache_string_renderer_init(&renderer), 0);
        check_equal(mustache_process(templ, &renderer.base, &renderer, &provider.base, &provider),
                    0);
        check_equal(mustache_xml_provider_status(&provider), 0);
        /* Exactly two distinct repeated sibling groups: pass and item */
        check_equal(provider.list_count, (size_t)2);
        result = mustache_string_renderer_get(&renderer);
        check_not_null(result);
        if (result) check_equal(result, "AB|AB|");
        free(result);
        mustache_string_renderer_free(&renderer);
        mustache_xml_provider_free(&provider);
      }
      mustache_release(templ);
      xml_document_destroy(&document);
    }
  }

  describe("entity decoding and CDATA") {
    it("should decode XML entities without double-escaping and preserve CDATA") {
      char *result = render_xml_text(
          "{{attr}}|{{{attr}}}|{{text}}|{{{text}}}|{{cdata}}|{{{cdata}}}",
          "<root attr=\"A &amp; B &lt;3&#33;\">"
          "<text>1 &lt; 2 &amp; &#x41;&#66;</text>"
          "<cdata><![CDATA[raw &amp; <tag>]]></cdata>"
          "</root>");
      check_not_null(result);
      if (result) {
        check_equal(result,
                    "A &amp; B &lt;3!|A & B <3!|1 &lt; 2 &amp; AB|1 < 2 & AB|"
                    "raw &amp;amp; &lt;tag&gt;|raw &amp; <tag>");
      }
      free(result);
    }

    it("should decode entities across long SIMD-scanned literal spans") {
      char xml_buf[700];
      char expected[600];
      memset(xml_buf, 0, sizeof(xml_buf));
      memcpy(xml_buf, "<root><text>", 12);
      memset(xml_buf + 12, 'x', 300);
      memcpy(xml_buf + 312, "&amp;", 5);
      memset(xml_buf + 317, 'y', 260);
      memcpy(xml_buf + 577, "&lt;end&gt;</text></root>", 26);

      memset(expected, 'x', 300);
      expected[300] = '&';
      memset(expected + 301, 'y', 260);
      memcpy(expected + 561, "<end>", 6);

      char *result = render_xml_text("{{{text}}}", xml_buf);
      check_not_null(result);
      if (result) check_equal(result, expected);
      free(result);
    }
  }

  describe("provider status") {
    it("should reject a missing provider") {
      check_not_equal(mustache_xml_provider_status(NULL), 0);
    }

    it("should report success after initialization") {
      xml_document document = {0};
      MUSTACHE_XML_PROVIDER provider;
      check_equal(xml_parse(&document, "<root/>", strlen("<root/>"), NULL, NULL),
                  SALTS_XML_OK);
      if (document.impl) {
        check_equal(mustache_xml_provider_init(
                        &provider, (void *)xml_document_root(&document).impl,
                        NULL, NULL),
                    0);
        check_equal(mustache_xml_provider_status(&provider), 0);
        mustache_xml_provider_free(&provider);
        xml_document_destroy(&document);
      }
    }
  }
}
