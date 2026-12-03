#include "mustache.h"
#include "memory/buffer.h"
#include "core/tstr.h"
#include <core/scan.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _MSC_VER
  /* MSVC does not understand "inline" when building as pure C (not C++).
   * However it understands "__inline" */
  #ifndef __cplusplus
    #define inline __inline
  #endif
#endif

#define MUSTACHE_DEFAULTOPENER "{{"
#define MUSTACHE_DEFAULTCLOSER "}}"
#define MUSTACHE_MAXOPENERLENGTH 32U
#define MUSTACHE_MAXCLOSERLENGTH 32U

/**********************
 *** Growing Buffer ***
 **********************/

typedef struct MUSTACHE_BUFFER {
  uint8_t *data;
  size_t n;
  size_t alloc;
} MUSTACHE_BUFFER;

typedef struct MUSTACHE_TEMPLATE_IMPL {
  uint32_t magic;
  size_t insns_len;
  size_t source_len;
  const char *source;
  uint8_t insns[1];
} MUSTACHE_TEMPLATE_IMPL;

#define MUSTACHE_TEMPLATE_MAGIC 0x4d555354u /* 'MUST' */

static inline void mustache_buffer_free(MUSTACHE_BUFFER *buf) {
  if (buf) {
    free(buf->data);
    buf->data = NULL;
    buf->n = 0;
    buf->alloc = 0;
  }
}

static int mustache_tstr_append(tstr *s, const char *data, size_t n) {
  if (!s) return -1;
  if (!data && n != 0) return -1;
  if (n == 0) return 0;

  return tstr_append(s, vstr_from_buf(data, n)) ? 0 : -1;
}

static int mustache_buffer_reserve(MUSTACHE_BUFFER *buf, size_t min_alloc) {
  uint8_t *new_data;
  if (!buf) return -1;
  if (min_alloc <= buf->alloc) return 0;
  new_data = (uint8_t *)realloc(buf->data, min_alloc);
  if (new_data == NULL) return -1;
  buf->data = new_data;
  buf->alloc = min_alloc;
  return 0;
}

static int mustache_buffer_insert(MUSTACHE_BUFFER *buf, size_t off, const void *data, size_t n) {
  size_t required;

  if (!buf || off > buf->n || (!data && n != 0)) return -1;
  if (n > SIZE_MAX - buf->n) return -1;
  required = buf->n + n;

  if (required > buf->alloc) {
    size_t new_alloc = required > SIZE_MAX / 2 ? required : (required < 64u ? 64u : required * 2);
    if (mustache_buffer_reserve(buf, new_alloc) != 0) return -1;
  }

  if (off < buf->n && n != 0) {
    memmove(buf->data + off + n, buf->data + off, buf->n - off);
  }

  if (n != 0) memcpy(buf->data + off, data, n);
  buf->n += n;
  return 0;
}

static inline int mustache_buffer_append(MUSTACHE_BUFFER *buf, const void *data, size_t n) {
  return mustache_buffer_insert(buf, buf->n, data, n);
}

static int mustache_buffer_insert_num(MUSTACHE_BUFFER *buf, size_t off, uint64_t num) {
  uint8_t tmp[16];
  size_t n = 0;

  tmp[15 - n++] = (uint8_t)(num & 0x7fu);

  while (1) {
    num >>= 7;
    if (num == 0) break;
    tmp[15 - n++] = (uint8_t)(0x80u | (num & 0x7fu));
  }

  return mustache_buffer_insert(buf, off, tmp + 16 - n, n);
}

static inline int mustache_buffer_append_num(MUSTACHE_BUFFER *buf, uint64_t num) {
  return mustache_buffer_insert_num(buf, buf->n, num);
}

static int mustache_buffer_append_u64(MUSTACHE_BUFFER *buf, uint64_t num) {
  return mustache_buffer_insert(buf, buf->n, &num, sizeof(uint64_t));
}

static int mustache_buffer_write_u64(MUSTACHE_BUFFER *buf, size_t off, uint64_t num) {
  if (!buf || off > buf->n || buf->n - off < sizeof(uint64_t)) return -1;
  memcpy(buf->data + off, &num, sizeof(uint64_t));
  return 0;
}

static int mustache_decode_num(const uint8_t *data, size_t data_len, size_t off, size_t *p_off,
                               uint64_t *p_num) {
  uint64_t num = 0;
  unsigned groups = 0;

  while (off < data_len && data[off] >= 0x80u) {
    if (groups >= 10u || (num >> 57) != 0) return -1;
    num = (num | (uint64_t)(data[off++] & 0x7fu)) << 7;
    groups++;
  }

  if (off >= data_len) return -1;
  num |= (uint64_t)data[off++];
  *p_off = off;
  *p_num = num;
  return 0;
}

static int mustache_decode_size(const uint8_t *data, size_t data_len, size_t off, size_t *p_off,
                                size_t *p_size) {
  uint64_t num = 0;
  if (mustache_decode_num(data, data_len, off, p_off, &num) != 0) return -1;
#if SIZE_MAX < UINT64_MAX
  if (num > (uint64_t)SIZE_MAX) return -1;
#endif
  *p_size = (size_t)num;
  return 0;
}

static size_t mustache_num_size(uint64_t num) {
  size_t n = 1;
  while (num >>= 7)
    n++;
  return n;
}

static int mustache_decode_u64(const uint8_t *data, size_t data_len, size_t off, size_t *p_off,
                               uint64_t *p_num) {
  uint64_t num = 0;
  if (off > data_len || data_len - off < sizeof(uint64_t)) return -1;
  memcpy(&num, data + off, sizeof(uint64_t));
  *p_off = off + sizeof(uint64_t);
  *p_num = num;
  return 0;
}

/****************************
 *** Stack Implementation ***
 ****************************/

typedef MUSTACHE_BUFFER MUSTACHE_STACK;

static inline void mustache_stack_free(MUSTACHE_STACK *stack) { mustache_buffer_free(stack); }

static inline int mustache_stack_is_empty(const MUSTACHE_STACK *stack) { return (stack->n == 0); }

static inline int mustache_stack_push(MUSTACHE_STACK *stack, uintptr_t item) {
  return mustache_buffer_append(stack, &item, sizeof(uintptr_t));
}

static inline uintptr_t mustache_stack_peek(const MUSTACHE_STACK *stack) {
  uintptr_t item = 0;
  memcpy(&item, stack->data + (stack->n - sizeof(uintptr_t)), sizeof(uintptr_t));
  return item;
}

static inline uintptr_t mustache_stack_pop(MUSTACHE_STACK *stack) {
  uintptr_t item = mustache_stack_peek(stack);
  stack->n -= sizeof(uintptr_t);
  return item;
}

/***************************
 *** Parsing & Compiling ***
 ***************************/

#define MUSTACHE_ISANYOF2(ch, ch1, ch2) ((ch) == (ch1) || (ch) == (ch2))
#define MUSTACHE_ISANYOF4(ch, ch1, ch2, ch3, ch4)                                                  \
  ((ch) == (ch1) || (ch) == (ch2) || (ch) == (ch3) || (ch) == (ch4))

#define MUSTACHE_ISWHITESPACE(ch) MUSTACHE_ISANYOF4((ch), ' ', '\t', '\v', '\f')
#define MUSTACHE_ISNEWLINE(ch) MUSTACHE_ISANYOF2((ch), '\r', '\n')

/* Keep in sync with MUSTACHE_ERR_xxx constants. */
static const char *mustache_err_messages[] = {
    "Success.",
    "Tag opener has no closer.",
    "Tag closer has no opener.",
    "Tag closer is incompatible with its opener.",
    "Tag has no name.",
    "Tag name is invalid.",
    "Section-opening tag has no closer.",
    "Section-closing tag has no opener.",
    "Name of section-closing tag does not match corresponding section-opening tag.",
    "The section-opening is located here.",
    "Invalid specification of delimiters."};

