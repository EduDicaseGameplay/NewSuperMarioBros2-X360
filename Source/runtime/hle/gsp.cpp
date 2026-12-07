// gsp::Gpu: o servico da GPU. O jogo conversa com ele pela memoria compartilhada (filas de interrupcao, informacao
// dos framebuffers, fila de comandos GX) e alguns comandos IPC. Aqui fica o encanamento: escritas de registradores,
// interrupcoes, o ritmo do VBlank, as trocas de framebuffer e o despacho dos comandos GX para o PICA200 (video/).
// A cada VBlank os framebuffers que as telas mostrariam vao para o frontend.
//
// Portado de runtime/src/hle/gsp.cpp do Clockwork (MIT, (c) 2026 watchmakerers), com a contagem de quadros do NSMB2
// Recompiled (MIT, Okxmir: um quadro novo = um framebuffer novo na tela de cima). Big-endian: as palavras dos
// comandos GX e das trocas de buffer na memoria compartilhada sao little-endian (le32/put32).
#include "../core/diag.h"
#include "service.h"
#include "../core/log.h"
#include "../core/os.h"
#include "../frontend/frontend.h"
#include "../video/gpu.h"
#include "../video/pica.h"
#include "../audio/dsp_hle.h"

namespace hle {
namespace {

const uint32_t SHARED_SIZE = 0x1000;
const uint32_t RESULT_FIRST_INIT = 0x2A07;  // RegisterInterruptRelayQueue: primeiro registro
const uint64_t VBLANK_NS = 16715000;        // ~59,83 Hz

enum Interrupt { PSC0 = 0, PSC1 = 1, PDC0 = 2, PDC1 = 3, PPF = 4, P3D = 5, DMA = 6 };

// registradores de E/S da GPU ficam no fisico 0x10400000; WriteHWRegs usa deslocamentos a partir de 0x1EB00000
const uint32_t REG_BASE = 0x1EB00000;

// enderecos do GX sao fisicos; os que os jogos usam (VRAM, FCRAM linear) voltam para o virtual
uint32_t vaddr(uint32_t paddr) {
    if (paddr >= 0x18000000 && paddr < 0x18600000) return paddr - 0x18000000 + mem::VRAM_BASE;
    if (paddr >= 0x20000000 && paddr < 0x28000000) return paddr - 0x20000000 + mem::LINEAR_BASE;
    return paddr;  // ja virtual
}

struct Lcd {
    uint32_t addr, stride, format;
};

struct Gsp : Service {
    std::shared_ptr<kernel::SharedMemory> shared;
    std::shared_ptr<kernel::Event> events[4];
    uint32_t threads;
    std::map<uint32_t, uint32_t> regs;  // registradores escritos
    bool vblank_started;
    uint32_t command_lists;
    Lcd lcd[2];  // o que cada tela mostra (cima, baixo)
    std::vector<uint32_t> pixels;
    os::Mutex gx_lock;
    // desempenho: quadros novos na tela de cima (NSMB2 Recompiled), VBlanks e o tempo desde o ultimo relatorio
    uint32_t frames_rendered, vblanks;
    uint32_t vblanks_merged;  // VBlanks juntados a um ainda pendente na fila
    uint64_t fps_since;

    Gsp() : Service("gsp::Gpu"), threads(0), vblank_started(false), command_lists(0), frames_rendered(0), vblanks(0),
            vblanks_merged(0), fps_since(0) {
        shared = std::make_shared<kernel::SharedMemory>();
        shared->size = SHARED_SIZE;
        shared->name = "GSP";
        memset(lcd, 0, sizeof(lcd));
        pixels.resize(frontend::TOP_WIDTH * frontend::SCREEN_HEIGHT);
    }

    uint8_t *shm(uint32_t off) { return mem::ptr(shared->address + off); }

    // enfileira uma interrupcao para cada thread registrada e sinaliza o evento dela
    void raise(Interrupt irq) {
        if (!shared->mapped) return;
        for (uint32_t t = 0; t < threads; t++) {
            uint8_t *q = shm(t * 0x40);
            uint8_t index = q[0], count = q[1];
            // VBlank ainda nao lido na fila: nao repete (so avisa de novo). Com a thread do jogo parada numa lista
            // longa (compilacao de shader, console lento), 0x34 VBlanks enchiam a fila e o P3D do fim da lista era
            // perdido: o jogo esperava por ele para sempre (PC, Etapa 5: travou na primeira lista)
            if (irq == PDC0 || irq == PDC1) {
                bool pending = false;
                for (uint8_t i = 0; i < count && i < 0x34 && !pending; i++) pending = q[0xC + (index + i) % 0x34] == irq;
                if (pending) {
                    vblanks_merged++;
                    if (events[t]) events[t]->signal();
                    continue;
                }
            }
            if (count >= 0x34) {
                q[2] = 1;  // perdida
                static int lost = 0;
                if (lost++ < 8) LOG("gsp: fila de interrupcoes cheia; interrupcao %d perdida", int(irq));
                continue;
            }
            q[0xC + (index + count) % 0x34] = uint8_t(irq);
            q[1] = uint8_t(count + 1);
            if (events[t]) events[t]->signal();
        }
    }

