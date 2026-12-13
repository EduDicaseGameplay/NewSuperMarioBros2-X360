// O ar entre dois aparelhos: UDP ponto a ponto (teste 23, NSMB2-28).
//
// Configuracao em nsmb2_online.txt na pasta do jogo (sem o arquivo valem os padroes, e a mesma rede ja funciona):
//   online=1                 0 desliga (o jogo volta a so procurar, sem ninguem por perto)
//   parceiro=200.100.50.25   IP do outro aparelho; sem ele, procura na rede de casa (os 254 enderecos da mesma rede)
//   porta=47340              porta UDP deste aparelho (pela internet, quem recebe abre essa porta no roteador). A
//                            mesma do online do Strikers X360: quem ja abriu para ele nao precisa abrir outra
//   porta_parceiro=47340     porta do outro (so muda para dois jogos no mesmo PC)
//
// Cada aparelho manda OLA ao parceiro (ou a rede toda) a cada segundo ate alguem responder. Quem recebe um pacote
// valido fica com o endereco de origem dele como parceiro: pela internet basta um lado abrir a porta, e o outro
// entra pelo IP publico (a resposta volta pelo caminho que o roteador dele abriu). Sem nada do parceiro por 10 s, ele
// conta como saido e a procura recomeca. Pacote: "NSM2", versao, tipo, e no tipo QUADRO o quadro do UDS como esta.
//
// No Xbox 360 a rede abre como no online do Super Mario Strikers X360 (provado no console): funcoes do xam.xex por
// numero, contexto "titulo" e socket sem criptografia (opcao 0x5801); se recusada, contexto "sistema". No PC, Winsock.
#include "air.h"
#include "../core/log.h"
#include "../core/os.h"

#if defined(_XBOX)
#include <winsockx.h>
extern "C" DWORD XexGetModuleHandle(PSZ moduleName, PHANDLE hand);
extern "C" DWORD XexGetProcedureAddress(HANDLE hand, DWORD dwOrdinal, PVOID Address);
#else
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#endif

