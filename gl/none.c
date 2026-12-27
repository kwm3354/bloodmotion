/* The calls of gl.blood where this program has no driver for WebGL and WebGPU. Pages are told that there is none. */
#include <stdint.h>
int32_t kgl_make(uint32_t id, int32_t w, int32_t h, int32_t flags) { return 0; }
void kgl_drop(uint32_t id) {}
uint64_t kgl_calls_len(void) { return 0; }
void kgl_calls_copy(char *out, uint64_t n) {}
uint64_t kgl_run(uint32_t id, const uint8_t *calls, uint64_t n, const uint8_t *picture, uint64_t m, int32_t w, int32_t h) { return 0; }
void kgl_reply_copy(char *out, uint64_t n) {}
int32_t kgl_fresh(uint32_t id) { return 0; }
void kgl_read(uint32_t id, uint8_t *out, uint64_t n) {}
void kgl_end(uint32_t id) {}
int32_t kgl_splits(void) { return 0; }
void kgl_card(int32_t wish, int32_t how) {}
void kgl_soon(const char *text, uint64_t n) {}
int32_t kgl_hold(int32_t wish, int32_t gpu) { return 1; }
uint64_t kgl_about(int32_t gpu) { return 0; }
int32_t kgl_drawn_by(void) { return 0; }
uint64_t kgl_gpu_words(void) { return 0; }
int32_t kgl_gpu_likely(void) { return 0; }
uint64_t kgl_gpu_run(const uint8_t *calls, uint64_t n, const uint8_t *picture, uint64_t m, int32_t w, int32_t h, int32_t asks) { return 0; }
int32_t kgl_gpu_read(uint32_t id, uint8_t *out, uint64_t n, int32_t opaque) { return 0; }
void kgl_gpu_drop(void) {}