    // FrameBufferInfo: indice ativo, endereco esquerdo, endereco direito, passo, formato, indice mostrado
    void set_buffer(uint32_t screen, const uint32_t *info) {
        if (screen > 1) return;
        LOG_GPU("tela %u mostra %08x (passo %u, formato %u)", screen, info[1], info[3], info[4]);
        if (screen == 0 && lcd[0].addr != info[1]) frames_rendered++;
        lcd[screen].addr = info[1], lcd[screen].stride = info[3], lcd[screen].format = info[4];
    }

    // o jogo enfileira trocas de framebuffer na memoria compartilhada (0x200 + thread * 0x80, um bloco de 0x40
    // bytes por tela); o GSP aplica no VBlank
    void apply_swaps() {
        if (!shared->mapped || !threads) return;
        for (uint32_t screen = 0; screen < 2; screen++) {
            uint8_t *u = shm(0x200 + screen * 0x40);
            if (!u[1]) continue;
            uint32_t info[7];
            const uint8_t *src = u + 4 + (u[0] & 1) * 0x1C;
            for (int i = 0; i < 7; i++) info[i] = le32(src + 4 * i);
            set_buffer(screen, info);
            u[1] = 0;
        }
    }

    void report() {
        uint64_t now = os::now_ns();
        if (!fps_since) fps_since = now;
        if (++vblanks % 300) return;  // a cada ~5 s
        double seconds = double(now - fps_since) / 1e9;
        fps_since = now;
        if (seconds <= 0) return;
        pica::Timing t = pica::take_timing();
        LOG("fps: %.1f  (por segundo: comandos %.0f ms, vertices %.0f ms para %lld, raster %.0f ms, transferencias "
            "%.0f ms, %lld listas)",
            frames_rendered / seconds, t.commands / 1e6 / seconds, t.vertices / 1e6 / seconds,
            (long long)(t.vertex_count / seconds), t.raster / 1e6 / seconds, t.transfer / 1e6 / seconds,
            (long long)(t.lists / seconds));
        LOG("vertices: %.0f desenhos/s, preparo %.0f ms/s, sombreamento paralelo %.0f ms/s, %lld/s sombreados na GPU",
            t.draws / seconds, t.setup / 1e6 / seconds, t.shade / 1e6 / seconds, (long long)(t.gpu_vertices / seconds));
        frames_rendered = 0;
        kernel::report_bursts(seconds);
        report_ipc(seconds);
        kernel::report_timers(seconds);
        LOG("audio: %.0f amostras decodificadas/s", audio::decoded_samples / seconds);
        audio::decoded_samples = 0;
        if (t.lists / seconds < 2) kernel::dump_threads();  // teste 08: o que cada thread do jogo espera quando para
        if (vblanks_merged) LOG("gsp: %u VBlanks juntados (fila do jogo atrasada)", vblanks_merged), vblanks_merged = 0;
        if (pica::gpu::active()) pica::gpu::report(seconds);
    }

    void present() {
        report();
        static const int widths[2] = {frontend::TOP_WIDTH, frontend::BOTTOM_WIDTH};
        for (int screen = 0; screen < 2; screen++) {
            if (!lcd[screen].addr) continue;
            uint32_t id, row0;
            if (pica::gpu::active() && pica::gpu::lcd_source(lcd[screen].addr, lcd[screen].stride, &id, &row0)) {
                frontend::present_gpu(screen, id, row0, widths[screen]);  // a imagem fica na GPU
                continue;
            }
            pixels.resize(size_t(widths[screen]) * frontend::SCREEN_HEIGHT);
            pica::read_lcd(lcd[screen].addr, lcd[screen].stride, lcd[screen].format, widths[screen], &pixels[0]);
            frontend::present(screen, &pixels[0], widths[screen], frontend::SCREEN_HEIGHT);
        }
        frontend::vblank_done();
    }

    void start_vblank() {
        if (vblank_started) return;
        vblank_started = true;
        Gsp *self = this;
        kernel::schedule_periodic(VBLANK_NS, [self]() {
            uint64_t t0 = os::now_ns();
            self->apply_swaps();
            self->present();
            self->raise(PDC0);
            self->raise(PDC1);
            kernel::cost_vblank.add(os::now_ns() - t0);
        });
    }

