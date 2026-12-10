#include "diag.h"
#include "log.h"

namespace diag {

namespace {
struct Slot {
    char name[24];
    HANDLE owner;  // o mesmo valor que a CRITICAL_SECTION guarda em OwningThread quando esta thread a possui
    const char *volatile where;
    volatile uint32_t arg;
    volatile uint32_t count;  // marcas feitas (mostra se a thread anda)
    volatile LONG free;       // NSMB2-26: a thread saiu; o lugar pode ser usado por outra
};
Slot g_slots[64];
volatile LONG g_count = 0;
DWORD g_tls = 0xFFFFFFFFu;

HANDLE own_token() {
    // o valor que esta thread deixa em OwningThread (no Xbox nao e o id da thread)
    CRITICAL_SECTION cs;
    InitializeCriticalSection(&cs);
    EnterCriticalSection(&cs);
    HANDLE h = cs.OwningThread;
    LeaveCriticalSection(&cs);
    DeleteCriticalSection(&cs);
    return h;
}
}  // namespace

void init() {
    if (g_tls == 0xFFFFFFFFu) g_tls = TlsAlloc();
}

void register_thread(const char *name) {
    if (g_tls == 0xFFFFFFFFu) return;
    // NSMB2-26: primeiro um lugar devolvido por uma thread que saiu (as threads do jogo nascem e morrem a cada fase)
    LONG i = -1;
    LONG n = g_count < 64 ? g_count : 64;
    for (LONG j = 0; j < n && i < 0; j++)
        if (InterlockedCompareExchange(&g_slots[j].free, 0, 1) == 1) i = j;
    if (i < 0) i = InterlockedIncrement(&g_count) - 1;
    if (i >= 64) return;
    Slot &s = g_slots[i];
    s.count = 0;
    _snprintf(s.name, sizeof(s.name), "%s", name ? name : "?");
    s.name[sizeof(s.name) - 1] = 0;
    s.owner = own_token();
    s.where = "inicio";
    TlsSetValue(g_tls, &s);
}

void unregister_thread() {
    if (g_tls == 0xFFFFFFFFu) return;
    Slot *s = (Slot *)TlsGetValue(g_tls);
    if (!s) return;
    TlsSetValue(g_tls, nullptr);
    s->where = "(saiu)";
    s->owner = NULL;
    _snprintf(s->name, sizeof(s->name), "(livre)");
    InterlockedExchange(&s->free, 1);
}

void set(const char *where, uint32_t arg) {
    if (g_tls == 0xFFFFFFFFu) return;
    Slot *s = (Slot *)TlsGetValue(g_tls);
    if (!s) return;
    s->arg = arg;
    s->where = where;
    s->count++;
}

void dump(const CRITICAL_SECTION *kernel_lock) {
    HANDLE holder = kernel_lock ? kernel_lock->OwningThread : NULL;
    LONG n = g_count < 64 ? g_count : 64;
    bool found = false;
    for (LONG i = 0; i < n; i++) {
        const Slot &s = g_slots[i];
        bool owns = holder && s.owner == holder;
        found |= owns;
        LOG("[vigia] thread do host \"%s\": %s (%#x), %u marcas%s", s.name, s.where ? s.where : "?", s.arg, s.count,
            owns ? "  <== DONA DA TRAVA DO KERNEL" : "");
    }
    if (holder && !found) LOG("[vigia] a trava do kernel e de uma thread nao registrada (%p)", holder);
}

int slot_count() { return g_count < 64 ? int(g_count) : 64; }
const char *slot_name(int i) { return g_slots[i].name; }
const char *slot_where(int i) { return g_slots[i].where; }

}  // namespace diag