namespace net {
namespace {

const uint8_t MAGIC[4] = {'N', 'S', 'M', '2'};
const uint8_t VERSION = 1;
const uint8_t T_HELLO = 1, T_ACK = 2, T_FRAME = 3;
const size_t HEAD = 6;
const uint32_t HELLO_MS = 1000;  // procura e "ainda estou aqui"
const uint32_t GONE_MS = 10000;  // silencio depois do qual o parceiro conta como saido
const uint32_t REPORT_MS = 30000;
const size_t MAX_PACKET = 2048;
const int SCAN_BURST = 8;  // enderecos por chamada na procura (a cada 2 ms): a rede toda em ~64 ms, sem encher o envio

uint32_t now_ms() { return uint32_t(os::now_ns() / 1000000ull); }

// ------------------------------------------------------------------ sockets (Xbox: xam.xex por numero; PC: Winsock)
#if defined(_XBOX)
const DWORD XNC_TITLE = 1, XNC_SYSAPP = 2, NETDLL_VERSION = 0x20530800;
DWORD g_xnc = XNC_TITLE;
typedef int(__cdecl *FnXNetStartupOld)(DWORD, XNetStartupParams *);
typedef int(__cdecl *FnXNetStartupNew)(DWORD, XNetStartupParams *, DWORD);
typedef int(__cdecl *FnWSAStartupOld)(DWORD, WORD, WSADATA *);
typedef int(__cdecl *FnWSAStartupNew)(DWORD, WORD, WSADATA *, DWORD);
typedef SOCKET(__cdecl *FnSocket)(DWORD, int, int, int);
typedef int(__cdecl *FnClose)(DWORD, SOCKET);
typedef int(__cdecl *FnIoctl)(DWORD, SOCKET, long, u_long *);
typedef int(__cdecl *FnSetOpt)(DWORD, SOCKET, int, int, const char *, int);
typedef int(__cdecl *FnBind)(DWORD, SOCKET, const sockaddr *, int);
typedef int(__cdecl *FnRecvFrom)(DWORD, SOCKET, char *, int, int, sockaddr *, int *);
typedef int(__cdecl *FnSendTo)(DWORD, SOCKET, const char *, int, int, const sockaddr *, int);
typedef int(__cdecl *FnWSAError)(void);
typedef DWORD(__cdecl *FnXnAddr)(DWORD, XNADDR *);
FnXNetStartupOld x_xnet_old;
FnXNetStartupNew x_xnet_new;
FnWSAStartupOld x_wsa_old;
FnWSAStartupNew x_wsa_new;
FnSocket x_socket;
FnClose x_close;
FnIoctl x_ioctl;
FnSetOpt x_setopt;
FnBind x_bind;
FnRecvFrom x_recvfrom;
FnSendTo x_sendto;
FnWSAError x_error;
FnXnAddr x_xnaddr;

DWORD proc(HANDLE h, DWORD ord) {
    DWORD p = 0;
    return XexGetProcedureAddress(h, ord, &p) == 0 ? p : 0;
}

bool resolve() {
    HANDLE h = 0;
    if (XexGetModuleHandle((PSZ) "xam.xex", &h) != 0 || !h) return false;
    x_wsa_old = (FnWSAStartupOld)proc(h, 0x01);
    x_socket = (FnSocket)proc(h, 0x03);
    x_close = (FnClose)proc(h, 0x04);
    x_ioctl = (FnIoctl)proc(h, 0x06);
    x_setopt = (FnSetOpt)proc(h, 0x07);
    x_bind = (FnBind)proc(h, 0x0B);
    x_recvfrom = (FnRecvFrom)proc(h, 0x14);
    x_sendto = (FnSendTo)proc(h, 0x18);
    x_error = (FnWSAError)proc(h, 0x1B);
    x_wsa_new = (FnWSAStartupNew)proc(h, 0x24);
    x_xnet_old = (FnXNetStartupOld)proc(h, 0x33);
    x_xnet_new = (FnXNetStartupNew)proc(h, 0x50);
    x_xnaddr = (FnXnAddr)proc(h, 0x49);  // XNetGetTitleXnAddr: o IP deste console
    return (x_xnet_old || x_xnet_new) && (x_wsa_old || x_wsa_new) && x_socket && x_close && x_ioctl && x_setopt &&
           x_bind && x_recvfrom && x_sendto && x_error;
}

bool startup(DWORD xnc) {
    XNetStartupParams p;
    memset(&p, 0, sizeof(p));
    p.cfgSizeOfStruct = sizeof(p);
    p.cfgFlags = XNET_STARTUP_BYPASS_SECURITY;
    int e = xnc == XNC_SYSAPP && x_xnet_old ? x_xnet_old(xnc, &p)
            : x_xnet_new                     ? x_xnet_new(xnc, &p, NETDLL_VERSION)
                                             : x_xnet_old(xnc, &p);
    if (e) {
        LOG("online: XNetStartup falhou (contexto %u, erro %d)", unsigned(xnc), e);
        return false;
    }
    WSADATA w;
    e = x_wsa_new ? x_wsa_new(xnc, MAKEWORD(2, 2), &w, xnc == XNC_SYSAPP ? 2 : NETDLL_VERSION)
                  : x_wsa_old(xnc, MAKEWORD(2, 2), &w);
    if (e) {
        LOG("online: WSAStartup falhou (contexto %u, erro %d)", unsigned(xnc), e);
        return false;
    }
    return true;
}

int sock_error() { return x_error(); }
int sock_send(SOCKET s, const void *p, int n, const sockaddr_in &to) {
    return x_sendto(g_xnc, s, (const char *)p, n, 0, (const sockaddr *)&to, sizeof(to));
}
int sock_recv(SOCKET s, void *p, int n, sockaddr_in &from) {
    int len = sizeof(from);
    return x_recvfrom(g_xnc, s, (char *)p, n, 0, (sockaddr *)&from, &len);
}
void sock_close(SOCKET s) { x_close(g_xnc, s); }

// o IP deste aparelho na rede de casa (zeros enquanto o DHCP nao respondeu)
void local_ip(uint8_t ip[4]) {
    XNADDR me;
    memset(&me, 0, sizeof(me));
    if (x_xnaddr) x_xnaddr(g_xnc, &me);
    memcpy(ip, &me.ina, 4);
}

SOCKET open_socket(uint16_t port) {
    if (!resolve()) {
        LOG("online: funcoes de rede do xam.xex nao encontradas");
        return INVALID_SOCKET;
    }
    SOCKET s = INVALID_SOCKET;
    for (int attempt = 0; attempt < 2; attempt++) {
        g_xnc = attempt == 0 ? XNC_TITLE : XNC_SYSAPP;
        if (!startup(g_xnc)) return INVALID_SOCKET;
        s = x_socket(g_xnc, AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) {
            LOG("online: socket falhou (contexto %u, wsa %d)", unsigned(g_xnc), x_error());
            return INVALID_SOCKET;
        }
        BOOL raw = TRUE;
        if (x_setopt(g_xnc, s, SOL_SOCKET, 0x5801, (const char *)&raw, sizeof(raw)) == 0) break;
        int err = x_error();
        LOG("online: opcao 0x5801 recusada (contexto %u, wsa %d)", unsigned(g_xnc), err);
        if (attempt == 0 && err == 10013) {  // WSAEACCES: tenta como sistema
            x_close(g_xnc, s);
            s = INVALID_SOCKET;
            continue;
        }
        break;  // segue sem ela (no Xenia a opcao nao existe)
    }
    int buf = 128 * 1024;
    x_setopt(g_xnc, s, SOL_SOCKET, SO_RCVBUF, (const char *)&buf, sizeof(buf));
    x_setopt(g_xnc, s, SOL_SOCKET, SO_SNDBUF, (const char *)&buf, sizeof(buf));
    sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(port);
    if (x_bind(g_xnc, s, (sockaddr *)&a, sizeof(a)) != 0) {
        LOG("online: porta %u ocupada ou recusada (wsa %d)", unsigned(port), x_error());
        x_close(g_xnc, s);
        return INVALID_SOCKET;
    }
    u_long nb = 1;
    x_ioctl(g_xnc, s, FIONBIO, &nb);
    LOG("online: UDP %u aberto (contexto %u)", unsigned(port), unsigned(g_xnc));
    return s;
}
#else
int sock_error() { return WSAGetLastError(); }
int sock_send(SOCKET s, const void *p, int n, const sockaddr_in &to) {
    return sendto(s, (const char *)p, n, 0, (const sockaddr *)&to, sizeof(to));
}
int sock_recv(SOCKET s, void *p, int n, sockaddr_in &from) {
    int len = sizeof(from);
    return recvfrom(s, (char *)p, n, 0, (sockaddr *)&from, &len);
}
void sock_close(SOCKET s) { closesocket(s); }

// o IP deste PC na rede de casa: o endereco de saida para a internet (nada e enviado; so escolhe a interface)
void local_ip(uint8_t ip[4]) {
    memset(ip, 0, 4);
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return;
    sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(53);
    to.sin_addr.s_addr = htonl(0x08080808);
    sockaddr_in me;
    int len = sizeof(me);
    if (connect(s, (const sockaddr *)&to, sizeof(to)) == 0 && getsockname(s, (sockaddr *)&me, &len) == 0)
        memcpy(ip, &me.sin_addr, 4);
    closesocket(s);
}

SOCKET open_socket(uint16_t port) {
    WSADATA w;
    if (WSAStartup(MAKEWORD(2, 2), &w) != 0) {
        LOG("online: WSAStartup falhou");
        return INVALID_SOCKET;
    }
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return INVALID_SOCKET;
    int buf = 128 * 1024;
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char *)&buf, sizeof(buf));
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, (const char *)&buf, sizeof(buf));
    // sem isso o Windows devolve WSAECONNRESET no recvfrom quando um envio anterior nao achou ninguem na porta
    DWORD off = 0, ret = 0;
    WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof(off), NULL, 0, &ret, NULL, NULL);
    sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(port);
    if (bind(s, (sockaddr *)&a, sizeof(a)) != 0) {
        LOG("online: porta %u ocupada ou recusada (wsa %d)", unsigned(port), WSAGetLastError());
        closesocket(s);
        return INVALID_SOCKET;
    }
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    LOG("online: UDP %u aberto", unsigned(port));
    return s;
}
#endif

