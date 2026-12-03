/**
 * @file mustache_xml.c
 * @brief XML data provider implementation backed by Salts::XmlParser
 */

#include "mustache_xml.h"

#include <core/scan.h>
#include <xml_parser/xml_parser.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define MUSTACHE_XML_PROVIDER_ERROR_CAPACITY SIZE_MAX
#define MUSTACHE_XML_DECODE_CHUNK_SIZE 256u

typedef struct {
    const void *parent_node;
    size_t count;
    void **items;
} SURROGATE_LIST;

static int xml_dump(void *node, int (*out_fn)(const char *, size_t, void *),
                    void *renderer_data, void *provider_data);
static void *xml_get_root(void *provider_data);
static void *xml_get_child_by_name(void *node, const char *name, size_t size,
                                   void *provider_data);
static void *xml_get_child_by_index(void *node, unsigned index, void *provider_data);
static MUSTACHE_TEMPLATE *xml_get_partial(const char *name, size_t size,
                                          void *provider_data);
static int xml_provider_failed(const MUSTACHE_XML_PROVIDER *provider);

static xml_node xml_node_from_raw(const void *impl) {
    const xml_node node = {impl};
    return node;
}

static int xml_view_eq(xml_string_view candidate, const char *expected,
                       size_t expected_size) {
    return candidate.size == expected_size &&
           (expected_size == 0u ||
            (candidate.data != NULL && memcmp(candidate.data, expected, expected_size) == 0));
}

static int xml_entity_scalar_valid(uint32_t value) {
    return value == UINT32_C(0x09) || value == UINT32_C(0x0a) ||
           value == UINT32_C(0x0d) ||
           (value >= UINT32_C(0x20) && value <= UINT32_C(0xd7ff)) ||
           (value >= UINT32_C(0xe000) && value <= UINT32_C(0xfffd)) ||
           (value >= UINT32_C(0x10000) && value <= UINT32_C(0x10ffff));
}

static size_t xml_utf8_write(uint32_t value, char *out) {
    if (value <= UINT32_C(0x7f)) {
        out[0] = (char)value;
        return 1u;
    }
    if (value <= UINT32_C(0x7ff)) {
        out[0] = (char)(unsigned char)(UINT32_C(0xc0) | (value >> 6));
        out[1] = (char)(unsigned char)(UINT32_C(0x80) | (value & UINT32_C(0x3f)));
        return 2u;
    }
    if (value <= UINT32_C(0xffff)) {
        out[0] = (char)(unsigned char)(UINT32_C(0xe0) | (value >> 12));
        out[1] = (char)(unsigned char)(UINT32_C(0x80) | ((value >> 6) & UINT32_C(0x3f)));
        out[2] = (char)(unsigned char)(UINT32_C(0x80) | (value & UINT32_C(0x3f)));
        return 3u;
    }
    out[0] = (char)(unsigned char)(UINT32_C(0xf0) | (value >> 18));
    out[1] = (char)(unsigned char)(UINT32_C(0x80) | ((value >> 12) & UINT32_C(0x3f)));
    out[2] = (char)(unsigned char)(UINT32_C(0x80) | ((value >> 6) & UINT32_C(0x3f)));
    out[3] = (char)(unsigned char)(UINT32_C(0x80) | (value & UINT32_C(0x3f)));
    return 4u;
}

static int xml_entity_value(const char *text, size_t size, uint32_t *out) {
    size_t index;
    uint32_t value = 0u;
    unsigned base = 10u;

    if (text == NULL || out == NULL || size == 0u) return 0;
    if (size == 2u && memcmp(text, "lt", 2u) == 0) {
        *out = (uint32_t)'<';
        return 1;
    }
    if (size == 2u && memcmp(text, "gt", 2u) == 0) {
        *out = (uint32_t)'>';
        return 1;
    }
    if (size == 3u && memcmp(text, "amp", 3u) == 0) {
        *out = (uint32_t)'&';
        return 1;
    }
    if (size == 4u && memcmp(text, "quot", 4u) == 0) {
        *out = (uint32_t)'"';
        return 1;
    }
    if (size == 4u && memcmp(text, "apos", 4u) == 0) {
        *out = (uint32_t)'\'';
        return 1;
    }
    if (text[0] != '#' || size == 1u) return 0;

    index = 1u;
    if (index < size && (text[index] == 'x' || text[index] == 'X')) {
        base = 16u;
        ++index;
    }
    if (index == size) return 0;

    for (; index < size; ++index) {
        unsigned digit;
        unsigned char ch = (unsigned char)text[index];
        if (ch >= '0' && ch <= '9')
            digit = (unsigned)(ch - '0');
        else if (base == 16u && ch >= 'a' && ch <= 'f')
            digit = 10u + (unsigned)(ch - 'a');
        else if (base == 16u && ch >= 'A' && ch <= 'F')
            digit = 10u + (unsigned)(ch - 'A');
        else
            return 0;
        if (digit >= base || value > (UINT32_C(0x10ffff) - digit) / base)
            return 0;
        value = value * base + digit;
    }
    if (!xml_entity_scalar_valid(value)) return 0;
    *out = value;
    return 1;
}