typedef enum MUSTACHE_TAGTYPE {
  MUSTACHE_TAGTYPE_NONE = 0,
  MUSTACHE_TAGTYPE_DELIM,          /* {{=@ @=}} */
  MUSTACHE_TAGTYPE_COMMENT,        /* {{! comment }} */
  MUSTACHE_TAGTYPE_VAR,            /* {{ var }} */
  MUSTACHE_TAGTYPE_VERBATIMVAR,    /* {{{ var }}} */
  MUSTACHE_TAGTYPE_VERBATIMVAR2,   /* {{& var }} */
  MUSTACHE_TAGTYPE_OPENSECTION,    /* {{# section }} */
  MUSTACHE_TAGTYPE_OPENSECTIONINV, /* {{^ section }} */
  MUSTACHE_TAGTYPE_CLOSESECTION,   /* {{/ section }} */
  MUSTACHE_TAGTYPE_CLOSESECTIONINV,
  MUSTACHE_TAGTYPE_PARTIAL, /* {{> partial }} */
  MUSTACHE_TAGTYPE_INDENT   /* for internal purposes. */
} MUSTACHE_TAGTYPE;

typedef struct MUSTACHE_TAGINFO {
  MUSTACHE_TAGTYPE type;
  size_t line;
  size_t col;
  size_t beg;
  size_t end;
  size_t name_beg;
  size_t name_end;
  int is_standalone;
  size_t opener_len;
  size_t closer_len;
  char opener[MUSTACHE_MAXOPENERLENGTH];
  char closer[MUSTACHE_MAXCLOSERLENGTH];
} MUSTACHE_TAGINFO;

static void mustache_parse_error(int err_code, const char *msg, unsigned line, unsigned column,
                                 void *parser_data) {
  (void)err_code;
  (void)msg;
  (void)line;
  (void)column;
  (void)parser_data;
}

static int mustache_is_std_closer(const char *closer, size_t closer_len) {
  size_t off;

  for (off = 0; off < closer_len; off++) {
    if (closer[off] != '}') return 0;
  }

  return 1;
}

static int mustache_validate_tagname(const char *tagname, size_t size) {
  size_t off;

  if (size == 0) return -1;
  if (size == 1 && tagname[0] == '.') return 0;

  /* Verify there is no whitespace and that '.' is used only as a delimiter
   * of non-empty tokens. */
  if (tagname[0] == '.' || tagname[size - 1] == '.') return -1;
  for (off = 0; off < size; off++) {
    if (MUSTACHE_ISWHITESPACE(tagname[off]) || MUSTACHE_ISNEWLINE(tagname[off])) return -1;
    if (tagname[off] == '.' && off + 1 < size && tagname[off + 1] == '.') return -1;
  }

  return 0;
}

static int mustache_validate_sections(const char *templ_data, MUSTACHE_BUFFER *tags_buffer,
                                      const MUSTACHE_PARSER *parser, void *parser_data) {
  MUSTACHE_TAGINFO *tags = (MUSTACHE_TAGINFO *)tags_buffer->data;
  size_t n_tags = tags_buffer->n / sizeof(MUSTACHE_TAGINFO);
  size_t i;
  MUSTACHE_STACK section_stack = {0};
  MUSTACHE_TAGINFO *opener;
  int n_errors = 0;
  int ret = -1;

  for (i = 0; i < n_tags; i++) {
    switch (tags[i].type) {
    case MUSTACHE_TAGTYPE_OPENSECTION:
    case MUSTACHE_TAGTYPE_OPENSECTIONINV:
      if (mustache_stack_push(&section_stack, (uintptr_t)&tags[i]) != 0) goto err;
      break;

    case MUSTACHE_TAGTYPE_CLOSESECTION:
    case MUSTACHE_TAGTYPE_CLOSESECTIONINV:
      if (mustache_stack_is_empty(&section_stack)) {
        parser->parse_error(MUSTACHE_ERR_DANGLINGSECTIONCLOSER,
                            mustache_err_messages[MUSTACHE_ERR_DANGLINGSECTIONCLOSER],
                            (unsigned)tags[i].line, (unsigned)tags[i].col, parser_data);
        n_errors++;
      } else {
        size_t opener_name_len;
        size_t closer_name_len;
        opener = (MUSTACHE_TAGINFO *)mustache_stack_pop(&section_stack);
        opener_name_len = opener->name_end - opener->name_beg;
        closer_name_len = tags[i].name_end - tags[i].name_beg;

        if (opener_name_len != closer_name_len ||
            (opener_name_len != 0 &&
             memcmp(templ_data + opener->name_beg, templ_data + tags[i].name_beg,
                    opener_name_len) != 0)) {
          parser->parse_error(MUSTACHE_ERR_SECTIONNAMEMISMATCH,
                              mustache_err_messages[MUSTACHE_ERR_SECTIONNAMEMISMATCH],
                              (unsigned)tags[i].line, (unsigned)tags[i].col, parser_data);
          parser->parse_error(MUSTACHE_ERR_SECTIONOPENERHERE,
                              mustache_err_messages[MUSTACHE_ERR_SECTIONOPENERHERE],
                              (unsigned)opener->line, (unsigned)opener->col, parser_data);
          n_errors++;
        }

        if (opener->type == MUSTACHE_TAGTYPE_OPENSECTIONINV)
          tags[i].type = MUSTACHE_TAGTYPE_CLOSESECTIONINV;
      }
      break;

    default:
      break;
    }
  }

  while (!mustache_stack_is_empty(&section_stack)) {
    opener = (MUSTACHE_TAGINFO *)mustache_stack_pop(&section_stack);

    parser->parse_error(MUSTACHE_ERR_DANGLINGSECTIONOPENER,
                        mustache_err_messages[MUSTACHE_ERR_DANGLINGSECTIONOPENER],
                        (unsigned)opener->line, (unsigned)opener->col, parser_data);
    n_errors++;
  }

  if (n_errors == 0) ret = 0;

err:
  mustache_stack_free(&section_stack);
  return ret;
}

static int mustache_parse_delimiters(const char *delim_spec, size_t size, char *opener,
                                     size_t *p_opener_len, char *closer, size_t *p_closer_len) {
  const char *spec_end;
  size_t opener_beg = 0;
  size_t opener_end;
  size_t closer_beg;
  size_t closer_end;

  if (!delim_spec || size == 0) return -1;
  spec_end = delim_spec + size;

  /* Reject any newline anywhere in delimiter specification using SIMD scan. */
  if (scan_to_any2(delim_spec, spec_end, '\r', '\n') != spec_end) return -1;

  opener_end = (size_t)(scan_to_any5(delim_spec, spec_end, ' ', '\t', '\v', '\f', '=') -
                        delim_spec);
  if (opener_end < size && delim_spec[opener_end] == '=') return -1;
  if (opener_end <= opener_beg || opener_end - opener_beg > MUSTACHE_MAXOPENERLENGTH) return -1;

  closer_beg = opener_end;
  while (closer_beg < size && MUSTACHE_ISWHITESPACE(delim_spec[closer_beg]))
    closer_beg++;
  if (closer_beg <= opener_end) return -1;

  closer_end = (size_t)(scan_to_any5(delim_spec + closer_beg, spec_end,
                                     ' ', '\t', '\v', '\f', '=') -
                        delim_spec);
  if (closer_end <= closer_beg || closer_end - closer_beg > MUSTACHE_MAXCLOSERLENGTH) return -1;
  if (closer_end != size) return -1;

  memcpy(opener, delim_spec + opener_beg, opener_end - opener_beg);
  *p_opener_len = opener_end - opener_beg;
  memcpy(closer, delim_spec + closer_beg, closer_end - closer_beg);
  *p_closer_len = closer_end - closer_beg;
  return 0;
}

