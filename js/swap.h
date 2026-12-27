/* Two stacks, one thread. Saves what a C call must keep and continues on the other side, without the system calls of swapcontext. */
#if defined(_WIN32)
/* Windows also wants rdi, rsi and ten wide registers back, and it keeps in the thread block (gs) which stack the thread is on: its top, how far it is in use, and its lowest address. JavaScriptCore asks for these. */
#define TEN(X) X(6, 0) X(7, 16) X(8, 32) X(9, 48) X(10, 64) X(11, 80) X(12, 96) X(13, 112) X(14, 128) X(15, 144)
#define KEEP(r, at) " movups %xmm" #r "," #at "(%rsp)\n"
#define BACK(r, at) " movups " #at "(%rsp),%xmm" #r "\n"
__asm__(".text\n.p2align 4\nkjs_swap:\n push %rbp\n push %rbx\n push %rdi\n push %rsi\n push %r12\n push %r13\n push %r14\n push %r15\n sub $168,%rsp\n" TEN(KEEP)
    " pushq %gs:0x8\n pushq %gs:0x10\n pushq %gs:0x1478\n mov %rsp,(%rcx)\n mov %rdx,%rsp\n popq %gs:0x1478\n popq %gs:0x10\n popq %gs:0x8\n" TEN(BACK)
    " add $168,%rsp\n pop %r15\n pop %r14\n pop %r13\n pop %r12\n pop %rsi\n pop %rdi\n pop %rbx\n pop %rbp\n ret\n");
#elif defined(__x86_64__)
__asm__(".text\n.p2align 4\nkjs_swap:\n push %rbp\n push %rbx\n push %r12\n push %r13\n push %r14\n push %r15\n mov %rsp,(%rdi)\n mov %rsi,%rsp\n pop %r15\n pop %r14\n pop %r13\n pop %r12\n pop %rbx\n pop %rbp\n ret\n");
#define SAVED 6
#elif defined(__aarch64__)
__asm__(".text\n.p2align 4\nkjs_swap:\n sub sp,sp,#160\n stp x19,x20,[sp]\n stp x21,x22,[sp,#16]\n stp x23,x24,[sp,#32]\n stp x25,x26,[sp,#48]\n stp x27,x28,[sp,#64]\n stp x29,x30,[sp,#80]\n stp d8,d9,[sp,#96]\n stp d10,d11,[sp,#112]\n stp d12,d13,[sp,#128]\n stp d14,d15,[sp,#144]\n mov x9,sp\n str x9,[x0]\n mov sp,x1\n ldp x19,x20,[sp]\n ldp x21,x22,[sp,#16]\n ldp x23,x24,[sp,#32]\n ldp x25,x26,[sp,#48]\n ldp x27,x28,[sp,#64]\n ldp x29,x30,[sp,#80]\n ldp d8,d9,[sp,#96]\n ldp d10,d11,[sp,#112]\n ldp d12,d13,[sp,#128]\n ldp d14,d15,[sp,#144]\n add sp,sp,#160\n ret\n");
#endif
extern void kjs_swap(void **save, void *load) __asm__("kjs_swap");
static void *host_side, *script_side;
static void to_host(void) { kjs_swap(&script_side, host_side); }
static void to_script(void) { kjs_swap(&host_side, script_side); }
static void fresh(char *stack, size_t n, void (*f)(void)) {
    void **p = (void **)(((uintptr_t)stack + n) & ~(uintptr_t)63);
#if defined(_WIN32)
    /* A function may write to the four words above its return address. */
    p -= 8; *--p = 0; *--p = (void *)f; p -= 8 + 21 + 3; memset(p, 0, 32 * 8);
    p[0] = p[1] = stack; p[2] = stack + n;
#elif defined(__x86_64__)
    *--p = 0; *--p = (void *)f; p -= SAVED; memset(p, 0, SAVED * 8);
#else
    p -= 20; memset(p, 0, 160); p[11] = (void *)f;
#endif
    script_side = p;
}