    // ---- comandos GX da fila na memoria compartilhada ----

    void memory_fill(uint32_t start, uint32_t value, uint32_t end, uint32_t control) {
        if (!start || end <= start) return;
        uint32_t width = (control >> 8) & 3;  // 0: 16 bits, 1/3: 24 bits, 2: 32 bits
        uint8_t *p = mem::ptr(vaddr(start)), *e = mem::ptr(vaddr(end));
        pica::vram_written(vaddr(start), end - start);  // Teste 14: antes e depois (ver RequestDma)
        if (width == 2) {
            for (; p + 4 <= e; p += 4) put32(p, value);
        } else if (width == 0) {
            for (; p + 2 <= e; p += 2) put16(p, value);
        } else {
            for (; p + 3 <= e; p += 3) {
                p[0] = uint8_t(value);
                p[1] = uint8_t(value >> 8);
                p[2] = uint8_t(value >> 16);
            }
        }
        pica::vram_written(vaddr(start), end - start);
    }

    // o trabalho da GPU roda com a trava do kernel solta, como a GPU real roda junto da CPU: esta thread continua a
    // atual do escalonador (nenhum outro codigo do jogo roda), mas os timers (audio, VBlank, entrada) mantem o ritmo
    static const int PICA_HW_THREAD = 4;  // nucleo 2, com os timers (4) e o audio (5), que quase so dormem

    void run_command(const uint32_t *c, os::Lock &lk) {
        // uma thread por vez dirige a GPU; esperar por ela nunca segura a trava do kernel
        if (!gx_lock.try_lock()) {
            lk.unlock();
            gx_lock.lock();
            lk.lock();
        }
        diag::set("gsp: comando GX", c[0] & 0xFF);
        switch (c[0] & 0xFF) {
        case 0x00:  // RequestDma(origem, destino, tamanho)
            if (pica::gpu::active()) pica::gpu::before_cpu_read(c[1], c[3]);
            // Teste 13: a textura da VRAM so e conferida de novo se algo a escreveu. Teste 14: carimbo antes e depois
            // da copia; so depois, a conferencia da thread do D3D no meio da copia via a pagina mudada sem carimbo
            pica::vram_written(c[2], c[3]);
            memmove(mem::ptr(c[2]), mem::ptr(c[1]), c[3]);
            pica::vram_written(c[2], c[3]);
            raise(DMA);
            break;
        case 0x01: {  // ProcessCommandList(endereco, tamanho, flags)
            if (command_lists++ == 0) LOG("gsp: primeira lista de comandos da GPU (%08x, %#x bytes)", c[1], c[2]);
            kernel::Thread *self = kernel::current_thread();
            kernel::release_cpu();
            lk.unlock();
            // Teste 12 (NSMB2-17): a lista roda na hardware thread 4 (nucleo 2), nao na 2 das threads do jogo. Com a
            // vez solta outra thread do jogo roda codigo; no mesmo hardware thread as duas se revezavam e o HW2
            // pedia mais de 100% (teste 11 no console: fase 1-1 a ~20 fps, "pica: desenho" ~80% do HW2)
            os::move_current_thread(PICA_HW_THREAD);
            pica::run_command_list(c[1], c[2]);
            os::move_current_thread(kernel::guest_hw_thread());
            diag::set("gsp: lista feita, esperando a trava");
            lk.lock();
            kernel::reacquire_cpu(lk, self);
            diag::set("gsp: lista feita");
            raise(P3D);
            break;
        }
        case 0x02:  // MemoryFill(inicio0, valor0, fim0, inicio1, valor1, fim1, controle)
            LOG_GPU("memory fill %08x-%08x = %08x, %08x-%08x = %08x", c[1], c[3], c[2], c[4], c[6], c[5]);
            memory_fill(c[1], c[2], c[3], c[7] & 0xFFFF);
            memory_fill(c[4], c[5], c[6], c[7] >> 16);
            if (pica::gpu::active()) {  // a GPU limpa as mesmas superficies
                pica::gpu::memory_filled(c[1], c[3], c[2], c[7] & 0xFFFF);
                pica::gpu::memory_filled(c[4], c[6], c[5], c[7] >> 16);
            }
            if (c[1]) raise(PSC0);
            if (c[4]) raise(PSC1);
            break;
        case 0x03:  // DisplayTransfer(entrada, saida, dimensoes de entrada, de saida, flags)
            pica::display_transfer(c[1], c[2], c[3], c[4], c[5]);
            raise(PPF);
            break;
        case 0x04:  // TextureCopy(entrada, saida, tamanho, linha/vao de entrada, de saida, flags)
            pica::texture_copy(c[1], c[2], c[3], c[4], c[5], c[6]);
            raise(PPF);
            break;
        case 0x05:  // FlushCacheRegions: sem caches aqui
            break;
        default:
            LOG("gsp: comando GX desconhecido %#x", c[0] & 0xFF);
        }
        gx_lock.unlock();
    }