static int mustache_parse(const char *templ_data, size_t templ_size, const MUSTACHE_PARSER *parser,
                          void *parser_data, const char *init_opener, size_t init_opener_len,
                          const char *init_closer, size_t init_closer_len,
                          MUSTACHE_TAGINFO **p_tags) {
  int n_errors = 0;
  char opener[MUSTACHE_MAXOPENERLENGTH];
  char closer[MUSTACHE_MAXCLOSERLENGTH];
  size_t opener_len = init_opener_len;
  size_t closer_len = init_closer_len;
  size_t off = 0;
  size_t line = 1;
  size_t col = 1;
  MUSTACHE_TAGINFO current_tag = {0};
  MUSTACHE_BUFFER tags = {0};

  if (!init_opener || init_opener_len == 0 || init_opener_len > MUSTACHE_MAXOPENERLENGTH ||
      !init_closer || init_closer_len == 0 || init_closer_len > MUSTACHE_MAXCLOSERLENGTH) {
    *p_tags = NULL;
    return -1;
  }
  memcpy(opener, init_opener, init_opener_len);
  memcpy(closer, init_closer, init_closer_len);

  /* Pre-allocate tag table proportional to template size to avoid repeated reallocs. */
  {
    size_t est_tags = (templ_size / 32u) + 8u;
    if (est_tags <= SIZE_MAX / sizeof(MUSTACHE_TAGINFO)) {
      (void)mustache_buffer_reserve(&tags, est_tags * sizeof(MUSTACHE_TAGINFO));
    }
  }

  /* If this template will ever be used as a partial, it may inherit an
   * extra indentation from parent template, so we mark every line beginning
   * with the dummy tag for further processing in mustache_compile(). */
  if (off < templ_size) {
    current_tag.type = MUSTACHE_TAGTYPE_INDENT;
    current_tag.beg = off;
    current_tag.end = off;
    if (mustache_buffer_append(&tags, &current_tag, sizeof(MUSTACHE_TAGINFO)) != 0) goto err;
  }

  current_tag.type = MUSTACHE_TAGTYPE_NONE;

  while (off < templ_size) {
    /* Fast-forward over ordinary bytes using Salts::Core SIMD-backed byte scans. */
    {
      const char *cur = templ_data + off;
      const char *end = templ_data + templ_size;
      const char *hit;
      if (current_tag.type == MUSTACHE_TAGTYPE_COMMENT) {
        hit = scan_to_any3(cur, end, closer[0], '\r', '\n');
      } else if (opener[0] == closer[0]) {
        hit = scan_to_any3(cur, end, opener[0], '\r', '\n');
      } else {
        hit = scan_to_any4(cur, end, opener[0], closer[0], '\r', '\n');
      }
      if (hit > cur) {
        size_t skip = (size_t)(hit - cur);
        off += skip;
        col += skip;
        if (off >= templ_size) break;
      }
    }

    int is_opener =
        (templ_size - off >= opener_len && memcmp(templ_data + off, opener, opener_len) == 0);
    int is_closer =
        (templ_size - off >= closer_len && memcmp(templ_data + off, closer, closer_len) == 0);
    if (current_tag.type == MUSTACHE_TAGTYPE_COMMENT) {
      /* Comments may contain any text except the closing delimiter. */
      is_opener = 0;
    } else if (is_opener && is_closer) {
      /* Opener and closer may be defined to be the same string.
       * Consider for example "{{=@ @=}}".
       * Determine the real meaning from current parser state:
       */
      if (current_tag.type == MUSTACHE_TAGTYPE_NONE) is_closer = 0;
      else is_opener = 0;
    }

    if (is_opener) {
      /* Handle tag opener "{{" */
      if (current_tag.type != MUSTACHE_TAGTYPE_NONE) {
        parser->parse_error(MUSTACHE_ERR_DANGLINGTAGOPENER,
                            mustache_err_messages[MUSTACHE_ERR_DANGLINGTAGOPENER],
                            (unsigned)current_tag.line, (unsigned)current_tag.col, parser_data);
        n_errors++;
      }

      memset(&current_tag, 0, sizeof(current_tag));
      current_tag.type = MUSTACHE_TAGTYPE_VAR;
      current_tag.line = line;
      current_tag.col = col;
      current_tag.beg = off;
      off += opener_len;

      if (off < templ_size) {
        switch (templ_data[off]) {
        case '=':
          current_tag.type = MUSTACHE_TAGTYPE_DELIM;
          off++;
          break;
        case '!':
          current_tag.type = MUSTACHE_TAGTYPE_COMMENT;
          off++;
          break;
        case '{':
          current_tag.type = MUSTACHE_TAGTYPE_VERBATIMVAR;
          off++;
          break;
        case '&':
          current_tag.type = MUSTACHE_TAGTYPE_VERBATIMVAR2;
          off++;
          break;
        case '#':
          current_tag.type = MUSTACHE_TAGTYPE_OPENSECTION;
          current_tag.opener_len = opener_len;
          memcpy(current_tag.opener, opener, opener_len);
          current_tag.closer_len = closer_len;
          memcpy(current_tag.closer, closer, closer_len);
          off++;
          break;
        case '^':
          current_tag.type = MUSTACHE_TAGTYPE_OPENSECTIONINV;
          off++;
          break;
        case '/':
          current_tag.type = MUSTACHE_TAGTYPE_CLOSESECTION;
          off++;
          break;
        case '>':
          current_tag.type = MUSTACHE_TAGTYPE_PARTIAL;
          off++;
          break;
        default:
          current_tag.type = MUSTACHE_TAGTYPE_VAR;
          break;
        }
      }

      while (off < templ_size && MUSTACHE_ISWHITESPACE(templ_data[off]))
        off++;
      current_tag.name_beg = off;

      col += current_tag.name_beg - current_tag.beg;
    } else if (is_closer && current_tag.type == MUSTACHE_TAGTYPE_NONE) {
      /* Invalid closer. */
      parser->parse_error(MUSTACHE_ERR_DANGLINGTAGCLOSER,
                          mustache_err_messages[MUSTACHE_ERR_DANGLINGTAGCLOSER], (unsigned)line,
                          (unsigned)col, parser_data);
      n_errors++;
      off += closer_len;
      col += closer_len;
    } else if (is_closer) {
      /* Handle tag closer "}}" */
      current_tag.name_end = off;
      off += closer_len;
      col += closer_len;
      if (current_tag.type == MUSTACHE_TAGTYPE_VERBATIMVAR) {
        /* Eat the extra '}'. Note it may be after the found
         * closer (if closer is "}}" or before it for a custom
         * closer. */
        if (current_tag.name_end > current_tag.name_beg &&
            templ_data[current_tag.name_end - 1] == '}') {
          current_tag.name_end--;
        } else if (mustache_is_std_closer(closer, closer_len) && off < templ_size &&
                   templ_data[off] == '}') {
          off++;
          col++;
        } else {
          parser->parse_error(MUSTACHE_ERR_INCOMPATIBLETAGCLOSER,
                              mustache_err_messages[MUSTACHE_ERR_INCOMPATIBLETAGCLOSER],
                              (unsigned)line, (unsigned)col, parser_data);
          n_errors++;
        }
      } else if (current_tag.type == MUSTACHE_TAGTYPE_DELIM) {
        /* Maybe we are not really the closer. Maybe the directive
         * does not change the closer so we are the "new closer" in
         * something like "{{=<something> }}=}}". */
        if ((current_tag.name_end <= current_tag.name_beg ||
             templ_data[current_tag.name_end - 1] != '=') &&
            templ_size - off >= closer_len + 1 && templ_data[off] == '=' &&
            memcmp(templ_data + off + 1, closer, closer_len) == 0) {
          current_tag.name_end += closer_len + 1;
          off += closer_len + 1;
          col += closer_len + 1;
        }

        if (current_tag.name_end <= current_tag.name_beg ||
            templ_data[current_tag.name_end - 1] != '=') {
          parser->parse_error(MUSTACHE_ERR_INCOMPATIBLETAGCLOSER,
                              mustache_err_messages[MUSTACHE_ERR_INCOMPATIBLETAGCLOSER],
                              (unsigned)line, (unsigned)col, parser_data);
          n_errors++;
        } else {
          current_tag.name_end--; /* Consume the closer's '=' */
        }
      }

      current_tag.end = off;

      /* If the tag is standalone, expand it to consume surrounding whitespace
       * and one newline (before or after). */
      if (current_tag.type != MUSTACHE_TAGTYPE_VAR &&
          current_tag.type != MUSTACHE_TAGTYPE_VERBATIMVAR &&
          current_tag.type != MUSTACHE_TAGTYPE_VERBATIMVAR2) {
        size_t tmp_off = current_tag.end;
        while (tmp_off < templ_size && MUSTACHE_ISWHITESPACE(templ_data[tmp_off]))
          tmp_off++;
        if (tmp_off >= templ_size || MUSTACHE_ISNEWLINE(templ_data[tmp_off])) {
          size_t line_start = current_tag.beg;
          while (line_start > 0 && !MUSTACHE_ISNEWLINE(templ_data[line_start - 1]))
            line_start--;
          tmp_off = current_tag.beg;
          while (tmp_off > line_start && MUSTACHE_ISWHITESPACE(templ_data[tmp_off - 1]))
            tmp_off--;
          if (tmp_off == line_start) {
            size_t end_off = current_tag.end;
            current_tag.beg = tmp_off;
            while (end_off < templ_size && MUSTACHE_ISWHITESPACE(templ_data[end_off]))
              end_off++;
            if (end_off < templ_size && templ_data[end_off] == '\r') end_off++;
            if (end_off < templ_size && templ_data[end_off] == '\n') end_off++;
            current_tag.end = end_off;
            current_tag.is_standalone = 1;

            /* Strip the line-beginning INDENT marker for removed standalone lines. */
            if (tags.n >= sizeof(MUSTACHE_TAGINFO)) {
              MUSTACHE_TAGINFO *prev_tag =
                  (MUSTACHE_TAGINFO *)(tags.data + (tags.n - sizeof(MUSTACHE_TAGINFO)));
              if (prev_tag->type == MUSTACHE_TAGTYPE_INDENT && prev_tag->beg == line_start) {
                tags.n -= sizeof(MUSTACHE_TAGINFO);
              }
            }
          }
        }
      }

      while (current_tag.name_end > current_tag.name_beg &&
             MUSTACHE_ISWHITESPACE(templ_data[current_tag.name_end - 1]))
        current_tag.name_end--;

      if (current_tag.type != MUSTACHE_TAGTYPE_COMMENT) {
        if (current_tag.name_end <= current_tag.name_beg) {
          parser->parse_error(MUSTACHE_ERR_NOTAGNAME, mustache_err_messages[MUSTACHE_ERR_NOTAGNAME],
                              (unsigned)current_tag.line, (unsigned)current_tag.col, parser_data);
          n_errors++;
        }
      }

      if (current_tag.type == MUSTACHE_TAGTYPE_DELIM) {
        if (current_tag.name_end <= current_tag.name_beg ||
            mustache_parse_delimiters(templ_data + current_tag.name_beg,
                                      current_tag.name_end - current_tag.name_beg, opener,
                                      &opener_len, closer, &closer_len) != 0) {
          parser->parse_error(MUSTACHE_ERR_INVALIDDELIMITERS,
                              mustache_err_messages[MUSTACHE_ERR_INVALIDDELIMITERS],
                              (unsigned)current_tag.line, (unsigned)current_tag.col, parser_data);
          n_errors++;
        }

        /* From now on, ignore this tag. */
        current_tag.type = MUSTACHE_TAGTYPE_COMMENT;
      }

      if (current_tag.type != MUSTACHE_TAGTYPE_COMMENT) {
        if (current_tag.name_end <= current_tag.name_beg ||
            mustache_validate_tagname(templ_data + current_tag.name_beg,
                                      current_tag.name_end - current_tag.name_beg) != 0) {
          if (current_tag.name_end > current_tag.name_beg) {
            parser->parse_error(MUSTACHE_ERR_INVALIDTAGNAME,
                                mustache_err_messages[MUSTACHE_ERR_INVALIDTAGNAME],
                                (unsigned)current_tag.line, (unsigned)current_tag.col, parser_data);
            n_errors++;
          }
        }
      }

      /* Remember the tag info. */
      if (mustache_buffer_append(&tags, &current_tag, sizeof(MUSTACHE_TAGINFO)) != 0) goto err;

      current_tag.type = MUSTACHE_TAGTYPE_NONE;
    } else if (MUSTACHE_ISNEWLINE(templ_data[off])) {
      /* Handle end of line. */
      if (current_tag.type != MUSTACHE_TAGTYPE_NONE &&
          current_tag.type != MUSTACHE_TAGTYPE_COMMENT) {
        parser->parse_error(MUSTACHE_ERR_DANGLINGTAGOPENER,
                            mustache_err_messages[MUSTACHE_ERR_DANGLINGTAGOPENER],
                            (unsigned)current_tag.line, (unsigned)current_tag.col, parser_data);
        n_errors++;
        current_tag.type = MUSTACHE_TAGTYPE_NONE;
      }

      /* New line may be formed by digraph "\r\n". */
      if (templ_data[off] == '\r') off++;
      if (off < templ_size && templ_data[off] == '\n') off++;

      if (current_tag.type == MUSTACHE_TAGTYPE_NONE && off < templ_size) {
        MUSTACHE_TAGINFO indent_tag = {0};
        indent_tag.type = MUSTACHE_TAGTYPE_INDENT;
        indent_tag.beg = off;
        indent_tag.end = off;
        if (mustache_buffer_append(&tags, &indent_tag, sizeof(MUSTACHE_TAGINFO)) != 0) goto err;
      }

      line++;
      col = 1;
    } else {
      /* Handle any other character. */
      off++;
      col++;
    }
  }

  if (current_tag.type != MUSTACHE_TAGTYPE_NONE) {
    parser->parse_error(MUSTACHE_ERR_DANGLINGTAGOPENER,
                        mustache_err_messages[MUSTACHE_ERR_DANGLINGTAGOPENER],
                        (unsigned)current_tag.line, (unsigned)current_tag.col, parser_data);
    n_errors++;
    current_tag.type = MUSTACHE_TAGTYPE_NONE;
  }

  if (mustache_validate_sections(templ_data, &tags, parser, parser_data) != 0) goto err;

  /* Add an extra dummy tag marking end of the template. */
  memset(&current_tag, 0, sizeof(current_tag));
  current_tag.type = MUSTACHE_TAGTYPE_NONE;
  current_tag.beg = templ_size;
  current_tag.end = templ_size;
  if (mustache_buffer_append(&tags, &current_tag, sizeof(MUSTACHE_TAGINFO)) != 0) goto err;

  /* Success? */
  if (n_errors == 0) {
    *p_tags = (MUSTACHE_TAGINFO *)tags.data;
    return 0;
  }

  /* Error path. */
err:
  mustache_buffer_free(&tags);
  *p_tags = NULL;
  return -1;
}

