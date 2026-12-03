#ifndef TEST_NATIVE_MATH_H
#define TEST_NATIVE_MATH_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
double native_sum(double left, double right);
int native_add(int left, int right);
int native_sum3(int a, int b, int c);
void native_store(int value);
int native_load(void);
uint64_t native_scale_u64(uint64_t value, uint32_t factor);

typedef struct native_point { int x; int y; } native_point;

typedef struct native_c_counter {
  int64_t value;
  const uint32_t id;
  bool active;
} native_c_counter;

int64_t native_c_counter_add(native_c_counter *self, int64_t left, int32_t right);
int64_t native_c_counter_read(const native_c_counter *self);
void native_c_counter_reset(native_c_counter *self);
#ifdef __cplusplus
}
#endif
#endif
