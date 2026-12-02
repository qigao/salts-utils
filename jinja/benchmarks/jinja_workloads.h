#ifndef JINJA_BENCH_WORKLOADS_H
#define JINJA_BENCH_WORKLOADS_H

/* Shared semantic fixtures: the native suite verifies exact bytes and
 * allocator cleanup; the existing benchmark measures the same templates. */
static const struct {
  const char *name;
  const char *source;
  const char *expected;
} jinja_j1_workloads[] = {
  {"lazy iterator aliases",
   "{% set g=range(8)|select('odd') %}{% set a=g %}"
   "{{g|first}}|{{a|list}}|{{g|list}}",
   "1|[3, 5, 7]|[]"},
  {"closures and bound ranges",
   "{% macro row(x) %}[{{x}}]{% endmacro %}{% set r=range(2,8,2) %}"
   "{% set idx=r.index %}{% for x in r %}{{row(x)}}{% endfor %}|{{idx(6)}}",
   "[2][4][6]|2"},
  {"namespace collection snapshots",
   "{% set ns=namespace(v=[]) %}{% for i in range(16) %}"
   "{% set ns.v=ns.v+[i] %}{% endfor %}{{ns.v|length}}|{{ns.v[0]}}|{{ns.v[-1]}}",
   "16|0|15"}
};

#endif