/* The compiled template is a sequence of following instruction types.
 * The instructions have two types of arguments:
 *  -- NUM: a number encoded with mustache_buffer_[append|insert]_num().
 *  -- STR: a string (always preceded with a NUM denoting its length).
 */

#define MUSTACHE_OP_EXIT 0
#define MUSTACHE_OP_LITERAL 1
#define MUSTACHE_OP_RESOLVE_setjmp 2
#define MUSTACHE_OP_RESOLVE 3
#define MUSTACHE_OP_OUTVERBATIM 4
#define MUSTACHE_OP_OUTESCAPED 5
#define MUSTACHE_OP_ENTER 6
#define MUSTACHE_OP_LEAVE 7
#define MUSTACHE_OP_ENTERINV 8
#define MUSTACHE_OP_PARTIAL 9
#define MUSTACHE_OP_INDENT 10
#define MUSTACHE_OP_LAMBDA 11

typedef struct MUSTACHE_LAMBDA_INFO {
  size_t len_pos;
  size_t start_off;
} MUSTACHE_LAMBDA_INFO;

static int mustache_compile_tagname(MUSTACHE_BUFFER *insns, const char *name, size_t size) {
  const char *end = name + size;
  const char *p;
  size_t n_tokens = 1;
  size_t i;

  if (size == 1 && name[0] == '.') {
    /* Implicit iterator. */
    n_tokens = 0;
  } else {
    p = name;
    while (p < end) {
      const char *dot = scan_to_char(p, end, '.');
      if (dot == end) break;
      n_tokens++;
      p = dot + 1;
    }
  }

  if (mustache_buffer_append_num(insns, n_tokens) != 0) return -1;

  p = name;
  for (i = 0; i < n_tokens; i++) {
    const char *dot = scan_to_char(p, end, '.');
    size_t tok_len = (size_t)(dot - p);

    if (mustache_buffer_append_num(insns, tok_len) != 0) return -1;
    if (mustache_buffer_append(insns, p, tok_len) != 0) return -1;

    p = dot + 1;
  }

  return 0;
}

