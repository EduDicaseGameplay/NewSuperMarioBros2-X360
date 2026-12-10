// NSMB2-16: a fila de buffers de onda de uma voz do nn::snd (biblioteca de som do sistema, ligada ao jogo) e uma lista
// ligada (cabeca em voz+48, "proximo" em buffer+20). Voice::AppendWaveBuffer (0x0015ddb4) zera o "proximo" do
// buffer novo, pega a trava da voz e anda ate o fim da lista. Se o buffer ja estava na fila, a lista vira um circulo
// (ele aponta para si mesmo) e a busca pelo fim nunca acaba: a thread do jogo gira sem SVC e o jogo congela (teste 10
// no console, e muito provavelmente o congelamento do teste 09). O jogo so reaproveita um buffer que o DSP ja
// devolveu; aqui isso aconteceu porque o estado das vozes era gravado na RAM do DSP enquanto o jogo o lia (corrigido
// em hle/dsp.cpp com kernel::run_quiet).
//
// Defesa: o codigo gerado (so o do Xbox, Tools/xenon_postpass.py) chama recomp_snd_queue_guard logo depois de pegar
// a trava, antes de andar na lista. Se o buffer ja esta na fila, ele sai de la (sera posto no fim, como o jogo quer);
// se a lista tem um circulo ou passa de 256 elementos, ela e cortada. Cada caso vai para o log como "[fila de som]".
//
// Teste 20 (NSMB2-25): a voz tambem guarda em voz+52 quantos buffers da fila o DSP ja recebeu, e a atualizacao do
// estado (0x0015d97c) anda essa quantidade de elementos sem conferir o fim da lista. O conserto acima tirava um
// elemento sem mexer no contador e a atualizacao seguinte lia o "proximo" de um ponteiro nulo (queda na thread de som
// no console, leitura em 0x12 = id do buffer). Agora: (1) todo conserto deixa o contador no maximo do tamanho da
// lista; (2) recomp_snd_status_guard confere o mesmo antes de cada atualizacao do estado (contador maior que a lista,
// ou maior que os 5 lugares que a funcao reserva na pilha). A causa de origem (aviso de troca perdido) esta em
// audio/dsp_hle.cpp.
#include "kernel.h"
#include "../core/log.h"
#include "../core/mem.h"
#include "../include/recomp.h"

