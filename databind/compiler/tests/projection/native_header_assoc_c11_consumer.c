#include "native_assoc_fixture.h"
#include <stdint.h>
#include <stdio.h>
#define FAIL(code) do { fprintf(stderr, "native assoc stage %d failed\n", (code)); return (code); } while (0)
int main(void) {
  AssocPacket_t a, b, moved;
  const uint32_t k1 = 7u, k2 = 11u;
  const int32_t v1 = 19, v2 = 23;
  AssocPacket_init(&a); AssocPacket_init(&b); AssocPacket_init(&moved);
  if (AssocPacket_lookup_init(&a, 32u) != STL_OK ||
      AssocPacket_unique_init(&a, 32u) != STL_OK ||
      AssocPacket_lookup_put(&a, &k1, &v1) != STL_OK ||
      AssocPacket_lookup_put(&a, &k2, &v2) != STL_OK ||
      AssocPacket_unique_add(&a, &k1) != STL_OK ||
      AssocPacket_unique_add(&a, &k2) != STL_OK) FAIL(1);
  if (AssocPacket_clone(&b, &a) != 0) FAIL(20);
  if (AssocPacket_lookup_size(&b) != 2u) FAIL(21);
  if (AssocPacket_unique_size(&b) != 2u) FAIL(22);
  if (b.lookup.impl == a.lookup.impl) FAIL(23);
  if (b.unique.map.impl == a.unique.map.impl) FAIL(24);
  if (!AssocPacket_lookup_contains(&b, &k1)) FAIL(25);
  if (!AssocPacket_unique_contains(&b, &k2)) FAIL(26);
  if (AssocPacket_lookup_get_const(&b, &k2) == NULL ||
      *AssocPacket_lookup_get_const(&b, &k2) != v2) FAIL(27);
  if (AssocPacket_move(&moved, &b) != 0 ||
      b.lookup.impl || b.unique.map.impl ||
      !set_contains(&moved.unique, &k2) ||
      map_size(&moved.lookup) != 2u) FAIL(3);
  if (AssocPacket_clone(&moved, &moved) || AssocPacket_move(&moved, &moved))
    FAIL(4);
  {
    AssocPacket incorrect = a;
    incorrect.lookup.key_type = &cmeta_type_int16;
    if (AssocPacket_clone(&b, &incorrect) == 0 ||
        b.lookup.impl || b.unique.map.impl) FAIL(5);
  }
  /* Preserve valid lazy typed bindings, reject incomplete/wrong providers. */
  {
    AssocPacket lazy = {0};
    lazy.lookup.key_type = &cmeta_type_uint32;
    lazy.lookup.value_type = &cmeta_type_int32;
    lazy.unique.element_type = &cmeta_type_uint32;
    if (AssocPacket_clone(&b, &lazy) != 0 ||
        b.lookup.key_type != &cmeta_type_uint32 ||
        b.lookup.value_type != &cmeta_type_int32 ||
        b.unique.element_type != &cmeta_type_uint32 ||
        b.lookup.impl || b.unique.map.impl) FAIL(28);
    lazy.lookup.value_type = NULL;
    if (AssocPacket_clone(&b, &lazy) == 0) FAIL(29);
    lazy.lookup.value_type = &cmeta_type_int32;
    lazy.unique.element_type = &cmeta_type_int16;
    if (AssocPacket_clone(&b, &lazy) == 0) FAIL(30);
  }
  AssocPacket_clear(&a); AssocPacket_clear(&b); AssocPacket_clear(&moved);
  AssocPacket_clear(&moved);
  return a.lookup.impl || moved.unique.map.impl ? 6 : 0;
}