static MUSTACHE_TEMPLATE *mustache_compile_internal(const char *templ_data, size_t templ_size,
                                                    const MUSTACHE_PARSER *parser,
                                                    void *parser_data, unsigned flags,
                                                    const char *init_opener, size_t init_opener_len,
                                                    const char *init_closer,
                                                    size_t init_closer_len) {
  static const MUSTACHE_PARSER default_parser = {mustache_parse_error};
  MUSTACHE_TAGINFO *tags = NULL;
  size_t off;
  size_t jmp_pos;
  MUSTACHE_TAGINFO *tag;
  MUSTACHE_BUFFER insns = {0};
  MUSTACHE_STACK jmp_pos_stack = {0};
  MUSTACHE_STACK lambda_stack = {0};
  int done = 0;
  int success = 0;
  size_t indent_len;
  MUSTACHE_LAMBDA_INFO lambda_info = {0};

  if (flags != 0 || (!templ_data && templ_size != 0) || (parser && !parser->parse_error)) {
    return NULL;
  }
  if (parser == NULL) parser = &default_parser;

  if (mustache_parse(templ_data, templ_size, parser, parser_data, init_opener, init_opener_len,
                     init_closer, init_closer_len, &tags) != 0) {
    goto err;
  }

  if (templ_size <= SIZE_MAX - 128u) {
    (void)mustache_buffer_reserve(&insns, templ_size + 128u);
  }

  /* Build the template */
#define APPEND(data, n)                                                                            \
  do {                                                                                             \
    if (mustache_buffer_append(&insns, (data), (n)) != 0) goto err;                                \
  } while (0)

#define APPEND_NUM(num)                                                                            \
  do {                                                                                             \
    if (mustache_buffer_append_num(&insns, (uint64_t)(num)) != 0) goto err;                        \
  } while (0)

#define APPEND_TAGNAME(tag_ptr)                                                                    \
  do {                                                                                             \
    if (mustache_compile_tagname(&insns, templ_data + (tag_ptr)->name_beg,                         \
                                 (tag_ptr)->name_end - (tag_ptr)->name_beg) != 0)                  \
      goto err;                                                                                    \
  } while (0)

#define INSERT_NUM(pos, num)                                                                       \
  do {                                                                                             \
    if (mustache_buffer_insert_num(&insns, (pos), (uint64_t)(num)) != 0) goto err;                 \
  } while (0)

#define PUSH_JMP_POS()                                                                             \
  do {                                                                                             \
    if (mustache_stack_push(&jmp_pos_stack, (uintptr_t)insns.n) != 0) goto err;                    \
  } while (0)

#define POP_JMP_POS() ((size_t)mustache_stack_pop(&jmp_pos_stack))

#define PUSH_LAMBDA_INFO(info)                                                                     \
  do {                                                                                             \
    if (mustache_buffer_append(&lambda_stack, &(info), sizeof(MUSTACHE_LAMBDA_INFO)) != 0)         \
      goto err;                                                                                    \
  } while (0)

  off = 0;
  tag = &tags[0];
  while (1) {
    if (off < tag->beg) {
      /* Handle literal text before the next tag. */
      APPEND_NUM(MUSTACHE_OP_LITERAL);
      APPEND_NUM(tag->beg - off);
      APPEND(templ_data + off, tag->beg - off);
      off = tag->beg;
    }

    switch (tag->type) {
    case MUSTACHE_TAGTYPE_VAR:
    case MUSTACHE_TAGTYPE_VERBATIMVAR:
    case MUSTACHE_TAGTYPE_VERBATIMVAR2:
      APPEND_NUM(MUSTACHE_OP_RESOLVE);
      APPEND_TAGNAME(tag);
      APPEND_NUM((tag->type == MUSTACHE_TAGTYPE_VAR) ? MUSTACHE_OP_OUTESCAPED
                                                     : MUSTACHE_OP_OUTVERBATIM);
      break;

    case MUSTACHE_TAGTYPE_OPENSECTION:
      APPEND_NUM(MUSTACHE_OP_RESOLVE_setjmp);
      PUSH_JMP_POS();
      APPEND_TAGNAME(tag);
      APPEND_NUM(MUSTACHE_OP_LAMBDA);
      APPEND_NUM(tag->opener_len);
      APPEND(tag->opener, tag->opener_len);
      APPEND_NUM(tag->closer_len);
      APPEND(tag->closer, tag->closer_len);
      if (mustache_buffer_append_u64(&insns, (uint64_t)tag->end) != 0) goto err;
      lambda_info.len_pos = insns.n;
      lambda_info.start_off = tag->end;
      if (mustache_buffer_append_u64(&insns, 0) != 0) goto err;
      PUSH_LAMBDA_INFO(lambda_info);
      APPEND_NUM(MUSTACHE_OP_ENTER);
      PUSH_JMP_POS();
      break;

    case MUSTACHE_TAGTYPE_CLOSESECTION:
      APPEND_NUM(MUSTACHE_OP_LEAVE);
      jmp_pos = POP_JMP_POS();
      APPEND_NUM(insns.n - jmp_pos);
      jmp_pos = POP_JMP_POS();
      if (lambda_stack.n < sizeof(MUSTACHE_LAMBDA_INFO)) goto err;
      memcpy(&lambda_info, lambda_stack.data + (lambda_stack.n - sizeof(MUSTACHE_LAMBDA_INFO)),
             sizeof(MUSTACHE_LAMBDA_INFO));
      lambda_stack.n -= sizeof(MUSTACHE_LAMBDA_INFO);
      {
        size_t jump_length = insns.n - jmp_pos;
        size_t insert_size = mustache_num_size((uint64_t)jump_length);
        INSERT_NUM(jmp_pos, jump_length);
        if (jmp_pos <= lambda_info.len_pos) lambda_info.len_pos += insert_size;
      }
      if (tag->beg < lambda_info.start_off ||
          mustache_buffer_write_u64(&insns, lambda_info.len_pos,
                                    (uint64_t)(tag->beg - lambda_info.start_off)) != 0) {
        goto err;
      }
      break;

    case MUSTACHE_TAGTYPE_OPENSECTIONINV:
      APPEND_NUM(MUSTACHE_OP_RESOLVE_setjmp);
      PUSH_JMP_POS();
      APPEND_TAGNAME(tag);
      APPEND_NUM(MUSTACHE_OP_ENTERINV);
      break;

    case MUSTACHE_TAGTYPE_CLOSESECTIONINV:
      jmp_pos = POP_JMP_POS();
      INSERT_NUM(jmp_pos, insns.n - jmp_pos);
      break;

    case MUSTACHE_TAGTYPE_PARTIAL:
      APPEND_NUM(MUSTACHE_OP_PARTIAL);
      APPEND_NUM(tag->name_end - tag->name_beg);
      APPEND(templ_data + tag->name_beg, tag->name_end - tag->name_beg);
      APPEND_NUM(tag->is_standalone ? 1u : 0u);
      indent_len = 0;
      if (tag->is_standalone) {
        while (tag->beg + indent_len < templ_size &&
               MUSTACHE_ISWHITESPACE(templ_data[tag->beg + indent_len]))
          indent_len++;
      }
      APPEND_NUM(indent_len);
      APPEND(templ_data + tag->beg, indent_len);
      break;

    case MUSTACHE_TAGTYPE_INDENT:
      APPEND_NUM(MUSTACHE_OP_INDENT);
      break;

    case MUSTACHE_TAGTYPE_NONE:
      APPEND_NUM(MUSTACHE_OP_EXIT);
      done = 1;
      break;

    default:
      break;
    }

    if (done) break;

    off = tag->end;
    tag++;
  }

#undef APPEND
#undef APPEND_NUM
#undef APPEND_TAGNAME
#undef INSERT_NUM
#undef PUSH_JMP_POS
#undef POP_JMP_POS
#undef PUSH_LAMBDA_INFO

  success = 1;

err:
  free(tags);
  mustache_buffer_free(&jmp_pos_stack);
  mustache_buffer_free(&lambda_stack);
  if (success) {
    size_t total;
    MUSTACHE_TEMPLATE_IMPL *templ;
    if (insns.n > SIZE_MAX - sizeof(MUSTACHE_TEMPLATE_IMPL) - 1 ||
        templ_size > SIZE_MAX - sizeof(MUSTACHE_TEMPLATE_IMPL) - insns.n - 1) {
      mustache_buffer_free(&insns);
      return NULL;
    }
    total = sizeof(MUSTACHE_TEMPLATE_IMPL) + insns.n + templ_size + 1;
    templ = (MUSTACHE_TEMPLATE_IMPL *)malloc(total);
    if (!templ) {
      mustache_buffer_free(&insns);
      return NULL;
    }
    templ->magic = MUSTACHE_TEMPLATE_MAGIC;
    templ->insns_len = insns.n;
    templ->source_len = templ_size;
    templ->source = (const char *)(templ->insns + insns.n);
    if (insns.n != 0) memcpy(templ->insns, insns.data, insns.n);
    if (templ_size != 0) memcpy((char *)templ->source, templ_data, templ_size);
    ((char *)templ->source)[templ_size] = '\0';
    mustache_buffer_free(&insns);
    return (MUSTACHE_TEMPLATE *)templ;
  }

  mustache_buffer_free(&insns);
  return NULL;
}