// ------------------------------------------------------------------ estado
struct State {
    bool tried, open, active;
    int scan_next;  // proximo endereco da procura na rede de casa (255: volta terminada)
    SOCKET sock;
    uint16_t port, peer_port;
    uint8_t fixed_ip[4];  // parceiro= do arquivo (zeros: procurar na rede de casa)
    bool have_peer;
    sockaddr_in peer;
    uint32_t last_rx, last_hello, last_report, found_at;
    uint32_t tx, rx, tx_frames, rx_frames, rx_other, errors;
    int last_error;
    State()
        : tried(false), open(false), active(false), scan_next(255), sock(INVALID_SOCKET), port(47340), peer_port(47340), have_peer(false), last_rx(0),
          last_hello(0), last_report(0), found_at(0), tx(0), rx(0), tx_frames(0), rx_frames(0), rx_other(0), errors(0),
          last_error(0) {
        memset(fixed_ip, 0, sizeof(fixed_ip));
        memset(&peer, 0, sizeof(peer));
    }
};
State g;
os::Mutex g_mutex;  // air_send vem das threads do jogo e air_recv da thread dos timers

sockaddr_in make_addr(const uint8_t ip[4], uint16_t port) {
    sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    memcpy(&a.sin_addr, ip, 4);
    a.sin_port = htons(port);
    return a;
}
void ip_of(const sockaddr_in &a, uint8_t ip[4]) { memcpy(ip, &a.sin_addr, 4); }
uint16_t port_of(const sockaddr_in &a) { return ntohs(a.sin_port); }
bool same(const sockaddr_in &a, const sockaddr_in &b) {
    return memcmp(&a.sin_addr, &b.sin_addr, 4) == 0 && a.sin_port == b.sin_port;
}

