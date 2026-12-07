#include "mem.h"
#include "log.h"

uint8_t *recomp_mem = nullptr;

namespace mem {

namespace {
std::vector<uint32_t> g_committed;  // um bit por pagina de 4 KB
#if defined(_XBOX)
const uint32_t COMMIT_GRAIN = 0x10000;  // paginas de 64 KB
#else
const uint32_t COMMIT_GRAIN = PAGE;
#endif

void set_bits(uint32_t addr, uint32_t size, bool on) {
    for (uint64_t a = addr; a < uint64_t(addr) + size; a += PAGE) {
        uint32_t page = uint32_t(a / PAGE);
        if (on) g_committed[page >> 5] |= 1u << (page & 31);
        else g_committed[page >> 5] &= ~(1u << (page & 31));
    }
}
}  // namespace

void init() {
#if defined(_XBOX)
    void *p = VirtualAlloc(NULL, (SIZE_T)SPACE, MEM_RESERVE | MEM_TOP_DOWN | MEM_LARGE_PAGES, PAGE_READWRITE);
    if (!p) p = VirtualAlloc(NULL, (SIZE_T)SPACE, MEM_RESERVE | MEM_TOP_DOWN, PAGE_READWRITE);
#else
    void *p = VirtualAlloc(NULL, (SIZE_T)SPACE, MEM_RESERVE, PAGE_NOACCESS);
#endif
    if (!p) fatal("nao foi possivel reservar %u MB para a memoria do convidado", unsigned(SPACE >> 20));
    recomp_mem = (uint8_t *)p;
    g_committed.assign(size_t(SPACE / PAGE / 32), 0);
    LOG("mem: janela do convidado em %p (%u MB)", p, unsigned(SPACE >> 20));
}

void commit(uint32_t addr, uint32_t size) {
    if (!size) return;
    if (uint64_t(addr) + size > SPACE) fatal("mem: regiao %08x+%08x fora da janela", addr, size);
    uint32_t start = addr & ~(COMMIT_GRAIN - 1);
    uint64_t end = (uint64_t(addr) + size + COMMIT_GRAIN - 1) & ~uint64_t(COMMIT_GRAIN - 1);
    // confirma so o que ainda nao foi (no Xbox as paginas de 64 KB nao podem ser confirmadas duas vezes por partes)
    for (uint64_t a = start; a < end; a += COMMIT_GRAIN) {
        if (is_committed(uint32_t(a))) continue;
#if defined(_XBOX)
        DWORD flags = MEM_COMMIT | MEM_LARGE_PAGES;
#else
        DWORD flags = MEM_COMMIT;
#endif
        if (!VirtualAlloc(recomp_mem + a, COMMIT_GRAIN, flags, PAGE_READWRITE))
            fatal("mem: nao foi possivel confirmar %08x (%u)", uint32_t(a), unsigned(GetLastError()));
        memset(recomp_mem + a, 0, COMMIT_GRAIN);
        set_bits(uint32_t(a), COMMIT_GRAIN, true);
    }
}

void decommit(uint32_t addr, uint32_t size) {
    if (!size) return;
    // as paginas continuam confirmadas (no Xbox a granularidade e 64 KB); o conteudo volta a zero, como o 3DS
    // entrega memoria nova
    for (uint64_t a = addr; a < uint64_t(addr) + size; a += PAGE)
        if (is_committed(uint32_t(a))) memset(recomp_mem + a, 0, PAGE);
}

bool is_committed(uint32_t addr) {
    if (uint64_t(addr) >= SPACE) return false;
    uint32_t page = addr / PAGE;
    return (g_committed[page >> 5] >> (page & 31)) & 1;
}

bool guest_address(const void *host, uint32_t *out) {
    const uint8_t *p = (const uint8_t *)host;
    if (p < recomp_mem || uint64_t(p - recomp_mem) >= SPACE) return false;
    *out = uint32_t(p - recomp_mem);
    return true;
}

}  // namespace mem