MUSTACHE_TEMPLATE *mustache_compile(const char *templ_data, size_t templ_size,
                                    const MUSTACHE_PARSER *parser, void *parser_data,
                                    unsigned flags) {
  return mustache_compile_internal(templ_data, templ_size, parser, parser_data, flags,
                                   MUSTACHE_DEFAULTOPENER, sizeof(MUSTACHE_DEFAULTOPENER) - 1u,
                                   MUSTACHE_DEFAULTCLOSER, sizeof(MUSTACHE_DEFAULTCLOSER) - 1u);
}

MUSTACHE_TEMPLATE *mustache_compile_v(vstr templ, const MUSTACHE_PARSER *parser, void *parser_data,
                                      unsigned flags) {
  return mustache_compile(templ.data, templ.len, parser, parser_data, flags);
}

void mustache_release(MUSTACHE_TEMPLATE *t) {
  if (t == NULL) return;

  free(t);
}

/**********************************
 *** Applying Compiled Template ***
 **********************************/

static int mustache_process_impl(const MUSTACHE_TEMPLATE *t, const MUSTACHE_RENDERER *renderer,
                                 void *renderer_data, const MUSTACHE_DATAPROVIDER *provider,
                                 void *provider_data, const MUSTACHE_STACK *parent_node_stack,
                                 unsigned render_depth, unsigned max_render_depth) {
  if (!t || !renderer || !renderer->out_verbatim || !renderer->out_escaped || !provider ||
       !provider->dump || !provider->get_root || !provider->get_child_by_name ||
       !provider->get_child_by_index || render_depth > max_render_depth) {
    return -1;
  }

  const MUSTACHE_TEMPLATE_IMPL *tpl = (const MUSTACHE_TEMPLATE_IMPL *)t;
  if (tpl->magic != MUSTACHE_TEMPLATE_MAGIC) {
    return -1;
  }

  const uint8_t *insns = tpl->insns;
  size_t insns_len = tpl->insns_len;
  const char *source = tpl->source;
  size_t source_len = tpl->source_len;
  size_t reg_pc = 0;      /* Program counter register. */
  size_t reg_jmpaddr = 0; /* Jump target address register. */
  void *reg_node = NULL;  /* Working node register. */
  int done = 0;
  MUSTACHE_STACK node_stack = {0};
  MUSTACHE_STACK index_stack = {0};
  MUSTACHE_STACK partial_stack = {0};
  MUSTACHE_BUFFER indent_buffer = {0};
  size_t indent_base = 0;
  unsigned partial_depth = 0;
  int ret = -1;

#define PUSH_NODE()                                                                                \
  do {                                                                                             \
    if (mustache_stack_push(&node_stack, (uintptr_t)reg_node) != 0) goto err;                      \
  } while (0)

#define POP_NODE() ((void *)mustache_stack_pop(&node_stack))

#define PEEK_NODE() ((void *)mustache_stack_peek(&node_stack))

#define PUSH_INDEX(index)                                                                          \
  do {                                                                                             \
    if (mustache_stack_push(&index_stack, (uintptr_t)(index)) != 0) goto err;                      \
  } while (0)

#define POP_INDEX() ((unsigned)mustache_stack_pop(&index_stack))

  if (parent_node_stack != NULL) {
    if (mustache_buffer_append(&node_stack, parent_node_stack->data, parent_node_stack->n) != 0)
      goto err;
  } else {
    reg_node = provider->get_root(provider_data);
    PUSH_NODE();
  }

  while (!done) {
    uint64_t raw_opcode = 0;
    unsigned opcode;
    if (mustache_decode_num(insns, insns_len, reg_pc, &reg_pc, &raw_opcode) != 0) goto err;
    opcode = (unsigned)raw_opcode;

    switch (opcode) {
    case MUSTACHE_OP_LITERAL: {
      size_t n = 0;
      if (mustache_decode_size(insns, insns_len, reg_pc, &reg_pc, &n) != 0 ||
          n > insns_len - reg_pc) {
        goto err;
      }
      if (renderer->out_verbatim((const char *)(insns + reg_pc), n, renderer_data) != 0) goto err;
      reg_pc += n;
      break;
    }

    case MUSTACHE_OP_RESOLVE_setjmp: {
      size_t jmp_len = 0;
      if (mustache_decode_size(insns, insns_len, reg_pc, &reg_pc, &jmp_len) != 0 ||
          jmp_len > insns_len - reg_pc) {
        goto err;
      }
      reg_jmpaddr = reg_pc + jmp_len;
    }
      /* fall through */

    case MUSTACHE_OP_RESOLVE: {
      size_t n_names = 0;
      size_t i;
      if (mustache_decode_size(insns, insns_len, reg_pc, &reg_pc, &n_names) != 0) goto err;

      if (n_names == 0) {
        /* Implicit iterator. */
        if (mustache_stack_is_empty(&node_stack)) goto err;
        reg_node = PEEK_NODE();
        break;
      }

      for (i = 0; i < n_names; i++) {
        size_t name_len = 0;
        const char *name;
        if (mustache_decode_size(insns, insns_len, reg_pc, &reg_pc, &name_len) != 0 ||
            name_len > insns_len - reg_pc) {
          goto err;
        }
        name = (const char *)(insns + reg_pc);
        reg_pc += name_len;

        if (i == 0) {
          size_t count = node_stack.n / sizeof(uintptr_t);

          reg_node = NULL;
          while (count > 0) {
            uintptr_t raw_candidate = 0;
            --count;
            memcpy(&raw_candidate, node_stack.data + count * sizeof(uintptr_t), sizeof(uintptr_t));
            reg_node = provider->get_child_by_name((void *)raw_candidate, name, name_len,
                                                   provider_data);
            if (reg_node != NULL) break;
          }
        } else if (reg_node != NULL) {
          reg_node = provider->get_child_by_name(reg_node, name, name_len, provider_data);
        }
      }
      break;
    }

    case MUSTACHE_OP_OUTVERBATIM:
    case MUSTACHE_OP_OUTESCAPED:
      if (reg_node != NULL) {
        int (*out)(const char *, size_t, void *);

        if (provider->is_lambda && provider->call_lambda &&
            provider->is_lambda(reg_node, provider_data)) {
          char *lambda_text = NULL;
          size_t lambda_len = 0;

          if (provider->call_lambda(reg_node, "", 0, &lambda_text, &lambda_len, provider_data) !=
              0) {
            goto err;
          }
          if (!lambda_text && lambda_len != 0) {
            goto err;
          }
          if (lambda_text) {
            MUSTACHE_TEMPLATE *lambda_t = NULL;
            MUSTACHE_STRING_RENDERER tmp_renderer = {0};
            int out_rc;

            if (render_depth >= max_render_depth) {
              free(lambda_text);
              goto err;
            }
            lambda_t = mustache_compile(lambda_text, lambda_len, NULL, NULL, 0);
            free(lambda_text);
            if (!lambda_t) goto err;
            if (mustache_string_renderer_init(&tmp_renderer) != 0) {
              mustache_release(lambda_t);
              goto err;
            }
            if (mustache_process_impl(lambda_t, &tmp_renderer.base, &tmp_renderer, provider,
                                      provider_data, &node_stack, render_depth + 1,
                                      max_render_depth) != 0) {
              mustache_string_renderer_free(&tmp_renderer);
              mustache_release(lambda_t);
              goto err;
            }
            out = (opcode == MUSTACHE_OP_OUTVERBATIM) ? renderer->out_verbatim
                                                      : renderer->out_escaped;
            out_rc = out(tmp_renderer.buffer, tstr_len(tmp_renderer.buffer), renderer_data);
            mustache_string_renderer_free(&tmp_renderer);
            mustache_release(lambda_t);
            if (out_rc != 0) goto err;
          }
          break;
        }

        out = (opcode == MUSTACHE_OP_OUTVERBATIM) ? renderer->out_verbatim : renderer->out_escaped;
        if (provider->dump(reg_node, out, renderer_data, provider_data) != 0) goto err;
      }
      break;

    case MUSTACHE_OP_ENTER:
      if (reg_node != NULL) {
        void *first_item = provider->get_child_by_index(reg_node, 0, provider_data);
        if (first_item != NULL) {
          /* Enter with the first item (list or truthy scalar). */
          PUSH_NODE(); /* Context 0: The list/scalar as parent scope */
          reg_node = first_item;
          PUSH_NODE(); /* Context 1: The current item */
          PUSH_INDEX(0);
        } else {
          reg_pc = reg_jmpaddr;
        }
      } else {
        reg_pc = reg_jmpaddr;
      }
      break;

    case MUSTACHE_OP_LEAVE: {
      size_t jmp_base = reg_pc;
      size_t jmp_len = 0;
      unsigned index;
      if (mustache_decode_size(insns, insns_len, reg_pc, &reg_pc, &jmp_len) != 0 ||
          jmp_len > jmp_base || index_stack.n < sizeof(uintptr_t) ||
          node_stack.n < 2 * sizeof(uintptr_t)) {
        goto err;
      }
      index = POP_INDEX();
      if (index == ~0u) goto err;
      (void)POP_NODE();
      reg_node = provider->get_child_by_index(PEEK_NODE(), ++index, provider_data);
      if (reg_node != NULL) {
        PUSH_NODE();
        PUSH_INDEX(index);
        reg_pc = jmp_base - jmp_len;
      } else {
        (void)POP_NODE(); /* Pop parent/list object */
      }
      break;
    }

    case MUSTACHE_OP_ENTERINV:
      if (reg_node != NULL) {
        if ((provider->is_lambda && provider->call_lambda &&
             provider->is_lambda(reg_node, provider_data)) ||
            provider->get_child_by_index(reg_node, 0, provider_data) != NULL) {
          /* Truthy (lambda, list, or scalar): Skip the inverted section content */
          reg_pc = reg_jmpaddr;
        }
      }
      break;

    case MUSTACHE_OP_LAMBDA: {
      size_t opener_len = 0;
      const char *opener;
      size_t closer_len = 0;
      const char *closer;
      uint64_t start_off = 0;
      uint64_t len = 0;

      if (mustache_decode_size(insns, insns_len, reg_pc, &reg_pc, &opener_len) != 0 ||
          opener_len == 0 || opener_len > MUSTACHE_MAXOPENERLENGTH ||
          opener_len > insns_len - reg_pc) {
        goto err;
      }
      opener = (const char *)(insns + reg_pc);
      reg_pc += opener_len;

      if (mustache_decode_size(insns, insns_len, reg_pc, &reg_pc, &closer_len) != 0 ||
          closer_len == 0 || closer_len > MUSTACHE_MAXCLOSERLENGTH ||
          closer_len > insns_len - reg_pc) {
        goto err;
      }
      closer = (const char *)(insns + reg_pc);
      reg_pc += closer_len;

      if (mustache_decode_u64(insns, insns_len, reg_pc, &reg_pc, &start_off) != 0 ||
          mustache_decode_u64(insns, insns_len, reg_pc, &reg_pc, &len) != 0) {
        goto err;
      }

      if (reg_node != NULL && provider->is_lambda && provider->call_lambda &&
          provider->is_lambda(reg_node, provider_data)) {
        tstr raw = NULL;
        char *lambda_text = NULL;
        size_t lambda_len = 0;
        int lambda_rc;

#if SIZE_MAX < UINT64_MAX
        if (len > (uint64_t)SIZE_MAX) goto err;
#endif
        if (!source || start_off > (uint64_t)source_len ||
            len > (uint64_t)source_len - start_off) {
          goto err;
        }
        raw = tstr_dup_len(source + (size_t)start_off, (size_t)len);
        if (!raw) goto err;

        lambda_rc = provider->call_lambda(reg_node, raw, (size_t)len, &lambda_text, &lambda_len,
                                          provider_data);
        tstr_free(raw);
        if (lambda_rc != 0) goto err;
        if (!lambda_text && lambda_len != 0) goto err;

        if (lambda_text) {
          MUSTACHE_TEMPLATE *lambda_t;
          int sub_rc;

          if (render_depth >= max_render_depth) {
            free(lambda_text);
            goto err;
          }
          lambda_t = mustache_compile_internal(lambda_text, lambda_len, NULL, NULL, 0, opener,
                                               opener_len, closer, closer_len);
          free(lambda_text);
          if (!lambda_t) goto err;

          sub_rc = mustache_process_impl(lambda_t, renderer, renderer_data, provider, provider_data,
                                         &node_stack, render_depth + 1, max_render_depth);
          mustache_release(lambda_t);
          if (sub_rc != 0) goto err;
        }
        reg_pc = reg_jmpaddr;
      }
      break;
    }

    case MUSTACHE_OP_PARTIAL: {
      size_t name_len = 0;
      const char *name;
      size_t is_standalone = 0;
      size_t indent_len = 0;
      const char *indent;
      MUSTACHE_TEMPLATE *partial;

      if (mustache_decode_size(insns, insns_len, reg_pc, &reg_pc, &name_len) != 0 ||
          name_len > insns_len - reg_pc) {
        goto err;
      }
      name = (const char *)(insns + reg_pc);
      reg_pc += name_len;

      if (mustache_decode_size(insns, insns_len, reg_pc, &reg_pc, &is_standalone) != 0 ||
          mustache_decode_size(insns, insns_len, reg_pc, &reg_pc, &indent_len) != 0 ||
          indent_len > insns_len - reg_pc) {
        goto err;
      }
      indent = (const char *)(insns + reg_pc);
      reg_pc += indent_len;

      partial = provider->get_partial ? provider->get_partial(name, name_len, provider_data) : NULL;
      if (partial != NULL) {
        const MUSTACHE_TEMPLATE_IMPL *partial_tpl = (const MUSTACHE_TEMPLATE_IMPL *)partial;
        if (partial_tpl->magic != MUSTACHE_TEMPLATE_MAGIC) goto err;
        if (render_depth >= max_render_depth ||
            partial_depth >= max_render_depth - render_depth) {
          goto err;
        }
        if (mustache_stack_push(&partial_stack, (uintptr_t)insns) != 0) goto err;
        if (mustache_stack_push(&partial_stack, (uintptr_t)insns_len) != 0) goto err;
        if (mustache_stack_push(&partial_stack, (uintptr_t)reg_pc) != 0) goto err;
        if (mustache_stack_push(&partial_stack, (uintptr_t)indent_base) != 0) goto err;
        if (mustache_stack_push(&partial_stack, (uintptr_t)indent_buffer.n) != 0) goto err;
        if (mustache_stack_push(&partial_stack, (uintptr_t)source) != 0) goto err;
        if (mustache_stack_push(&partial_stack, (uintptr_t)source_len) != 0) goto err;
        if (mustache_stack_push(&partial_stack, (uintptr_t)reg_jmpaddr) != 0) goto err;

        if (is_standalone != 0) {
          if (mustache_buffer_append(&indent_buffer, indent, indent_len) != 0) goto err;
        } else {
          indent_base = indent_buffer.n;
        }
        partial_depth++;
        reg_pc = 0;
        insns = partial_tpl->insns;
        insns_len = partial_tpl->insns_len;
        source = partial_tpl->source;
        source_len = partial_tpl->source_len;
      }
      break;
    }

    case MUSTACHE_OP_INDENT: {
      size_t active_indent = indent_buffer.n - indent_base;
      if (active_indent != 0 &&
          renderer->out_verbatim((const char *)(indent_buffer.data + indent_base), active_indent,
                                 renderer_data) != 0)
        goto err;
      break;
    }

    case MUSTACHE_OP_EXIT:
      if (mustache_stack_is_empty(&partial_stack)) {
        done = 1;
      } else {
        if (partial_stack.n < 8 * sizeof(uintptr_t)) goto err;
        reg_jmpaddr = (size_t)mustache_stack_pop(&partial_stack);
        source_len = (size_t)mustache_stack_pop(&partial_stack);
        source = (const char *)mustache_stack_pop(&partial_stack);
        indent_buffer.n = (size_t)mustache_stack_pop(&partial_stack);
        indent_base = (size_t)mustache_stack_pop(&partial_stack);
        reg_pc = (size_t)mustache_stack_pop(&partial_stack);
        insns_len = (size_t)mustache_stack_pop(&partial_stack);
        insns = (const uint8_t *)mustache_stack_pop(&partial_stack);
        partial_depth--;
      }
      break;

    default:
      goto err;
    }
  }

  /* Success. */
  ret = 0;

#undef PUSH_NODE
#undef POP_NODE
#undef PEEK_NODE
#undef PUSH_INDEX
#undef POP_INDEX

err:
  mustache_stack_free(&node_stack);
  mustache_stack_free(&index_stack);
  mustache_stack_free(&partial_stack);
  mustache_buffer_free(&indent_buffer);
  return ret;
}