static int xml_dump_view(xml_string_view view, int decode_entities,
                         int (*out_fn)(const char *, size_t, void *),
                         void *renderer_data) {
    char chunk[MUSTACHE_XML_DECODE_CHUNK_SIZE];
    size_t chunk_used = 0u;
    const char *cur;
    const char *view_end;
    const char *amp;

    if (view.size == 0u) return 0;
    if (view.data == NULL) return -1;
    view_end = view.data + view.size;
    if (!decode_entities) {
        return out_fn(view.data, view.size, renderer_data);
    }
    amp = scan_char(view.data, view_end, '&');
    if (amp == NULL) {
        return out_fn(view.data, view.size, renderer_data);
    }

    cur = view.data;
    while (cur < view_end) {
        size_t plain_len = amp != NULL ? (size_t)(amp - cur) : (size_t)(view_end - cur);
        if (plain_len != 0u) {
            if (plain_len > sizeof(chunk) - chunk_used) {
                if (chunk_used != 0u) {
                    int rc = out_fn(chunk, chunk_used, renderer_data);
                    if (rc != 0) return rc;
                    chunk_used = 0u;
                }
                if (plain_len >= sizeof(chunk)) {
                    int rc = out_fn(cur, plain_len, renderer_data);
                    if (rc != 0) return rc;
                } else {
                    memcpy(chunk, cur, plain_len);
                    chunk_used = plain_len;
                }
            } else {
                memcpy(chunk + chunk_used, cur, plain_len);
                chunk_used += plain_len;
            }
        }
        if (amp == NULL) break;

        if (chunk_used + 4u > sizeof(chunk)) {
            int rc = out_fn(chunk, chunk_used, renderer_data);
            if (rc != 0) return rc;
            chunk_used = 0u;
        }

        const char *semi = scan_char(amp + 1, view_end, ';');
        uint32_t scalar = 0u;
        if (semi == NULL ||
            !xml_entity_value(amp + 1, (size_t)(semi - (amp + 1)), &scalar)) {
            return -1;
        }
        chunk_used += xml_utf8_write(scalar, chunk + chunk_used);
        cur = semi + 1;
        amp = cur < view_end ? scan_char(cur, view_end, '&') : NULL;
    }

    if (chunk_used != 0u) {
        return out_fn(chunk, chunk_used, renderer_data);
    }
    return 0;
}

int mustache_xml_provider_init(
    MUSTACHE_XML_PROVIDER *provider, void *xml_node_ptr,
    MUSTACHE_TEMPLATE *(*template_loader)(const char *, size_t, void *),
    void *user_data) {
    if (provider == NULL || xml_node_ptr == NULL) return -1;

    provider->base.dump = xml_dump;
    provider->base.get_root = xml_get_root;
    provider->base.get_child_by_name = xml_get_child_by_name;
    provider->base.get_child_by_index = xml_get_child_by_index;
    provider->base.get_partial = xml_get_partial;
    provider->base.is_lambda = NULL;
    provider->base.call_lambda = NULL;
    provider->root_node = xml_node_ptr;
    provider->template_loader = template_loader;
    provider->user_data = user_data;
    provider->allocated_lists = NULL;
    provider->list_count = 0u;
    provider->list_capacity = 0u;
    return 0;
}

void mustache_xml_provider_free(MUSTACHE_XML_PROVIDER *provider) {
    size_t index;
    if (provider == NULL) return;
    for (index = 0u; index < provider->list_count; ++index) {
        SURROGATE_LIST *list = (SURROGATE_LIST *)provider->allocated_lists[index];
        if (list != NULL) {
            free(list->items);
            free(list);
        }
    }
    free(provider->allocated_lists);
    provider->allocated_lists = NULL;
    provider->list_count = 0u;
    provider->list_capacity = 0u;
}

