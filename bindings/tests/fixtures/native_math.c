#include "native_math.h"

double native_sum(double left, double right) { return left + right; }
int native_add(int left, int right) { return left + right; }
int native_sum3(int a, int b, int c) { return a + b + c; }
static int native_stored_value;
void native_store(int value) { native_stored_value = value; }
int native_load(void) { return native_stored_value; }
uint64_t native_scale_u64(uint64_t value, uint32_t factor) { return value * (uint64_t)factor; }

int64_t native_c_counter_add(native_c_counter *self, int64_t left, int32_t right) {
  self->value += left + (int64_t)right;
  return self->value;
}
int64_t native_c_counter_read(const native_c_counter *self) {
  return self->value;
}
void native_c_counter_reset(native_c_counter *self) {
  self->value = 0;
  self->active = false;
}