int mustache_process_ex(const MUSTACHE_TEMPLATE *t, const MUSTACHE_RENDERER *renderer,
                        void *renderer_data, const MUSTACHE_DATAPROVIDER *provider,
                        void *provider_data, unsigned max_render_depth) {
  if (max_render_depth == 0) return -1;
  return mustache_process_impl(t, renderer, renderer_data, provider, provider_data, NULL, 0,
                               max_render_depth);
}

int mustache_process(const MUSTACHE_TEMPLATE *t, const MUSTACHE_RENDERER *renderer,
                     void *renderer_data, const MUSTACHE_DATAPROVIDER *provider,
                     void *provider_data) {
  return mustache_process_ex(t, renderer, renderer_data, provider, provider_data,
                             MUSTACHE_DEFAULT_MAX_RENDER_DEPTH);
}

/* String renderer implementation using tstr */
static size_t mustache_html_escape(char ch, const char **escaped) {
  switch (ch) {
  case '<':
    *escaped = "&lt;";
    return 4;
  case '>':
    *escaped = "&gt;";
    return 4;
  case '&':
    *escaped = "&amp;";
    return 5;
  case '"':
    *escaped = "&quot;";
    return 6;
  case '\'':
    *escaped = "&#39;";
    return 5;
  default:
    *escaped = NULL;
    return 0;
  }
}

