#ifndef JINJA_CMETA_SCALAR_H
#define JINJA_CMETA_SCALAR_H

#include "jinja_cmeta_internal.h"
#include <stdbool.h>

/* Scalar comparison and numeric arithmetic operate only on these values.
 * Conversion from runtime/CMeta values remains with the owning caller. */
typedef enum JINJA_CMETA_SCALAR_KIND {
  JINJA_CMETA_SCALAR_UNDEFINED,
  JINJA_CMETA_SCALAR_NONE,
  JINJA_CMETA_SCALAR_BOOL,
  JINJA_CMETA_SCALAR_SINT,
  JINJA_CMETA_SCALAR_UINT,
  JINJA_CMETA_SCALAR_FLOAT,
  JINJA_CMETA_SCALAR_STRING
} JINJA_CMETA_SCALAR_KIND;

typedef struct JINJA_CMETA_SCALAR {
  JINJA_CMETA_SCALAR_KIND kind;
  bool boolean;
  int64_t sint;
  uint64_t uint;
  double floating;
  const unsigned char *data;
  size_t size;
} JINJA_CMETA_SCALAR;

typedef enum JINJA_CMETA_NUMBER_KIND {
  JINJA_CMETA_NUMBER_INTEGER,
  JINJA_CMETA_NUMBER_FLOAT
} JINJA_CMETA_NUMBER_KIND;

typedef struct JINJA_CMETA_NUMBER {
  JINJA_CMETA_NUMBER_KIND kind;
  int64_t integer;
  double floating;
} JINJA_CMETA_NUMBER;

int jinja_scalar_is_numeric(JINJA_CMETA_SCALAR_KIND kind);

JINJA_CMETA_STATUS jinja_compare_scalars(const JINJA_CMETA_SCALAR *left,
                                                const JINJA_CMETA_SCALAR *right,
                                                JINJA_CMETA_COMPARISON_KIND comparison,
                                                int *result);

JINJA_CMETA_STATUS jinja_checked_add(int64_t left, int64_t right, int64_t *result);

JINJA_CMETA_STATUS jinja_checked_multiply(int64_t left, int64_t right, int64_t *result);

uint64_t jinja_integer_magnitude(int64_t value);

JINJA_CMETA_STATUS jinja_evaluate_number_arithmetic(JINJA_CMETA_ARITHMETIC_KIND arithmetic,
                                                           const JINJA_CMETA_NUMBER *left,
                                                           const JINJA_CMETA_NUMBER *right,
                                                           JINJA_CMETA_NUMBER *result);

#endif