int mustache_xml_provider_status(const MUSTACHE_XML_PROVIDER *provider) {
    return provider == NULL || xml_provider_failed(provider) ? -1 : 0;
}

static int xml_provider_failed(const MUSTACHE_XML_PROVIDER *provider) {
    return provider != NULL &&
           provider->list_capacity == MUSTACHE_XML_PROVIDER_ERROR_CAPACITY;
}

static const SURROGATE_LIST *as_surrogate(const MUSTACHE_XML_PROVIDER *provider,
                                          const void *node) {
    size_t index;
    if (provider == NULL || node == NULL || provider->allocated_lists == NULL)
        return NULL;
    for (index = 0u; index < provider->list_count; ++index) {
        if (provider->allocated_lists[index] == node)
            return (const SURROGATE_LIST *)node;
    }
    return NULL;
}

static SURROGATE_LIST *find_surrogate(const MUSTACHE_XML_PROVIDER *provider,
                                      const void *parent_node,
                                      const char *name, size_t size) {
    size_t index;
    if (provider == NULL || parent_node == NULL || name == NULL ||
        provider->allocated_lists == NULL)
        return NULL;
    for (index = 0u; index < provider->list_count; ++index) {
        SURROGATE_LIST *list = (SURROGATE_LIST *)provider->allocated_lists[index];
        if (list != NULL && list->parent_node == parent_node && list->count > 0u &&
            xml_view_eq(xml_node_qualified_name(xml_node_from_raw(list->items[0])),
                        name, size)) {
            return list;
        }
    }
    return NULL;
}

static SURROGATE_LIST *add_surrogate(MUSTACHE_XML_PROVIDER *provider,
                                     const void *parent_node, size_t count) {
    size_t new_capacity;
    void **new_lists;
    SURROGATE_LIST *list;

    if (provider == NULL || count == 0u || xml_provider_failed(provider)) return NULL;
    if (provider->list_count >= provider->list_capacity) {
        if (provider->list_capacity == 0u) {
            new_capacity = 8u;
        } else {
            if (provider->list_capacity > SIZE_MAX / 2u) goto allocation_failed;
            new_capacity = provider->list_capacity * 2u;
        }
        if (new_capacity > SIZE_MAX / sizeof(void *)) goto allocation_failed;
        new_lists = (void **)realloc(provider->allocated_lists,
                                     new_capacity * sizeof(void *));
        if (new_lists == NULL) goto allocation_failed;
        provider->allocated_lists = new_lists;
        provider->list_capacity = new_capacity;
    }
    if (count > SIZE_MAX / sizeof(void *)) goto allocation_failed;
    list = (SURROGATE_LIST *)malloc(sizeof(*list));
    if (list == NULL) goto allocation_failed;
    list->items = (void **)malloc(count * sizeof(void *));
    if (list->items == NULL) {
        free(list);
        goto allocation_failed;
    }
    list->parent_node = parent_node;
    list->count = count;
    provider->allocated_lists[provider->list_count++] = list;
    return list;

allocation_failed:
    if (provider != NULL) {
        provider->list_capacity = MUSTACHE_XML_PROVIDER_ERROR_CAPACITY;
    }
    return NULL;
}

static int xml_dump(void *raw_node,
                    int (*out_fn)(const char *, size_t, void *),
                    void *renderer_data, void *provider_data) {
    const MUSTACHE_XML_PROVIDER *provider = (const MUSTACHE_XML_PROVIDER *)provider_data;
    xml_node node;
    xml_node_kind type;
    size_t child_count;
    size_t index;
    int result;

    if (out_fn == NULL || xml_provider_failed(provider)) return -1;
    if (raw_node == NULL) return 0;
    if (as_surrogate(provider, raw_node) != NULL)
        return out_fn("[list]", 6u, renderer_data);

    node = xml_node_from_raw(raw_node);
    type = xml_node_type(node);
    if (type == SALTS_XML_ATTRIBUTE) {
        return xml_dump_view(xml_node_text_view(node), 1, out_fn, renderer_data);
    }
    if (type == SALTS_XML_TEXT) {
        return xml_dump_view(xml_node_text_view(node),
                             xml_node_text_has_entity_reference(node),
                             out_fn, renderer_data);
    }
    if (type != SALTS_XML_ELEMENT) return 0;

    child_count = xml_node_child_count(node);
    for (index = 0u; index < child_count; ++index) {
        if (xml_node_type(xml_node_child_at(node, index)) == SALTS_XML_ELEMENT)
            return out_fn("[object]", 8u, renderer_data);
    }
    for (index = 0u; index < child_count; ++index) {
        const xml_node child = xml_node_child_at(node, index);
        if (xml_node_type(child) == SALTS_XML_TEXT) {
            result = xml_dump_view(xml_node_text_view(child),
                                   xml_node_text_has_entity_reference(child),
                                   out_fn, renderer_data);
            if (result != 0) return result;
        }
    }
    return 0;
}

