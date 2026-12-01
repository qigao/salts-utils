#include "jinja_cmeta_scalar.h"

#include <errno.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <string.h>

int jinja_scalar_is_numeric(JINJA_CMETA_SCALAR_KIND kind) {
  return kind == JINJA_CMETA_SCALAR_BOOL || kind == JINJA_CMETA_SCALAR_SINT ||
         kind == JINJA_CMETA_SCALAR_UINT || kind == JINJA_CMETA_SCALAR_FLOAT;
}

static int jinja_compare_unsigned(uint64_t left, uint64_t right) {
  return left < right ? -1 : left > right ? 1 : 0;
}

static int jinja_compare_signed(int64_t left, int64_t right) {
  return left < right ? -1 : left > right ? 1 : 0;
}

static int jinja_compare_float_to_integral(double left, const JINJA_CMETA_SCALAR *right,
                                           int *unordered) {
  if (isnan(left)) {
    *unordered = 1;
    return 0;
  }
  if (right->kind == JINJA_CMETA_SCALAR_SINT) {
    const double minimum = -9223372036854775808.0;
    const double upper_bound = 9223372036854775808.0;
    int64_t truncated;
    if (left < minimum) return -1;
    if (left >= upper_bound) return 1;
    truncated = (int64_t)left;
    if (truncated < right->sint) return -1;
    if (truncated > right->sint) return 1;
    return left<(double)truncated ? -1 : left>(double) truncated ? 1 : 0;
  } else {
    const uint64_t right_value = right->kind == JINJA_CMETA_SCALAR_BOOL
                                     ? (right->boolean ? UINT64_C(1) : UINT64_C(0))
                                     : right->uint;
    const double upper_bound = 18446744073709551616.0;
    uint64_t truncated;
    if (left < 0.0) return -1;
    if (left >= upper_bound) return 1;
    truncated = (uint64_t)left;
    if (truncated < right_value) return -1;
    if (truncated > right_value) return 1;
    return left<(double)truncated ? -1 : left>(double) truncated ? 1 : 0;
  }
}

static int jinja_compare_numeric_scalars(const JINJA_CMETA_SCALAR *left,
                                         const JINJA_CMETA_SCALAR *right, int *unordered) {
  const int left_signed = left->kind == JINJA_CMETA_SCALAR_SINT;
  const int right_signed = right->kind == JINJA_CMETA_SCALAR_SINT;
  const uint64_t left_unsigned = left->kind == JINJA_CMETA_SCALAR_BOOL
                                     ? (left->boolean ? UINT64_C(1) : UINT64_C(0))
                                     : left->uint;
  const uint64_t right_unsigned = right->kind == JINJA_CMETA_SCALAR_BOOL
                                      ? (right->boolean ? UINT64_C(1) : UINT64_C(0))
                                      : right->uint;

  *unordered = 0;
  if (left->kind == JINJA_CMETA_SCALAR_FLOAT && right->kind == JINJA_CMETA_SCALAR_FLOAT) {
    if (isnan(left->floating) || isnan(right->floating)) {
      *unordered = 1;
      return 0;
    }
    return left->floating < right->floating ? -1 : left->floating > right->floating ? 1 : 0;
  }
  if (left->kind == JINJA_CMETA_SCALAR_FLOAT)
    return jinja_compare_float_to_integral(left->floating, right, unordered);
  if (right->kind == JINJA_CMETA_SCALAR_FLOAT)
    return -jinja_compare_float_to_integral(right->floating, left, unordered);

  if (left_signed && right_signed) return jinja_compare_signed(left->sint, right->sint);
  if (!left_signed && !right_signed) return jinja_compare_unsigned(left_unsigned, right_unsigned);
  if (left_signed) {
    if (left->sint < 0) return -1;
    return jinja_compare_unsigned((uint64_t)left->sint, right_unsigned);
  }
  if (right->sint < 0) return 1;
  return jinja_compare_unsigned(left_unsigned, (uint64_t)right->sint);
}