static inline const char *mustache_scan_html_special(const char *p, const char *end) {
  return scan_to_any5(p, end, '<', '>', '&', '"', '\'');
}

static int mustache_escaped_size(const char *output, size_t size, size_t *out_needed) {
  const char *p = output;
  const char *end = output + size;
  size_t extra = 0;

  while (p < end) {
    const char *hit = mustache_scan_html_special(p, end);
    const char *escaped;
    size_t escaped_len;
    if (hit == end) break;
    escaped_len = mustache_html_escape(*hit, &escaped);
    if (escaped_len - 1u > SIZE_MAX - extra) return -1;
    extra += escaped_len - 1u;
    p = hit + 1;
  }

  if (extra > SIZE_MAX - size) return -1;
  *out_needed = size + extra;
  return 0;
}

static char *mustache_write_escaped(char *dst, const char *output, size_t size) {
  const char *p = output;
  const char *end = output + size;

  while (p < end) {
    const char *hit = mustache_scan_html_special(p, end);
    size_t plain_len = (size_t)(hit - p);
    const char *escaped;
    size_t escaped_len;

    if (plain_len != 0) {
      memcpy(dst, p, plain_len);
      dst += plain_len;
    }
    if (hit == end) break;

    escaped_len = mustache_html_escape(*hit, &escaped);
    memcpy(dst, escaped, escaped_len);
    dst += escaped_len;
    p = hit + 1;
  }

  return dst;
}

static int string_out_verbatim(const char *output, size_t size, void *renderer_data) {
  MUSTACHE_STRING_RENDERER *renderer = (MUSTACHE_STRING_RENDERER *)renderer_data;
  if (!renderer || !renderer->buffer) return -1;
  return mustache_tstr_append(&renderer->buffer, output, size);
}

static int string_out_escaped(const char *output, size_t size, void *renderer_data) {
  MUSTACHE_STRING_RENDERER *renderer = (MUSTACHE_STRING_RENDERER *)renderer_data;
  size_t needed = 0;
  size_t cur_len;
  char *end_ptr;

  if (!renderer || !renderer->buffer || (!output && size != 0)) return -1;
  if (size == 0) return 0;

  if (mustache_escaped_size(output, size, &needed) != 0) return -1;
  if (needed == size) {
    return mustache_tstr_append(&renderer->buffer, output, size);
  }

  cur_len = tstr_len(renderer->buffer);
  if (needed > SIZE_MAX - cur_len ||
      !tstr_reserve_capacity(&renderer->buffer, cur_len + needed)) {
    return -1;
  }

  end_ptr = mustache_write_escaped(renderer->buffer + cur_len, output, size);
  *end_ptr = '\0';
  return tstr_set_len_checked(renderer->buffer, cur_len + needed) ? 0 : -1;
}

static int arena_reserve(MUSTACHE_STRING_RENDERER_ARENA *renderer, size_t additional) {
  mem_buffer_t *buf;
  size_t required;

  if (!renderer || !renderer->buffer) return -1;
  buf = renderer->buffer;
  if (buf->used == SIZE_MAX) return -1;
  if (additional > SIZE_MAX - buf->used - 1) return -1;
  required = buf->used + additional + 1;
  if (required <= buf->capacity) return 0;

  mem_buffer_t *new_buf = mem_get_buffer(buf->pool, required);
  if (!new_buf) return -1;
  if (buf->used != 0) memcpy(new_buf->data, buf->data, buf->used);
  new_buf->used = buf->used;
  mem_buffer_release(buf);
  renderer->buffer = new_buf;
  return 0;
}

static int arena_out_verbatim(const char *output, size_t size, void *renderer_data) {
  MUSTACHE_STRING_RENDERER_ARENA *renderer = (MUSTACHE_STRING_RENDERER_ARENA *)renderer_data;
  if ((!output && size != 0) || arena_reserve(renderer, size) != 0) return -1;

  if (size != 0) memcpy(renderer->buffer->data + renderer->buffer->used, output, size);
  renderer->buffer->used += size;
  return 0;
}

static int arena_out_escaped(const char *output, size_t size, void *renderer_data) {
  MUSTACHE_STRING_RENDERER_ARENA *renderer = (MUSTACHE_STRING_RENDERER_ARENA *)renderer_data;
  size_t needed = 0;
  mem_buffer_t *buf;

  if (!renderer || (!output && size != 0)) return -1;
  if (mustache_escaped_size(output, size, &needed) != 0 || arena_reserve(renderer, needed) != 0) {
    return -1;
  }
  if (size == 0) return 0;

  buf = renderer->buffer;
  if (needed == size) {
    memcpy(buf->data + buf->used, output, size);
    buf->used += size;
    return 0;
  }

  (void)mustache_write_escaped(buf->data + buf->used, output, size);
  buf->used += needed;
  return 0;
}

int mustache_string_renderer_init(MUSTACHE_STRING_RENDERER *renderer) {
  if (!renderer) {
    return -1;
  }

  renderer->base.out_verbatim = string_out_verbatim;
  renderer->base.out_escaped = string_out_escaped;
  renderer->buffer = tstr_new();

  if (!renderer->buffer) {
    renderer->base.out_verbatim = NULL;
    renderer->base.out_escaped = NULL;
    return -1;
  }

  return 0;
}

char *mustache_string_renderer_get(MUSTACHE_STRING_RENDERER *renderer) {
  if (!renderer || !renderer->buffer) {
    return NULL;
  }

  /* Copy to malloc-allocated memory for API compatibility */
  return tstr_to_cstr(renderer->buffer);
}

void mustache_string_renderer_free(MUSTACHE_STRING_RENDERER *renderer) {
  if (!renderer) return;
  if (renderer->buffer) {
    tstr_free(renderer->buffer);
    renderer->buffer = NULL;
  }
  renderer->base.out_verbatim = NULL;
  renderer->base.out_escaped = NULL;
}

int mustache_string_renderer_init_arena(MUSTACHE_STRING_RENDERER_ARENA *renderer, mem_pool_t *arena,
                                        size_t min_capacity) {
  if (!renderer || !arena) {
    return -1;
  }
  renderer->base.out_verbatim = arena_out_verbatim;
  renderer->base.out_escaped = arena_out_escaped;
  renderer->buffer = mem_get_buffer(arena, min_capacity ? min_capacity : 1024);
  if (!renderer->buffer) {
    renderer->base.out_verbatim = NULL;
    renderer->base.out_escaped = NULL;
    return -1;
  }
  renderer->buffer->used = 0;
  return 0;
}

char *mustache_string_renderer_get_arena(MUSTACHE_STRING_RENDERER_ARENA *renderer) {
  if (!renderer || !renderer->buffer) {
    return NULL;
  }
  if (renderer->buffer->used >= renderer->buffer->capacity) {
    return NULL;
  }
  renderer->buffer->data[renderer->buffer->used] = '\0';
  return renderer->buffer->data;
}

void mustache_string_renderer_free_arena(MUSTACHE_STRING_RENDERER_ARENA *renderer) {
  if (!renderer) return;
  if (renderer->buffer) {
    mem_buffer_release(renderer->buffer);
    renderer->buffer = NULL;
  }
  renderer->base.out_verbatim = NULL;
  renderer->base.out_escaped = NULL;
}