void send_packet(const sockaddr_in &to, uint8_t type, const void *body, size_t n) {
    uint8_t p[MAX_PACKET];
    if (HEAD + n > sizeof(p)) return;
    memcpy(p, MAGIC, 4);
    p[4] = VERSION;
    p[5] = type;
    if (n) memcpy(p + HEAD, body, n);
    if (sock_send(g.sock, p, int(HEAD + n), to) < 0) {
        g.errors++;
        g.last_error = sock_error();
    } else {
        g.tx++;
    }
}

// OLA ao parceiro do arquivo, ou o comeco de uma volta pelos 254 enderecos da rede de casa (scan_step continua)
void send_hellos() {
    if (g.fixed_ip[0]) send_packet(make_addr(g.fixed_ip, g.peer_port), T_HELLO, nullptr, 0);
    else g.scan_next = 1;
}
void scan_step() {
    if (g.scan_next >= 255) return;
    uint8_t ip[4];
    local_ip(ip);
    if (!ip[0]) {  // sem IP ainda (DHCP)
        g.scan_next = 255;
        return;
    }
    for (int n = 0; n < SCAN_BURST && g.scan_next < 255; g.scan_next++) {
        if (g.scan_next == ip[3]) continue;
        uint8_t t[4] = {ip[0], ip[1], ip[2], uint8_t(g.scan_next)};
        send_packet(make_addr(t, g.peer_port), T_HELLO, nullptr, 0);
        n++;
    }
}