static int jinja_compare_buffers(const JINJA_CMETA_SCALAR *left, const JINJA_CMETA_SCALAR *right) {
  size_t common_size = left->size < right->size ? left->size : right->size;
  int ordering = common_size == 0u ? 0 : memcmp(left->data, right->data, common_size);
  if (ordering != 0) return ordering < 0 ? -1 : 1;
  return left->size < right->size ? -1 : left->size > right->size ? 1 : 0;
}

static int jinja_comparison_result(int ordering, JINJA_CMETA_COMPARISON_KIND comparison,
                                   int *result) {
  if (result == NULL) return 0;
  switch (comparison) {
  case JINJA_CMETA_COMPARISON_EQUAL:
    *result = ordering == 0;
    return 1;
  case JINJA_CMETA_COMPARISON_NOT_EQUAL:
    *result = ordering != 0;
    return 1;
  case JINJA_CMETA_COMPARISON_LESS:
    *result = ordering < 0;
    return 1;
  case JINJA_CMETA_COMPARISON_LESS_EQUAL:
    *result = ordering <= 0;
    return 1;
  case JINJA_CMETA_COMPARISON_GREATER:
    *result = ordering > 0;
    return 1;
  case JINJA_CMETA_COMPARISON_GREATER_EQUAL:
    *result = ordering >= 0;
    return 1;
  case JINJA_CMETA_COMPARISON_IN:
  case JINJA_CMETA_COMPARISON_NOT_IN:
    return 0;
  }
  return 0;
}

JINJA_CMETA_STATUS jinja_compare_scalars(const JINJA_CMETA_SCALAR *left,
                                                const JINJA_CMETA_SCALAR *right,
                                                JINJA_CMETA_COMPARISON_KIND comparison,
                                                int *result) {
  int ordering;
  int unordered = 0;
  const int equality =
      comparison == JINJA_CMETA_COMPARISON_EQUAL || comparison == JINJA_CMETA_COMPARISON_NOT_EQUAL;

  if (left == NULL || right == NULL || result == NULL) return JINJA_CMETA_ERR_RENDER;
  if (left->kind == JINJA_CMETA_SCALAR_UNDEFINED || right->kind == JINJA_CMETA_SCALAR_UNDEFINED ||
      left->kind == JINJA_CMETA_SCALAR_NONE || right->kind == JINJA_CMETA_SCALAR_NONE) {
    if (!equality) return JINJA_CMETA_ERR_RENDER;
    ordering = left->kind == right->kind ? 0 : 1;
  } else if (jinja_scalar_is_numeric(left->kind) && jinja_scalar_is_numeric(right->kind)) {
    ordering = jinja_compare_numeric_scalars(left, right, &unordered);
  } else if (left->kind == right->kind && left->kind == JINJA_CMETA_SCALAR_STRING) {
    ordering = jinja_compare_buffers(left, right);
  } else {
    if (!equality) return JINJA_CMETA_ERR_RENDER;
    ordering = 1;
  }
  if (unordered) {
    *result = comparison == JINJA_CMETA_COMPARISON_NOT_EQUAL;
    return JINJA_CMETA_OK;
  }
  return jinja_comparison_result(ordering, comparison, result) ? JINJA_CMETA_OK
                                                               : JINJA_CMETA_ERR_RENDER;
}