namespace kernel {

namespace {
const uint32_t HEAD = 48, NEXT = 20, STATE = 17, ID = 18, COUNT = 52;
const uint32_t MAX_NODES = 256;
const uint32_t STATUS_SLOTS = 5;  // 0x0015d9a4: sub sp, sp, #20 (os buffers tirados da fila numa atualizacao)

enum GuardResult { G_OK = 0, G_UNLINKED = 1, G_CYCLE = 2, G_BAD = 3 };

bool plausible(uint32_t a) { return a && (a & 3) == 0 && mem::is_committed(a) && mem::is_committed(a + NEXT + 3); }

// confere a lista da voz antes de pendurar `node`; conserta e devolve o que achou
GuardResult guard(uint32_t voice, uint32_t node, uint32_t *length) {
    static uint32_t seen[MAX_NODES];
    uint32_t n = 0, prev = 0, cur = mem::read32(voice + HEAD);
    *length = 0;
    while (cur) {
        if (!plausible(cur)) {  // ponteiro estranho: corta antes dele
            if (prev) mem::write32(prev + NEXT, 0);
            else mem::write32(voice + HEAD, 0);
            return G_BAD;
        }
        if (cur == node) {  // ja esta na fila: tira (o "proximo" dele ja foi zerado pelo jogo)
            uint32_t next = mem::read32(cur + NEXT);
            if (prev) mem::write32(prev + NEXT, next);
            else mem::write32(voice + HEAD, next);
            return G_UNLINKED;
        }
        for (uint32_t i = 0; i < n; i++)
            if (seen[i] == cur) {
                mem::write32(prev + NEXT, 0);
                return G_CYCLE;
            }
        if (n == MAX_NODES) {
            mem::write32(prev + NEXT, 0);
            return G_CYCLE;
        }
        seen[n++] = cur;
        *length = n;
        prev = cur;
        cur = mem::read32(cur + NEXT);
    }
    return G_OK;
}

// quantos elementos distintos a lista tem (para no primeiro repetido, ponteiro estranho ou 256)
uint32_t list_length(uint32_t voice) {
    static uint32_t seen[MAX_NODES];
    uint32_t n = 0, cur = mem::read32(voice + HEAD);
    while (cur && plausible(cur) && n < MAX_NODES) {
        for (uint32_t i = 0; i < n; i++)
            if (seen[i] == cur) return n;
        seen[n++] = cur;
        cur = mem::read32(cur + NEXT);
    }
    return n;
}

// o contador de buffers com o DSP nunca passa do tamanho da lista; devolve o valor antigo se mudou (senao -1)
int clamp_count(uint32_t voice, uint32_t limit) {
    uint32_t count = mem::read16(voice + COUNT);
    if (count <= limit) return -1;
    mem::write16(voice + COUNT, uint16_t(limit));
    return int(count);
}
}  // namespace

uint32_t snd_queue_repairs = 0;

bool selftest_snd_queue_guard() {
    // uma voz e tres buffers falsos no fim da pilha principal (ainda nao usada no inicio)
    uint32_t base = mem::STACK_TOP - 0x200, voice = base, a = base + 0x100, b = base + 0x120, c = base + 0x140;
    uint8_t saved[0x200];
    memcpy(saved, mem::ptr(base), sizeof(saved));
    memset(mem::ptr(base), 0, sizeof(saved));
    uint32_t len = 0;
    bool ok = true;
    // normal: [a], pendura b
    mem::write32(voice + HEAD, a), mem::write32(a + NEXT, 0), mem::write32(b + NEXT, 0);
    ok = ok && guard(voice, b, &len) == G_OK && len == 1 && mem::read32(voice + HEAD) == a;
    // b ja na fila (fim): [a, b] -> [a]
    mem::write32(a + NEXT, b), mem::write32(b + NEXT, 0);
    ok = ok && guard(voice, b, &len) == G_UNLINKED && mem::read32(a + NEXT) == 0;
    // a ja na fila (cabeca, "proximo" zerado pelo jogo): [a] -> []
    mem::write32(voice + HEAD, a), mem::write32(a + NEXT, 0);
    ok = ok && guard(voice, a, &len) == G_UNLINKED && mem::read32(voice + HEAD) == 0;
    // circulo a -> b -> a, pendura c: corta em b
    mem::write32(voice + HEAD, a), mem::write32(a + NEXT, b), mem::write32(b + NEXT, a), mem::write32(c + NEXT, 0);
    ok = ok && guard(voice, c, &len) == G_CYCLE && mem::read32(b + NEXT) == 0 && len == 2;
    // NSMB2-25: contador 3 com a fila [a, b] -> 2; contador 1 fica; contador 9 com fila de 7 -> 5 lugares na pilha
    mem::write16(voice + COUNT, 3);
    ok = ok && list_length(voice) == 2 && clamp_count(voice, 2) == 3 && mem::read16(voice + COUNT) == 2;
    mem::write16(voice + COUNT, 1);
    ok = ok && clamp_count(voice, 2) == -1 && mem::read16(voice + COUNT) == 1;
    mem::write32(b + NEXT, a);  // circulo a -> b -> a: tamanho 2
    ok = ok && list_length(voice) == 2;
    memcpy(mem::ptr(base), saved, sizeof(saved));
    LOG("autoteste fila de som (buffer repetido e circulo): %s", ok ? "OK" : "FALHOU");
    return ok;
}

}  // namespace kernel

extern "C" void recomp_snd_queue_guard(Ctx *ctx, uint32_t voice, uint32_t node) {
    using namespace kernel;
    uint32_t len = 0;
    uint8_t state = mem::read8(node + STATE);
    GuardResult r = guard(voice, node, &len);
    if (r == G_OK) return;
    snd_queue_repairs++;
    int old_count = clamp_count(voice, list_length(voice));  // NSMB2-25: o contador acompanha o conserto
    static uint32_t told = 0;
    if (told++ >= 30) return;
    static const char *what[] = {"", "buffer ja estava na fila (tirado, vai para o fim)", "circulo na fila (cortado)",
                                 "ponteiro estranho na fila (cortado)"};
    uint32_t caller = mem::read32(ctx->r[13] + 12);  // lr salvo pelo push {r4, r5, r6, lr}
    os::Lock lk(k().lock);
    Thread *t = current_thread();
    LOG("[fila de som] thread %u: %s; voz %08x, buffer %08x (estado %u, id %u, amostras %u), %u na fila antes, "
        "chamada de %08x; contador com o DSP %d -> %u",
        t ? t->id : 0, what[r], voice, node, state, mem::read16(node + ID), mem::read32(node + 4), len, caller,
        old_count, unsigned(mem::read16(voice + COUNT)));
    log_flush();
}

// 0x0015d9f0, na atualizacao do estado da voz (trava da voz presa, cabeca da fila nao nula, r4 = voz): o laco tira
// ate voz+52 elementos e guarda cada um num de 5 lugares da pilha, sem conferir o fim da lista
extern "C" void recomp_snd_status_guard(Ctx *ctx, uint32_t voice) {
    using namespace kernel;
    (void)ctx;
    uint32_t len = list_length(voice);
    uint32_t limit = len < STATUS_SLOTS ? len : STATUS_SLOTS;
    int old_count = clamp_count(voice, limit);
    if (old_count < 0) return;
    snd_queue_repairs++;
    static uint32_t told = 0;
    if (told++ >= 30) return;
    os::Lock lk(k().lock);
    Thread *t = current_thread();
    LOG("[fila de som] thread %u: contador com o DSP %d maior que a fila da voz %08x (%u elementos); agora %u",
        t ? t->id : 0, old_count, voice, len, limit);
    log_flush();
}