void report(uint32_t now) {
    uint8_t me[4], p[4];
    local_ip(me);
    ip_of(g.peer, p);
    if (g.have_peer)
        LOG("online: parceiro %u.%u.%u.%u:%u ha %u s; enviados %u (%u quadros), recebidos %u (%u quadros), outros %u, "
            "erros %u (ultimo %d)",
            p[0], p[1], p[2], p[3], unsigned(port_of(g.peer)), (now - g.found_at) / 1000, g.tx, g.tx_frames, g.rx,
            g.rx_frames, g.rx_other, g.errors, g.last_error);
    else
        LOG("online: procurando o parceiro; IP deste aparelho %u.%u.%u.%u porta %u; enviados %u, recebidos %u, outros %u, "
            "erros %u (ultimo %d)",
            me[0], me[1], me[2], me[3], unsigned(g.port), g.tx, g.rx, g.rx_other, g.errors, g.last_error);
    // teste 23 pela internet: o amigo chamou o IP certo na porta 47350, que o roteador de quem recebia nao abria
    if (!g.have_peer && g.fixed_ip[0] && g.tx >= 20 && g.rx == 0)
        LOG("online: AVISO: %u chamadas para %u.%u.%u.%u porta %u e nenhuma resposta. Confira: o outro console esta em "
            "Dois Jogadores? O roteador dele encaminha a porta UDP %u para o IP do console dele? Esse e o IP publico "
            "da casa dele?",
            g.tx, g.fixed_ip[0], g.fixed_ip[1], g.fixed_ip[2], g.fixed_ip[3], unsigned(g.peer_port), unsigned(g.peer_port));
}

void read_config() {
    std::vector<uint8_t> text;
    std::string path = os::join(os::data_dir(), "nsmb2_online.txt");
    if (!os::read_file(path, text)) {
        LOG("online: sem %s; padroes (procura na rede de casa, porta %u)", path.c_str(), unsigned(g.port));
        return;
    }
    text.push_back(0);
    const char *s = (const char *)&text[0];
    bool on = true;
    while (*s) {
        char line[160];
        size_t n = 0;
        while (*s && *s != '\n' && n + 1 < sizeof(line)) line[n++] = *s++;
        while (*s && *s != '\n') s++;
        if (*s) s++;
        line[n] = 0;
        char k[32], v[96];
        if (sscanf(line, " %31[^= ] = %95s", k, v) != 2 || k[0] == '#') continue;
        if (!strcmp(k, "online")) on = atoi(v) != 0;
        else if (!strcmp(k, "porta")) g.port = uint16_t(atoi(v));
        else if (!strcmp(k, "porta_parceiro")) g.peer_port = uint16_t(atoi(v));
        else if (!strcmp(k, "parceiro")) {
            unsigned a, b, c, d;
            if (sscanf(v, "%u.%u.%u.%u", &a, &b, &c, &d) == 4 && a && a < 256 && b < 256 && c < 256 && d < 256) {
                g.fixed_ip[0] = uint8_t(a), g.fixed_ip[1] = uint8_t(b), g.fixed_ip[2] = uint8_t(c),
                g.fixed_ip[3] = uint8_t(d);
            }
        }
    }
    bool port_given = strstr((const char *)&text[0], "porta_parceiro") != nullptr;
    if (!port_given) g.peer_port = g.port;
    if (!on) g.tried = true;  // online=0: air_start devolve false sem abrir nada
    LOG("online: %s lido: %s, porta %u, parceiro %s", path.c_str(), on ? "ligado" : "desligado", unsigned(g.port),
        g.fixed_ip[0] ? "do arquivo" : "procurado na rede de casa");
}

}  // namespace