    void process_queue(uint32_t thread, os::Lock &lk) {
        uint8_t *q = shm(0x800 + thread * 0x200);
        uint8_t index = q[0], count = q[1];
        for (uint8_t i = 0; i < count; i++) {
            uint32_t c[8];
            const uint8_t *src = q + 0x20 + ((index + i) % 15) * 0x20;
            for (int w = 0; w < 8; w++) c[w] = le32(src + 4 * w);
            run_command(c, lk);
        }
        q[0] = uint8_t((index + count) % 15);
        q[1] = 0;
    }

    void handle(Request &req) override {
        switch (req.id()) {
        case 0x0001: {  // WriteHWRegs(deslocamento, tamanho, dados num buffer estatico)
            uint32_t base = req.arg(0), size = req.arg(1), src = req.arg(3);
            LOG_GPU("WriteHWRegs %#x (%u bytes): %08x", base, size, mem::read32(src));
            for (uint32_t i = 0; i < size; i += 4) regs[REG_BASE + base + i] = mem::read32(src + i);
            req.reply(1, 0);
            break;
        }
        case 0x0002: {  // WriteHWRegsWithMask(deslocamento, tamanho, dados, mascara)
            uint32_t base = req.arg(0), size = req.arg(1), data = req.arg(3), mask = req.arg(5);
            for (uint32_t i = 0; i < size; i += 4) {
                uint32_t &r = regs[REG_BASE + base + i], m = mem::read32(mask + i);
                r = (r & ~m) | (mem::read32(data + i) & m);
            }
            req.reply(1, 0);
            break;
        }
        case 0x0004: {  // ReadHWRegs(deslocamento, tamanho) -> buffer estatico
            uint32_t base = req.arg(0), size = std::min<uint32_t>(req.arg(1), 0x80);
            uint8_t data[0x80];
            memset(data, 0, sizeof(data));
            for (uint32_t i = 0; i + 4 <= size; i += 4) put32(data + i, regs[REG_BASE + base + i]);
            Request::Response r = req.reply(1, 2);
            req.push_static_buffer(r, 0, data, size);
            break;
        }
        case 0x0005:  // SetBufferSwap(tela, informacao do framebuffer)
            set_buffer(req.arg(0), &req.in[2]);
            req.reply(1, 0);
            break;
        case 0x0008:  // FlushDataCache(endereco, tamanho, processo)
        case 0x0009:  // InvalidateDataCache
        case 0x000A:  // RegisterInterruptEvents
        case 0x000B:  // SetLcdForceBlack
        case 0x0010:  // SetAxiConfigQoSMode
        case 0x0014:  // UnregisterInterruptRelayQueue
        case 0x0016:  // AcquireRight
        case 0x0017:  // ReleaseRight
        case 0x0019:  // SaveVramSysArea
        case 0x001A:  // RestoreVramSysArea
        case 0x001E:  // SetLedForceOff
        case 0x001F:  // SetInternalPriorities
            req.reply(1, 0);
            break;
        case 0x000C:  // TriggerCmdReqQueue
            for (uint32_t t = 0; t < threads; t++) process_queue(t, *req.lock);
            req.reply(1, 0);
            break;
        case 0x0013: {  // RegisterInterruptRelayQueue(flags, evento) -> indice da thread, memoria compartilhada
            uint32_t t = threads < 4 ? threads++ : 3;
            events[t] = kernel::get<kernel::Event>(req.arg(2));
            Request::Response r = req.reply(2, 2, RESULT_FIRST_INIT);
            r.push(t);
            r.push_handle(kernel::add_handle(shared));
            start_vblank();
            break;
        }
        case 0x0018: {  // ImportDisplayCaptureInfo -> por tela: esquerdo, direito, formato, passo
            Request::Response r = req.reply(9, 0);
            for (int i = 0; i < 2; i++) {
                r.push(lcd[i].addr);
                r.push(lcd[i].addr);
                r.push(lcd[i].format);
                r.push(lcd[i].stride);
            }
            break;
        }
        default:
            unimplemented(*this, req);
        }
    }
};

}  // namespace

void register_gsp() { register_service("gsp::Gpu", std::make_shared<Gsp>()); }

}  // namespace hle
