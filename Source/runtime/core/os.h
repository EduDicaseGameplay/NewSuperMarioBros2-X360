#pragma once
// Camada de sistema comum ao PC e ao Xbox 360, so com a API Win32 que o XDK tambem tem (sem <thread>/<mutex>,
// que o VS2010 nao traz). Caminhos sempre com barra invertida (licao SOR-4 da base).
#include "base.h"

namespace os {

struct Mutex {
    CRITICAL_SECTION cs;
    Mutex() { InitializeCriticalSection(&cs); }
    ~Mutex() { DeleteCriticalSection(&cs); }
    void lock() { EnterCriticalSection(&cs); }
    void unlock() { LeaveCriticalSection(&cs); }
    bool try_lock() { return TryEnterCriticalSection(&cs) != 0; }

private:
    Mutex(const Mutex &);
    Mutex &operator=(const Mutex &);
};

// equivalente ao std::unique_lock
struct Lock {
    Mutex *m;
    bool held;
    explicit Lock(Mutex &mu) : m(&mu), held(true) { m->lock(); }
    ~Lock() {
        if (held) m->unlock();
    }
    void lock() {
        m->lock();
        held = true;
    }
    void unlock() {
        held = false;
        m->unlock();
    }

private:
    Lock(const Lock &);
    Lock &operator=(const Lock &);
};

struct Event {
    HANDLE h;
    explicit Event(bool manual_reset = false) : h(CreateEventA(NULL, manual_reset, FALSE, NULL)) {}
    ~Event() { CloseHandle(h); }
    void set() { SetEvent(h); }
    void reset() { ResetEvent(h); }
    // true = sinalizado; false = tempo esgotado
    bool wait(uint32_t ms) { return WaitForSingleObject(h, ms == 0xFFFFFFFFu ? INFINITE : ms) == WAIT_OBJECT_0; }

private:
    Event(const Event &);
    Event &operator=(const Event &);
};

// thread do host; hw_thread < 0 = qualquer (no Xbox, 0-5 fixa o hardware thread)
void start_thread(void (*fn)(void *), void *arg, uint32_t stack_bytes, int hw_thread, int priority, const char *name);
// Xbox: muda a thread atual para outra hardware thread (0-5); no PC nao faz nada
void move_current_thread(int hw_thread);
// NSMB2-26: termina a thread do host atual ali mesmo (a pilha volta para o sistema). Os destrutores do C++ que estao
// na pilha nao rodam: so para quando nada mais nela importa (thread do jogo que saiu, sem trava presa)
void exit_current_thread();

// roda fn(arg); no Xbox, com excecao: relatorio no log (crash_filter) e a thread fica parada
void run_guarded(void (*fn)(void *), void *arg, const char *name);

uint64_t now_ns();
void sleep_ms(uint32_t ms);

// ---- arquivos ----
struct File {
    HANDLE h;
    File() : h(INVALID_HANDLE_VALUE) {}
    ~File() { close(); }
    bool open_read(const std::string &path);
    bool open_rw(const std::string &path, bool create);
    bool is_open() const { return h != INVALID_HANDLE_VALUE; }
    void close();
    uint32_t read_at(uint64_t off, void *dst, uint32_t n);
    uint32_t write_at(uint64_t off, const void *src, uint32_t n);
    uint64_t size();
    bool set_size(uint64_t n);
    void flush();

private:
    File(const File &);
    File &operator=(const File &);
};

struct DirEntry {
    std::string name;
    bool dir;
    uint64_t size;
};

bool exists(const std::string &path);
bool is_dir(const std::string &path);
bool make_dirs(const std::string &path);
bool remove_file(const std::string &path);
bool remove_tree(const std::string &path);
bool rename_path(const std::string &from, const std::string &to);
std::vector<DirEntry> list_dir(const std::string &path);
bool read_file(const std::string &path, std::vector<uint8_t> &out);
bool write_file(const std::string &path, const void *data, size_t n);
std::string join(const std::string &a, const std::string &b);
std::string parent(const std::string &path);
// pasta dos dados do port: Xbox "game:\", PC a pasta do executavel (ou NSMB2_DATA_DIR)
std::string data_dir();

}  // namespace os