JINJA_CMETA_STATUS jinja_checked_add(int64_t left, int64_t right, int64_t *result) {
  if (result == NULL) return JINJA_CMETA_ERR_RENDER;
  if ((right > 0 && left > INT64_MAX - right) || (right < 0 && left < INT64_MIN - right))
    return JINJA_CMETA_ERR_CAPACITY;
  *result = left + right;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_checked_subtract(int64_t left, int64_t right, int64_t *result) {
  if (result == NULL) return JINJA_CMETA_ERR_RENDER;
  if ((right > 0 && left < INT64_MIN + right) || (right < 0 && left > INT64_MAX + right))
    return JINJA_CMETA_ERR_CAPACITY;
  *result = left - right;
  return JINJA_CMETA_OK;
}

uint64_t jinja_integer_magnitude(int64_t value) {
  return value < 0 ? (uint64_t)(-(value + INT64_C(1))) + UINT64_C(1) : (uint64_t)value;
}

/* Requires right != 0. Integer quotient/remainder retain the bits lost by
 * converting either operand first. Round once, ties to even, then scale exactly.
 * O(64 + DBL_MANT_DIG) time, O(1) space; at most 115 remainder-bit steps.
 * Magnitudes are <= 2^63, so doubling a remainder < denominator fits uint64.
 * Nonzero int64 ratios are normal binary64 values: no underflow/overflow path. */
static double jinja_integer_true_divide(int64_t left, int64_t right) {
  const uint64_t numerator = jinja_integer_magnitude(left);
  const uint64_t denominator = jinja_integer_magnitude(right);
  const uint64_t exact_limit = UINT64_C(1) << DBL_MANT_DIG;
  uint64_t significand;
  uint64_t remainder;
  int bits = 0;
  int exponent;
  int round_up;

  if (numerator == 0u || (numerator <= exact_limit && denominator <= exact_limit))
    return (double)left / (double)right;
  significand = numerator / denominator;
  remainder = numerator % denominator;
  for (uint64_t remaining = significand; remaining != 0u; remaining >>= 1u) ++bits;
  exponent = bits - 1;
  if (bits == 0) {
    exponent = 0;
    do {
      remainder <<= 1u;
      --exponent;
    } while (remainder < denominator);
    significand = 1u;
    remainder -= denominator;
    bits = 1;
  }
  if (bits > DBL_MANT_DIG) {
    const int discarded = bits - DBL_MANT_DIG;
    const uint64_t halfway = UINT64_C(1) << (discarded - 1);
    const uint64_t low = significand & ((UINT64_C(1) << discarded) - UINT64_C(1));
    significand >>= discarded;
    round_up = low > halfway ||
        (low == halfway && (remainder != 0u || (significand & UINT64_C(1)) != 0u));
  } else {
    for (; bits < DBL_MANT_DIG; ++bits) {
      significand <<= 1u;
      remainder <<= 1u;
      if (remainder >= denominator) {
        remainder -= denominator;
        significand |= UINT64_C(1);
      }
    }
    round_up = remainder > denominator - remainder ||
        (remainder == denominator - remainder && (significand & UINT64_C(1)) != 0u);
  }
  if (round_up) ++significand;
  const double magnitude = ldexp((double)significand, exponent - (DBL_MANT_DIG - 1));
  return (left < 0) != (right < 0) ? -magnitude : magnitude;
}

JINJA_CMETA_STATUS jinja_checked_multiply(int64_t left, int64_t right, int64_t *result) {
  const int negative = (left < 0) != (right < 0);
  const uint64_t left_magnitude = jinja_integer_magnitude(left);
  const uint64_t right_magnitude = jinja_integer_magnitude(right);
  const uint64_t limit = negative ? (uint64_t)INT64_MAX + UINT64_C(1) : (uint64_t)INT64_MAX;
  uint64_t product;

  if (result == NULL) return JINJA_CMETA_ERR_RENDER;
  if (left_magnitude != 0u && right_magnitude > limit / left_magnitude)
    return JINJA_CMETA_ERR_CAPACITY;
  product = left_magnitude * right_magnitude;
  if (!negative) {
    *result = (int64_t)product;
  } else if (product == (uint64_t)INT64_MAX + UINT64_C(1)) {
    *result = INT64_MIN;
  } else {
    *result = -(int64_t)product;
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_floor_divide_or_modulo(int64_t left, int64_t right, int modulo,
                                                       int64_t *result) {
  int64_t quotient;
  int64_t remainder;

  if (result == NULL) return JINJA_CMETA_ERR_RENDER;
  if (right == 0) return JINJA_CMETA_ERR_RENDER;
  if (left == INT64_MIN && right == -INT64_C(1)) {
    if (modulo) {
      *result = INT64_C(0);
      return JINJA_CMETA_OK;
    }
    return JINJA_CMETA_ERR_CAPACITY;
  }
  quotient = left / right;
  remainder = left % right;
  if (remainder != 0 && (left < 0) != (right < 0)) {
    --quotient;
    remainder += right;
  }
  *result = modulo ? remainder : quotient;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_checked_power(int64_t base, int64_t exponent, int64_t *result) {
  int64_t accumulator = INT64_C(1);
  JINJA_CMETA_STATUS status;

  if (result == NULL) return JINJA_CMETA_ERR_RENDER;
  if (exponent < 0) return JINJA_CMETA_ERR_RENDER;
  while (exponent != 0) {
    if ((exponent & INT64_C(1)) != 0) {
      status = jinja_checked_multiply(accumulator, base, &accumulator);
      if (status != JINJA_CMETA_OK) return status;
    }
    exponent /= INT64_C(2);
    if (exponent != 0) {
      status = jinja_checked_multiply(base, base, &base);
      if (status != JINJA_CMETA_OK) return status;
    }
  }
  *result = accumulator;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_evaluate_arithmetic(JINJA_CMETA_ARITHMETIC_KIND arithmetic,
                                                    int64_t left, int64_t right, int64_t *result) {
  if (result == NULL) return JINJA_CMETA_ERR_RENDER;
  switch (arithmetic) {
  case JINJA_CMETA_ARITHMETIC_POSITIVE:
    *result = left;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_ARITHMETIC_NEGATE:
    if (left == INT64_MIN) return JINJA_CMETA_ERR_CAPACITY;
    *result = -left;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_ARITHMETIC_ADD:
    return jinja_checked_add(left, right, result);
  case JINJA_CMETA_ARITHMETIC_SUBTRACT:
    return jinja_checked_subtract(left, right, result);
  case JINJA_CMETA_ARITHMETIC_MULTIPLY:
    return jinja_checked_multiply(left, right, result);
  case JINJA_CMETA_ARITHMETIC_TRUE_DIVIDE:
    return JINJA_CMETA_ERR_RENDER;
  case JINJA_CMETA_ARITHMETIC_FLOOR_DIVIDE:
    return jinja_floor_divide_or_modulo(left, right, 0, result);
  case JINJA_CMETA_ARITHMETIC_MODULO:
    return jinja_floor_divide_or_modulo(left, right, 1, result);
  case JINJA_CMETA_ARITHMETIC_POWER:
    return jinja_checked_power(left, right, result);
  }
  return JINJA_CMETA_ERR_RENDER;
}

static JINJA_CMETA_STATUS jinja_float_divmod(double left, double right, double *floored,
                                             double *modulo) {
  double remainder;
  double division;
  double floor_value;

  if (floored == NULL || modulo == NULL || right == 0.0) return JINJA_CMETA_ERR_RENDER;
  remainder = fmod(left, right);
  division = (left - remainder) / right;
  if (remainder != 0.0) {
    if ((right < 0.0) != (remainder < 0.0)) {
      remainder += right;
      division -= 1.0;
    }
  } else {
    remainder = copysign(0.0, right);
  }
  floor_value = floor(division);
  if (division - floor_value > 0.5) floor_value += 1.0;
  if (floor_value == 0.0) floor_value = copysign(0.0, left / right);
  *floored = floor_value;
  *modulo = remainder;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_evaluate_float_arithmetic(JINJA_CMETA_ARITHMETIC_KIND arithmetic,
                                                          double left, double right,
                                                          double *result) {
  double floored;
  double modulo;

  if (result == NULL) return JINJA_CMETA_ERR_RENDER;
  switch (arithmetic) {
  case JINJA_CMETA_ARITHMETIC_POSITIVE:
    *result = left;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_ARITHMETIC_NEGATE:
    *result = -left;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_ARITHMETIC_ADD:
    *result = left + right;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_ARITHMETIC_SUBTRACT:
    *result = left - right;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_ARITHMETIC_MULTIPLY:
    *result = left * right;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_ARITHMETIC_TRUE_DIVIDE:
    if (right == 0.0) return JINJA_CMETA_ERR_RENDER;
    *result = left / right;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_ARITHMETIC_FLOOR_DIVIDE:
    if (jinja_float_divmod(left, right, &floored, &modulo) != JINJA_CMETA_OK)
      return JINJA_CMETA_ERR_RENDER;
    *result = floored;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_ARITHMETIC_MODULO:
    if (jinja_float_divmod(left, right, &floored, &modulo) != JINJA_CMETA_OK)
      return JINJA_CMETA_ERR_RENDER;
    *result = modulo;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_ARITHMETIC_POWER:
    if (left == 0.0 && right < 0.0) return JINJA_CMETA_ERR_RENDER;
    if (left < 0.0 && isfinite(right) && trunc(right) != right) return JINJA_CMETA_ERR_RENDER;
    errno = 0;
    *result = pow(left, right);
    if ((errno == EDOM && isnan(*result)) || (isfinite(left) && isfinite(right) && isinf(*result)))
      return JINJA_CMETA_ERR_CAPACITY;
    return JINJA_CMETA_OK;
  }
  return JINJA_CMETA_ERR_RENDER;
}

JINJA_CMETA_STATUS jinja_evaluate_number_arithmetic(JINJA_CMETA_ARITHMETIC_KIND arithmetic,
                                                           const JINJA_CMETA_NUMBER *left,
                                                           const JINJA_CMETA_NUMBER *right,
                                                           JINJA_CMETA_NUMBER *result) {
  int unary;
  int integral_result;

  if (left == NULL || right == NULL || result == NULL) return JINJA_CMETA_ERR_RENDER;
  unary =
      arithmetic == JINJA_CMETA_ARITHMETIC_POSITIVE || arithmetic == JINJA_CMETA_ARITHMETIC_NEGATE;
  integral_result = left->kind == JINJA_CMETA_NUMBER_INTEGER &&
                    (unary || right->kind == JINJA_CMETA_NUMBER_INTEGER) &&
                    arithmetic != JINJA_CMETA_ARITHMETIC_TRUE_DIVIDE &&
                    !(arithmetic == JINJA_CMETA_ARITHMETIC_POWER && right->integer < INT64_C(0));
  *result = (JINJA_CMETA_NUMBER){0};
  if (integral_result) {
    result->kind = JINJA_CMETA_NUMBER_INTEGER;
    return jinja_evaluate_arithmetic(arithmetic, left->integer, right->integer, &result->integer);
  }
  result->kind = JINJA_CMETA_NUMBER_FLOAT;
  if (arithmetic == JINJA_CMETA_ARITHMETIC_TRUE_DIVIDE &&
      left->kind == JINJA_CMETA_NUMBER_INTEGER && right->kind == JINJA_CMETA_NUMBER_INTEGER) {
    if (right->integer == 0) return JINJA_CMETA_ERR_RENDER;
    result->floating = jinja_integer_true_divide(left->integer, right->integer);
    return JINJA_CMETA_OK;
  }
  return jinja_evaluate_float_arithmetic(
      arithmetic, left->kind == JINJA_CMETA_NUMBER_FLOAT ? left->floating : (double)left->integer,
      right->kind == JINJA_CMETA_NUMBER_FLOAT ? right->floating : (double)right->integer,
      &result->floating);
}