static void *xml_get_root(void *provider_data) {
    MUSTACHE_XML_PROVIDER *provider = (MUSTACHE_XML_PROVIDER *)provider_data;
    return provider != NULL ? (void *)provider->root_node : NULL;
}

static void *xml_get_child_by_name(void *raw_node, const char *name, size_t size,
                                   void *provider_data) {
    MUSTACHE_XML_PROVIDER *provider = (MUSTACHE_XML_PROVIDER *)provider_data;
    SURROGATE_LIST *cached;
    xml_node node;
    xml_node_kind node_type;
    size_t index;
    size_t attr_count;
    size_t child_count;
    size_t match_count = 0u;
    void *first_match = NULL;

    if (raw_node == NULL || name == NULL || xml_provider_failed(provider) ||
        as_surrogate(provider, raw_node) != NULL)
        return NULL;

    node = xml_node_from_raw(raw_node);
    node_type = xml_node_type(node);
    if (node_type != SALTS_XML_ELEMENT && node_type != SALTS_XML_DOCUMENT)
        return NULL;

    attr_count = xml_node_attribute_count(node);
    for (index = 0u; index < attr_count; ++index) {
        const xml_attribute attribute = xml_node_attribute_at(node, index);
        if (xml_view_eq(xml_attribute_qualified_name(attribute), name, size))
            return (void *)attribute.impl;
    }

    cached = find_surrogate(provider, raw_node, name, size);
    if (cached != NULL) return cached;

    child_count = xml_node_child_count(node);
    for (index = 0u; index < child_count; ++index) {
        const xml_node child = xml_node_child_at(node, index);
        if (xml_node_type(child) == SALTS_XML_ELEMENT &&
            xml_view_eq(xml_node_qualified_name(child), name, size)) {
            if (match_count == 0u) first_match = (void *)child.impl;
            ++match_count;
        }
    }
    if (match_count == 1u) {
        return first_match;
    }
    if (match_count > 1u) {
        SURROGATE_LIST *list = add_surrogate(provider, raw_node, match_count);
        size_t match_index = 0u;
        if (list == NULL) return NULL;
        for (index = 0u; index < child_count; ++index) {
            const xml_node child = xml_node_child_at(node, index);
            if (xml_node_type(child) == SALTS_XML_ELEMENT &&
                xml_view_eq(xml_node_qualified_name(child), name, size))
                list->items[match_index++] = (void *)child.impl;
        }
        return list;
    }
    return NULL;
}

static void *xml_get_child_by_index(void *node, unsigned index,
                                    void *provider_data) {
    const MUSTACHE_XML_PROVIDER *provider = (const MUSTACHE_XML_PROVIDER *)provider_data;
    const SURROGATE_LIST *list;
    if (node == NULL || xml_provider_failed(provider)) return NULL;
    list = as_surrogate(provider, node);
    if (list != NULL) {
        return index < list->count ? list->items[index] : NULL;
    }
    return index == 0u ? node : NULL;
}

static MUSTACHE_TEMPLATE *xml_get_partial(const char *name, size_t size,
                                          void *provider_data) {
    MUSTACHE_XML_PROVIDER *provider = (MUSTACHE_XML_PROVIDER *)provider_data;
    return provider != NULL && provider->template_loader != NULL
               ? provider->template_loader(name, size, provider->user_data)
               : NULL;
}

int mustache_render_xml(
    const MUSTACHE_TEMPLATE *templ, void *xml_node_ptr,
    const MUSTACHE_RENDERER *renderer, void *renderer_data,
    MUSTACHE_TEMPLATE *(*template_loader)(const char *, size_t, void *),
    void *user_data) {
    MUSTACHE_XML_PROVIDER provider;
    int result;
    if (mustache_xml_provider_init(&provider, xml_node_ptr, template_loader, user_data) != 0)
        return -1;
    result = mustache_process(templ, renderer, renderer_data, &provider.base, &provider);
    if (mustache_xml_provider_status(&provider) != 0) result = -1;
    mustache_xml_provider_free(&provider);
    return result;
}
