#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
void kjs_open(void); int32_t kjs_eval(const char*, size_t, const char*, size_t); int32_t kjs_resume(void); int32_t kjs_argc(void); double kjs_arg_num(int32_t); uint64_t kjs_arg_len(int32_t); void kjs_arg_copy(int32_t, char*, size_t);
void kjs_reply_num(double); void kjs_reply_str(const char*, size_t); uint64_t kjs_err_len(void); void kjs_err_copy(char*, size_t); int64_t kjs_spare(void); uint64_t kjs_program(char*, size_t); int32_t kjs_table(const char*, uint64_t, uint64_t); int32_t kjs_claim(int32_t, uint64_t, uint64_t);
static int bad;
static int run(const char *name, const char *s, int want) { clock_t t = clock(); int r = kjs_eval(s, strlen(s), name, strlen(name)); int asks = 0;
  while (r == 1) { asks++; char b[200] = ""; uint64_t n = kjs_arg_len(1); if (n && n < 200) kjs_arg_copy(1, b, n); if (kjs_arg_num(0) == 9) printf("   says %s\n", b); if (kjs_arg_num(0) == 2) kjs_reply_str("\xc3\xa9t\xc3\xa9", 5); else kjs_reply_num(kjs_arg_num(1) * 2); r = kjs_resume(); }
  printf("%s %s: %d, %d questions, %ld ms\n", r == want ? "ok " : "BAD", name, r, asks, (long)((clock() - t) * 1000 / CLOCKS_PER_SEC)); if (r != want) bad = 1;
  if (r == 2) { char e[600] = ""; uint64_t n = kjs_err_len(); if (n < 600) kjs_err_copy(e, n); printf("   threw %.200s\n", e); } fflush(stdout); return r; }
int main(void) { setvbuf(stdout, 0, _IONBF, 0); char p[4096] = ""; p[kjs_program(p, 4095)] = 0; printf("program %s, spare %lld MiB\n", p, (long long)kjs_spare());
  for (int page = 0; page < 3; page++) { kjs_open();
  run("sum", "if (__host(1, 21) !== 42) throw 'sum'", 0);
  run("text", "if (__host(2, 0) !== '\\u00e9t\\u00e9') throw 'text'", 0);
  run("throw", "null.x", 2);
  run("deep", "let n=0; function f(){ n++; f() } try { f() } catch(e) { __host(9, 'depth ' + n + ' ' + e.name) } if (n < 1000) throw 'shallow'", 0);
  run("jit", "let s=0; for (let i=0;i<200000000;i++) s=(s+i*3)|0; __host(9, 'sum '+s)", 0);
  run("many", "for (let i=0;i<300000;i++) __host(1, i)", 0);
  run("trash", "let a=[]; for (let i=0;i<3000000;i++) { a[i%1000]={i, t:'x'+i} } __host(9, a.length+' kept')", 0);
  run("promise", "globalThis.p=0; Promise.resolve().then(()=>{p=1; __host(1,1)})", 0);
  run("after", "if (p !== 1) throw 'no microtasks'", 0);
  run("exact", "__host(9, [Math.sin(1.1),Math.exp(.3),Math.pow(1.1,7.3),Math.cos(100),Math.atan2(1,3)].join(' ')+' '+new Intl.NumberFormat('de').format(1234.5))", 0);
  run("sort", "__host(9, 'abc'.replace(/b/g,'-')+[3,1,2].sort()+new Date(0).toISOString()+(typeof WebAssembly))", 0); }
  int t = kjs_table("trial.table", 11, 100); printf("table %d %d %d\n", t, kjs_claim(t, 5, 7), kjs_claim(t, 5, 8)); puts(bad ? "FAILED" : "PASSED"); return bad; }