bool air_start() {
    os::Lock lk(g_mutex);
    if (g.tried) return g.open;
    read_config();
    if (g.tried) return false;  // desligado no arquivo
    g.tried = true;
    g.sock = open_socket(g.port);
    g.open = g.sock != INVALID_SOCKET;
    if (!g.open) {
        LOG("online: rede indisponivel; 2 jogadores sem ninguem por perto");
        return false;
    }
    uint8_t me[4];
    local_ip(me);
    if (g.fixed_ip[0])
        LOG("online: IP deste aparelho %u.%u.%u.%u; chamando o parceiro %u.%u.%u.%u porta %u", me[0], me[1], me[2], me[3],
            g.fixed_ip[0], g.fixed_ip[1], g.fixed_ip[2], g.fixed_ip[3], unsigned(g.peer_port));
    else
        LOG("online: IP deste aparelho %u.%u.%u.%u; procurando o parceiro na rede de casa (porta %u)", me[0], me[1], me[2],
            me[3], unsigned(g.peer_port));
    g.last_report = now_ms();
    return true;
}

void air_set_active(bool active) {
    os::Lock lk(g_mutex);
    if (g.open && active != g.active) LOG("online: %s", active ? "modo de 2 jogadores; procurando o parceiro" : "fora do modo de 2 jogadores");
    g.active = active;
    if (!active) g.scan_next = 255;
}

void air_send(const void *data, size_t size) {
    os::Lock lk(g_mutex);
    if (!g.open || !g.have_peer || size + HEAD > MAX_PACKET) return;
    send_packet(g.peer, T_FRAME, data, size);
    g.tx_frames++;
}

bool air_recv(std::vector<uint8_t> &frame) {
    os::Lock lk(g_mutex);
    if (!g.open) return false;
    uint32_t now = now_ms();
    if (g.have_peer && now - g.last_rx > GONE_MS) {
        uint8_t p[4];
        ip_of(g.peer, p);
        LOG("online: o parceiro %u.%u.%u.%u sumiu (%u s sem pacotes); procurando de novo", p[0], p[1], p[2], p[3],
            GONE_MS / 1000);
        g.have_peer = false;
    }
    if (g.active && now - g.last_hello >= HELLO_MS) {
        if (g.have_peer) send_packet(g.peer, T_HELLO, nullptr, 0);  // mantem o caminho aberto no roteador
        else send_hellos();
        g.last_hello = now;
    }
    if (g.active && !g.have_peer) scan_step();
    if (g.active && now - g.last_report >= REPORT_MS) {
        report(now);
        g.last_report = now;
    }
    for (;;) {
        uint8_t p[MAX_PACKET];
        sockaddr_in from;
        memset(&from, 0, sizeof(from));
        int n = sock_recv(g.sock, p, int(sizeof(p)), from);
        if (n < 0) {
            int e = sock_error();
            if (e != WSAEWOULDBLOCK && e != WSAECONNRESET) g.errors++, g.last_error = e;
            return false;
        }
        if (n < int(HEAD) || memcmp(p, MAGIC, 4) != 0 || p[4] != VERSION) {
            g.rx_other++;
            continue;
        }
        if (g.have_peer && !same(from, g.peer)) {
            g.rx_other++;  // um terceiro: o NSMB2 tem so dois jogadores
            continue;
        }
        g.rx++;
        g.last_rx = now;
        if (!g.have_peer) {
            g.have_peer = true;
            g.peer = from;
            g.found_at = now;
            uint8_t ip[4];
            ip_of(from, ip);
            LOG("online: parceiro encontrado em %u.%u.%u.%u porta %u", ip[0], ip[1], ip[2], ip[3],
                unsigned(port_of(from)));
        }
        if (p[5] == T_HELLO) {
            send_packet(g.peer, T_ACK, nullptr, 0);
        } else if (p[5] == T_FRAME) {
            frame.assign(p + HEAD, p + n);
            g.rx_frames++;
            return true;
        }
    }
}

}  // namespace net
