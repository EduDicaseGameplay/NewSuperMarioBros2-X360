// nwm::UDS: comunicacao sem fio local do 3DS. O modo de 2 jogadores do NSMB2 usa isso: cada jogador no seu console,
// com o seu cartucho, e os dois conversam pelo ar. Portado de runtime/src/hle/uds.cpp do Clockwork (MIT, (c) 2026
// watchmakerers), no dialeto do VS2010 (sem chrono, atomic, thread, for por intervalo nem captura inicializada) e com
// todos os numeros gravados byte a byte em little-endian (no Xbox o host e big-endian: o memcpy de um inteiro do
// original gravaria os bytes ao contrario na memoria do jogo).
//
// Teste 22 (NSMB2-27): ate o teste 21 este servico nem existia, e a primeira chamada (InitializeWithVersion, ao
// escolher 2 jogadores) parava o jogo com a tela vermelha. Agora ele responde como um console sem ninguem por perto
// (net/air.cpp ainda nao tem rede): hospedar funciona e o jogo fica esperando o segundo jogador; procurar nao acha
// ninguem. A logica de entrar, lista de jogadores e dados fica pronta para quando o ar ganhar rede.
#include "service.h"
#include "../core/log.h"
#include "../core/os.h"
#include "../kernel/kernel.h"
#include "../net/air.h"

#include <array>
#include <map>
#include <set>

namespace hle {
namespace {

const int SCAN_MS = 1000;     // quanto uma procura escuta, como no console (mais ou menos)
const int CONNECT_MS = 5000;  // quanto entrar espera o anfitriao (pedindo de novo nesse tempo)
const int BEACON_MS = 100;    // de quanto em quanto o anfitriao anuncia a rede
const int HERE_MS = 1000;     // de quanto em quanto o cliente avisa que continua ali
const int GONE_MS = 5000;     // silencio depois do qual o outro conta como saido
const uint64_t POLL_NS = 2000000;
const uint64_t SIGNAL_DELAY_NS = 20000000;  // mudanca de estado de uma chamada: sinalizada depois da resposta
const uint16_t BROADCAST = 0xFFFF;
const uint32_t NETWORK_INFO_SIZE = 0x108, NODE_INFO_SIZE = 0x28, MAX_NODES = 16;
const uint32_t ERR_NOT_FOUND = 0xC86113F2;

// o que GetConnectionStatus informa (3dbrew: ConnectionStatus)
const uint32_t NOT_CONNECTED = 3, CONNECTED_AS_HOST = 6, CONNECTED_AS_CLIENT = 9;
const uint32_t NO_REASON = 0, CONNECTION_ESTABLISHED = 1, CONNECTION_LOST = 4;

// mensagens no ar: tipo, MAC de quem manda, MAC do anfitriao da rede (zeros: nenhuma), depois o corpo
const uint8_t BEACON = 1, JOIN = 2, JOINED = 3, NODES = 4, LEAVE = 5, DATA = 6, HERE = 7;
const size_t HEADER = 13;

typedef std::array<uint8_t, 6> Mac;
typedef std::array<uint8_t, NODE_INFO_SIZE> NodeInfo;  // 3dbrew: NodeInfo; id do no em 0x20

uint64_t now_ms() { return os::now_ns() / 1000000ull; }
int ms_since(uint64_t t) { return int(now_ms() - t); }

Mac zero_mac() {
    Mac m;
    m.fill(0);
    return m;
}
NodeInfo zero_info() {
    NodeInfo n;
    n.fill(0);
    return n;
}

// SHA-1, para o hash que o jogo confere na informacao de rede do beacon
std::array<uint8_t, 20> sha1(const uint8_t *data, size_t size) {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    std::vector<uint8_t> m(data, data + size);
    m.push_back(0x80);
    while (m.size() % 64 != 56) m.push_back(0);
    for (int i = 7; i >= 0; i--) m.push_back(uint8_t(uint64_t(size) * 8 >> (i * 8)));
    for (size_t at = 0; at < m.size(); at += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; i++)
            w[i] = uint32_t(m[at + i * 4]) << 24 | uint32_t(m[at + i * 4 + 1]) << 16 | uint32_t(m[at + i * 4 + 2]) << 8 |
                   m[at + i * 4 + 3];
        for (int i = 16; i < 80; i++) {
            uint32_t v = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16];
            w[i] = v << 1 | v >> 31;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20) f = (b & c) | (~b & d), k = 0x5A827999;
            else if (i < 40) f = b ^ c ^ d, k = 0x6ED9EBA1;
            else if (i < 60) f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDC;
            else f = b ^ c ^ d, k = 0xCA62C1D6;
            uint32_t t = (a << 5 | a >> 27) + f + e + k + w[i];
            e = d, d = c, c = b << 30 | b >> 2, b = a, a = t;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
    }
    std::array<uint8_t, 20> out;
    for (int i = 0; i < 20; i++) out[i] = uint8_t(h[i / 4] >> (24 - (i % 4) * 8));
    return out;
}

// bytes little-endian, no PC e no Xbox
void put(std::vector<uint8_t> &v, const void *p, size_t n) {
    const uint8_t *b = static_cast<const uint8_t *>(p);
    v.insert(v.end(), b, b + n);
}
void put16(std::vector<uint8_t> &v, uint32_t x) {
    v.push_back(uint8_t(x));
    v.push_back(uint8_t(x >> 8));
}
void put32(std::vector<uint8_t> &v, uint32_t x) {
    put16(v, x);
    put16(v, x >> 16);
}
void put64(std::vector<uint8_t> &v, uint64_t x) {
    put32(v, uint32_t(x));
    put32(v, uint32_t(x >> 32));
}
uint16_t get16(const uint8_t *p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t get32(const uint8_t *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
void set32(uint8_t *p, uint32_t x) {
    p[0] = uint8_t(x), p[1] = uint8_t(x >> 8), p[2] = uint8_t(x >> 16), p[3] = uint8_t(x >> 24);
}

void tag(std::vector<uint8_t> &b, uint8_t id, const std::vector<uint8_t> &data) {
    b.push_back(id);
    b.push_back(uint8_t(data.size()));
    put(b, data.empty() ? nullptr : &data[0], data.size());
}
std::vector<uint8_t> bytes(const uint8_t *p, size_t n) { return std::vector<uint8_t>(p, p + n); }

// O corpo do quadro de beacon (depois do cabecalho 802.11) que um anfitriao mandaria no console: campos fixos, as
// tags padrao, depois as da Nintendo: informacao de rede (com o SHA-1) e a lista de jogadores
std::vector<uint8_t> beacon_body(const std::vector<uint8_t> &info, const std::vector<NodeInfo> &nodes) {
    static const uint8_t OUI[3] = {0x00, 0x1F, 0x32};
    std::vector<uint8_t> b;
    put64(b, os::now_ns() / 1000ull);  // carimbo de tempo (us)
    put16(b, 100);                     // intervalo do beacon (TU)
    put16(b, 0x0431);                  // capacidades
    tag(b, 0x00, std::vector<uint8_t>(8, 0));  // SSID (escondido)
    static const uint8_t rates[8] = {0x82, 0x84, 0x8B, 0x0C, 0x12, 0x96, 0x18, 0x24};
    tag(b, 0x01, bytes(rates, 8));             // taxas
    tag(b, 0x03, bytes(&info[6], 1));          // canal
    static const uint8_t tim[6] = {0, 2, 0, 0, 0, 0};
    tag(b, 0x05, bytes(tim, 6));               // mapa de trafego
    static const uint8_t always[7] = {0x00, 0x1F, 0x32, 20, 0x0A, 0x00, 0x00};
    tag(b, 0xDD, bytes(always, 7));            // Nintendo (sempre ali)
    // informacao de rede da Nintendo: a informacao de rede a partir do OUI, o SHA-1 sobre os dados desta tag (com o
    // hash zerado), tamanho e dados da aplicacao
    uint8_t app_size = std::min<uint8_t>(info[0x3F], 0xC8);
    std::vector<uint8_t> net(info.begin() + 0xC, info.begin() + 0xC + 0x1F);
    net.resize(0x1F + 20, 0);
    net.push_back(app_size);
    put(net, &info[0x40], app_size);
    std::array<uint8_t, 20> hash = sha1(&net[0], net.size());
    std::copy(hash.begin(), hash.end(), net.begin() + 0x1F);
    tag(b, 0xDD, net);
    // lista de jogadores da Nintendo (cifrada no console; DecryptBeaconData abaixo le como esta): oito por tag, cada um
    // com a semente do codigo de amigo, o nome e o id do no
    for (size_t first = 0, part = 0; first < nodes.size() && part < 2; first += 8, part++) {
        std::vector<uint8_t> list;
        put(list, OUI, 3);
        list.push_back(uint8_t(24 + part));
        for (size_t i = first; i < std::min(nodes.size(), first + 8); i++) {
            put(list, &nodes[i][0], 0x1C);    // semente do codigo de amigo, nome
            put(list, &nodes[i][0x20], 2);    // id do no
        }
        tag(b, 0xDD, list);
    }
    return b;
}

struct Uds : Service {
    std::shared_ptr<kernel::Event> connection_event;

    struct Packet {
        uint16_t from;
        std::vector<uint8_t> data;
    };
    struct Binding {
        uint8_t channel;
        uint16_t from;  // so os pacotes desse no (BROADCAST: de qualquer um)
        uint32_t capacity, queued;
        std::deque<Packet> packets;
        std::shared_ptr<kernel::Event> event;
        Binding() : channel(0), from(BROADCAST), capacity(0), queued(0) {}
    };
    std::map<uint32_t, Binding> binds;  // pelo id da ligacao

    struct Node {
        bool here;
        Mac mac;
        NodeInfo info;
        uint64_t seen;
        Node() : here(false), mac(zero_mac()), info(zero_info()), seen(0) {}
    };
    struct Seen {  // uma rede que alguem anunciou
        std::vector<uint8_t> info;
        std::vector<NodeInfo> nodes;
        uint64_t when;
        Seen() : when(0) {}
    };

    Mac me;
    NodeInfo my_info;
    uint32_t status, reason;
    uint16_t node_id;        // o nosso, numa rede (o anfitriao e o 1)
    uint16_t changed_nodes;  // nos que entraram ou sairam desde a ultima pergunta do jogo (bits)
    Node nodes[MAX_NODES];   // pelo id do no - 1
    Mac host;                // o anfitriao da rede (nos, hospedando)
    std::vector<uint8_t> network_info;  // a rede em que estamos (3dbrew: NetworkInfo, 0x108 bytes)
    std::vector<uint8_t> passphrase;
    std::map<Mac, Seen> beacons;
    uint64_t last_beacon, last_here, host_seen;
    bool polling;
    // entrando: o anfitriao a quem pedimos e a resposta (0: nenhuma ainda, id do no, ou -1: recusado)
    bool joining;
    volatile int join_answer;
    volatile bool got_nodes;  // e a lista dele, com a gente dentro
    uint32_t session;         // conta as redes, para um "conectado" atrasado saber que e velho
    bool join_deferred;
    // para o log: os comandos vistos e o ultimo estado que o jogo leu
    std::set<uint32_t> seen_commands;
    uint32_t last_status[5];
    int sent, received;
    uint32_t scans, last_entries;  // procuras feitas e redes achadas na ultima (o log so mostra mudancas)

    Uds()
        : Service("nwm::UDS"), connection_event(std::make_shared<kernel::Event>(kernel::RESET_ONESHOT,
                                                                                "UDS connection status")),
          me(zero_mac()), my_info(zero_info()), status(NOT_CONNECTED), reason(NO_REASON), node_id(0),
          changed_nodes(0), host(zero_mac()), last_beacon(0), last_here(0), host_seen(0), polling(false),
          joining(false), join_answer(0), got_nodes(false), session(0), join_deferred(false), sent(0), received(0), scans(0),
          last_entries(0xFFFFFFFF) {
        memset(last_status, 0, sizeof(last_status));
    }

    // o buffer estatico numero `n` (0 = o primeiro) que o jogo mandou, depois dos normais
    bool in_static(const Request &req, int n, uint32_t &addr, uint32_t &size) {
        uint32_t translates = req.header() & 0x3F, at = 1 + req.normal_count(), end = at + translates;
        for (int found = 0; at < end && at + 1 < 64;) {
            uint32_t d = req.in[at];
            if ((d & 0xF) == 0x2) {  // buffer estatico: tamanho << 14 | id << 10 | 2
                if (found++ == n) {
                    size = d >> 14, addr = req.in[at + 1];
                    return true;
                }
                at += 2;
            } else if ((d & 0xE) == 0) {
                at += (d >> 26) + 2;  // handles
            } else {
                at += 2;
            }
        }
        return false;
    }

    // o buffer mapeado que o jogo mandou (descritor & 0xE == 0xC: gravado por nos), depois dos normais
    bool out_buffer(const Request &req, uint32_t &addr, uint32_t &size) {
        uint32_t translates = req.header() & 0x3F, at = 1 + req.normal_count();
        for (uint32_t i = 0; i + 1 < translates + 1 && at + 1 < 64; i++, at++) {
            uint32_t d = req.in[at];
            if ((d & 0xE) == 0xC || (d & 0xE) == 0xA) {
                size = d >> 4, addr = req.in[at + 1];
                return true;
            }
            if ((d & 0xE) == 0x0) at += (d >> 26) + 1;  // handles
            else at++;                                   // outro buffer: uma palavra de endereco
        }
        return false;
    }

    void log_call(const Request &req, const char *what) {
        std::string args;
        for (uint32_t i = 0; i < std::min<uint32_t>(req.normal_count(), 8); i++) {
            char buf[12];
            _snprintf(buf, sizeof(buf), " %08x", req.arg(int(i)));
            buf[sizeof(buf) - 1] = 0;
            args += buf;
        }
        LOG("uds: %s (%#06x)%s", what, req.id(), args.c_str());
    }

    static std::string mac_text(const Mac &m) {
        char buf[20];
        _snprintf(buf, sizeof(buf), "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
        buf[sizeof(buf) - 1] = 0;
        return buf;
    }

    uint16_t node_bitmask() const {
        uint16_t mask = 0;
        for (uint32_t i = 0; i < MAX_NODES; i++)
            if (nodes[i].here) mask |= uint16_t(1u << i);
        return mask;
    }
    uint8_t max_nodes() const { return network_info.size() > 0x1D ? network_info[0x1D] : 0; }
    // os bits de atributo da rede (big-endian na informacao de rede); UpdateNetworkAttribute muda
    uint16_t attributes() const {
        return network_info.size() > 0x17 ? uint16_t(network_info[0x16] << 8 | network_info[0x17]) : 0;
    }
    // o bit 1 deixa novos jogadores de fora: o jogo liga ate o lado dele da rede ficar pronto e desliga para deixar
    // entrar
    static const uint16_t ATTR_NO_NEW_PLAYERS = 0x0002;
    std::vector<NodeInfo> node_list() const {
        std::vector<NodeInfo> list;
        for (uint32_t i = 0; i < MAX_NODES; i++)
            if (nodes[i].here) list.push_back(nodes[i].info);
        return list;
    }
    void clear_nodes() {
        for (uint32_t i = 0; i < MAX_NODES; i++) nodes[i] = Node();
    }

    void set_status(uint32_t s, uint16_t node, uint32_t why) {
        status = s, node_id = node, reason = why;
        connection_event->signal();
    }

    // sinaliza a mudanca de estado depois que a chamada voltou, como no console (o jogo se marca como conectando ou
    // hospedando quando a chamada volta, e ignora um "estabelecido" que chegue antes)
    void signal_after_reply() {
        uint32_t now = session;
        Uds *self = this;
        kernel::schedule_timer(SIGNAL_DELAY_NS, [self, now]() {
            if (self->session == now && self->status != NOT_CONNECTED) self->connection_event->signal();
        });
    }

    void send(uint8_t type, const Mac &to, const std::vector<uint8_t> &body = std::vector<uint8_t>()) {
        std::vector<uint8_t> m;
        m.push_back(type);
        put(m, &me[0], 6);
        put(m, &to[0], 6);
        if (!body.empty()) put(m, &body[0], body.size());
        net::air_send(&m[0], m.size());
    }

    void send_nodes() {
        std::vector<uint8_t> body;
        put16(body, node_bitmask());
        for (uint32_t i = 0; i < MAX_NODES; i++)
            if (nodes[i].here) put(body, &nodes[i].mac[0], 6), put(body, &nodes[i].info[0], NODE_INFO_SIZE);
        send(NODES, me, body);
    }

    void send_beacon() {
        std::vector<uint8_t> body = network_info;
        std::vector<NodeInfo> list = node_list();
        body.push_back(uint8_t(list.size()));
        for (size_t i = 0; i < list.size(); i++) put(body, &list[i][0], NODE_INFO_SIZE);
        send(BEACON, me, body);
        last_beacon = now_ms();
    }

    // esquece a rede (ela fechou, saimos, ou ficou em silencio)
    void leave_network(uint32_t why) {
        session++;
        changed_nodes = node_bitmask();
        clear_nodes();
        network_info.clear();
        host = zero_mac(), joining = false;
        for (std::map<uint32_t, Binding>::iterator it = binds.begin(); it != binds.end(); ++it)
            it->second.packets.clear(), it->second.queued = 0;
        set_status(NOT_CONNECTED, 0, why);
    }

    void remove_node(uint32_t i) {
        LOG("uds: no %u (%s) saiu", i + 1, mac_text(nodes[i].mac).c_str());
        nodes[i] = Node();
        changed_nodes |= uint16_t(1u << i);
        network_info[0x1C] = uint8_t(node_list().size());
        send_nodes();
        connection_event->signal();
    }

    // a resposta do anfitriao a quem quer entrar
    void handle_join(const Mac &from, const uint8_t *body, size_t size) {
        if (status != CONNECTED_AS_HOST || size < NODE_INFO_SIZE + 1) return;
        // ainda nao deixando entrar: sem resposta, e o outro pede de novo
        if (attributes() & ATTR_NO_NEW_PLAYERS) {
            if (!join_deferred) LOG("uds: %s pediu para entrar; ainda nao deixando", mac_text(from).c_str());
            join_deferred = true;
            return;
        }
        join_deferred = false;
        uint8_t pass_size = body[NODE_INFO_SIZE];
        std::vector<uint8_t> pass(body + NODE_INFO_SIZE + 1,
                                  body + std::min<size_t>(size, NODE_INFO_SIZE + 1 + pass_size));
        int id = 0;
        for (uint32_t i = 0; i < MAX_NODES; i++)
            if (nodes[i].here && nodes[i].mac == from) id = int(i + 1);  // pediu de novo: o mesmo no
        if (!id && pass == passphrase)
            for (uint32_t i = 1; i < max_nodes() && i < MAX_NODES; i++)
                if (!nodes[i].here) {
                    id = int(i + 1);
                    Node &n = nodes[i];
                    n.here = true, n.mac = from, n.seen = now_ms();
                    memcpy(&n.info[0], body, NODE_INFO_SIZE);
                    n.info[0x20] = uint8_t(id), n.info[0x21] = 0;
                    changed_nodes |= uint16_t(1u << i);
                    network_info[0x1C] = uint8_t(node_list().size());
                    LOG("uds: %s entrou como no %d", mac_text(from).c_str(), id);
                    reason = CONNECTION_ESTABLISHED;
                    connection_event->signal();
                    break;
                }
        if (!id) LOG("uds: %s nao entrou (%s)", mac_text(from).c_str(), pass == passphrase ? "cheia" : "senha errada");
        std::vector<uint8_t> answer;
        put16(answer, uint16_t(id));
        send(JOINED, from, answer);
        if (id) send_nodes();
    }

    // a lista de jogadores do anfitriao, num cliente
    void handle_nodes(const uint8_t *body, size_t size) {
        if (size < 2) return;
        uint16_t old = node_bitmask();
        Node now[MAX_NODES];
        bool still_in = false;
        for (size_t at = 2; at + 6 + NODE_INFO_SIZE <= size; at += 6 + NODE_INFO_SIZE) {
            Node n;
            n.here = true;
            memcpy(&n.mac[0], body + at, 6);
            memcpy(&n.info[0], body + at + 6, NODE_INFO_SIZE);
            uint16_t id = get16(&n.info[0x20]);
            if (id < 1 || id > MAX_NODES) continue;
            if (n.mac == me) still_in = true;
            now[id - 1] = n;
        }
        if (joining && still_in) got_nodes = true;
        if (status == CONNECTED_AS_CLIENT && !still_in) {  // o anfitriao tirou a gente
            LOG("uds: o anfitriao tirou a gente");
            leave_network(CONNECTION_LOST);
            return;
        }
        for (uint32_t i = 0; i < MAX_NODES; i++) nodes[i] = now[i];
        if (!network_info.empty()) network_info[0x1C] = uint8_t(node_list().size());
        uint16_t diff = uint16_t(old ^ node_bitmask());
        if (diff) {
            changed_nodes |= diff;
            if (status != NOT_CONNECTED) connection_event->signal();
        }
    }

    void handle_data(const uint8_t *body, size_t size) {
        if (status == NOT_CONNECTED || size < 6) return;
        uint16_t from = get16(body), to = get16(body + 2);
        uint8_t channel = body[4];
        if (from == node_id || (to != BROADCAST && to != node_id)) return;
        for (std::map<uint32_t, Binding>::iterator it = binds.begin(); it != binds.end(); ++it) {
            Binding &b = it->second;
            if (b.channel != channel || (b.from != BROADCAST && b.from != from)) continue;
            uint32_t n = uint32_t(size - 6);
            if (b.queued + n > b.capacity) continue;  // buffer de recepcao cheio: descartado, como no console
            Packet p;
            p.from = from;
            p.data.assign(body + 6, body + size);
            b.packets.push_back(p);
            b.queued += n;
            b.event->signal();
            if (received++ < 3) LOG("uds: pacote do no %u para %#x, canal %u, %u bytes", from, to, channel, n);
        }
    }

    void receive(const std::vector<uint8_t> &m) {
        if (m.size() < HEADER) return;
        Mac from, network;
        memcpy(&from[0], &m[1], 6);
        memcpy(&network[0], &m[7], 6);
        const uint8_t *body = &m[0] + HEADER;
        size_t size = m.size() - HEADER;
        bool ours = status != NOT_CONNECTED && network == host;  // sobre a rede em que estamos
        if (status == CONNECTED_AS_HOST)
            for (uint32_t i = 0; i < MAX_NODES; i++)
                if (nodes[i].here && nodes[i].mac == from) nodes[i].seen = now_ms();
        if (status == CONNECTED_AS_CLIENT && from == host) host_seen = now_ms();
        switch (m[0]) {
        case BEACON:
            if (size >= NETWORK_INFO_SIZE + 1) {
                Seen &s = beacons[from];
                s.info.assign(body, body + NETWORK_INFO_SIZE);
                s.nodes.clear();
                for (size_t i = 0;
                     i < body[NETWORK_INFO_SIZE] && NETWORK_INFO_SIZE + 1 + (i + 1) * NODE_INFO_SIZE <= size; i++) {
                    NodeInfo n;
                    memcpy(&n[0], body + NETWORK_INFO_SIZE + 1 + i * NODE_INFO_SIZE, NODE_INFO_SIZE);
                    s.nodes.push_back(n);
                }
                s.when = now_ms();
            }
            break;
        case JOIN:
            if (network == me) handle_join(from, body, size);
            break;
        case JOINED:
            if (network == me && joining && from == host && size >= 2)
                join_answer = get16(body) ? int(get16(body)) : -1;
            break;
        case NODES:
            if (from == host && (joining || status == CONNECTED_AS_CLIENT)) handle_nodes(body, size);
            break;
        case LEAVE:
            if (status == CONNECTED_AS_CLIENT && from == host) {
                LOG("uds: o anfitriao fechou a rede");
                leave_network(CONNECTION_LOST);
            } else if (status == CONNECTED_AS_HOST && network == me) {
                for (uint32_t i = 1; i < MAX_NODES; i++)
                    if (nodes[i].here && nodes[i].mac == from) remove_node(i);
            }
            break;
        case DATA:
            if (ours) handle_data(body, size);
            break;
        default:
            break;
        }
    }

    // a cada POLL_NS na thread dos timers (com a trava do kernel)
    void poll() {
        std::vector<uint8_t> m;
        while (net::air_recv(m)) receive(m);
        if (status == CONNECTED_AS_HOST) {
            if (ms_since(last_beacon) >= BEACON_MS) send_beacon();
            for (uint32_t i = 1; i < MAX_NODES; i++)
                if (nodes[i].here && ms_since(nodes[i].seen) > GONE_MS) remove_node(i);
        } else if (status == CONNECTED_AS_CLIENT) {
            if (ms_since(last_here) >= HERE_MS) send(HERE, host), last_here = now_ms();
            if (ms_since(host_seen) > GONE_MS) {
                LOG("uds: perdeu o anfitriao");
                leave_network(CONNECTION_LOST);
            }
        }
    }

    // deixa as outras threads do jogo rodarem enquanto esta espera `done` (ate `ms`)
    template <typename F>
    void wait_for(Request &req, int ms, F done) {
        kernel::Thread *self = kernel::current_thread();
        kernel::release_cpu();
        req.lock->unlock();
        uint64_t start = now_ms();
        while (ms_since(start) < ms && !done()) os::sleep_ms(5);
        req.lock->lock();
        kernel::reacquire_cpu(*req.lock, self);
    }

    static bool never() { return false; }

    void handle(Request &req) override {
        if (seen_commands.insert(req.id()).second) LOG("uds: primeira chamada de %#06x", req.id());
        switch (req.id()) {
        case 0x0001:    // Initialize (antigo)
        case 0x001B: {  // InitializeWithVersion(tamanho da memoria compartilhada, info do no, versao, memoria)
            log_call(req, "Initialize");
            scans = 0, last_entries = 0xFFFFFFFF;
            for (int i = 0; i < 6; i++) me[i] = uint8_t(mem::read8(mem::SHARED_PAGE + 0x60 + i));
            for (uint32_t i = 0; i < NODE_INFO_SIZE / 4; i++) set32(&my_info[i * 4], req.arg(1 + int(i)));
            if (!polling && net::air_start()) {
                polling = true;
                Uds *self = this;
                kernel::schedule_periodic(POLL_NS, [self]() { self->poll(); });
            }
            if (!polling) LOG("uds: sem rede para 2 jogadores (ninguem por perto)");
            net::air_set_active(true);
            // o estado inicial, sem sinalizar o evento: uma mudanca de estado depois do Initialize parece ao jogo a
            // conexao caindo ("conexao perdida" hospedando)
            status = NOT_CONNECTED, node_id = 0, reason = NO_REASON;
            connection_event->clear();
            Request::Response r = req.reply(1, 2);
            r.push_handle(kernel::add_handle(connection_event));
            break;
        }
        case 0x0003:  // Shutdown
            log_call(req, "Shutdown");
            if (status == CONNECTED_AS_HOST || status == CONNECTED_AS_CLIENT) send(LEAVE, host);
            clear_nodes(), network_info.clear(), host = zero_mac();
            status = NOT_CONNECTED, node_id = 0;
            binds.clear();
            net::air_set_active(false);
            req.reply(1, 0);
            break;
        case 0x000B: {  // GetConnectionStatus -> 0x30 bytes (3dbrew: ConnectionStatus)
            uint16_t mask = status == NOT_CONNECTED ? 0 : node_bitmask();  // nenhum no meio da entrada
            Request::Response r = req.reply(13, 0);
            r.push(status);
            r.push(reason);
            r.push(node_id | uint32_t(changed_nodes) << 16);  // id deste no, nos que mudaram
            for (uint32_t i = 0; i < MAX_NODES; i += 2)         // ids presentes, dois por palavra
                r.push((mask >> i & 1 ? i + 1 : 0) | (mask >> (i + 1) & 1 ? i + 2 : 0) << 16);
            uint32_t total = 0;
            for (uint32_t i = 0; i < MAX_NODES; i++) total += mask >> i & 1;
            r.push(total | uint32_t(max_nodes()) << 8 | uint32_t(mask) << 16);  // total, maximo, bits
            uint32_t now[5] = {status, reason, node_id, changed_nodes, mask};
            if (memcmp(now, last_status, sizeof(now)) != 0)
                LOG("uds: estado lido: %u, motivo %u, no %u, mudaram %#x, nos %#x (%u de %u)", status, reason,
                    node_id, changed_nodes, mask, total, max_nodes());
            memcpy(last_status, now, sizeof(now));
            changed_nodes = 0;  // informado
            break;
        }
        case 0x000F: {  // RecvBeaconBroadcastData(tamanho de saida, filtro, ...) -> as redes por perto
            if (scans++ < 3) log_call(req, "Scan");  // o jogo procura sem parar enquanto espera: so as primeiras
            // uma procura de verdade escuta um tempo; responder na hora parece uma procura que falhou
            wait_for(req, SCAN_MS, never);
            uint32_t addr = 0, size = 0;
            if (out_buffer(req, addr, size) && size >= 12) {
                uint32_t used = 12, entries = 0;
                for (std::map<Mac, Seen>::iterator it = beacons.begin(); it != beacons.end(); ++it) {
                    const Mac &mac = it->first;
                    const Seen &s = it->second;
                    if (ms_since(s.when) > SCAN_MS + 500 || mac == me) continue;
                    std::vector<uint8_t> body = beacon_body(s.info, s.nodes);
                    uint32_t entry = 0x1C + uint32_t(body.size());
                    if (used + entry > size) break;
                    uint8_t header[0x1C];  // 3dbrew: BeaconEntryHeader
                    memset(header, 0, sizeof(header));
                    set32(header, entry);
                    header[5] = s.info[6];  // canal
                    memcpy(header + 8, &mac[0], 6);
                    set32(header + 0x14, uint32_t(body.size()));
                    set32(header + 0x18, 0x1C);
                    memcpy(mem::ptr(addr + used), header, 0x1C);
                    memcpy(mem::ptr(addr + used + 0x1C), &body[0], body.size());
                    used += entry, entries++;
                }
                mem::write32(addr, size);  // tamanho maximo, total, entradas
                mem::write32(addr + 4, used);
                mem::write32(addr + 8, entries);
                if (entries != last_entries) LOG("uds: %u rede(s) por perto (procura %u)", entries, scans);
                last_entries = entries;
            }
            Request::Response r = req.reply(1, 2);
            r.push((size << 4) | 0xC);
            r.push(addr);
            break;
        }
        case 0x001F: {  // DecryptBeaconData(info de rede, tags da lista) -> 16 infos de no
            uint32_t addr[3] = {0, 0, 0}, size[3] = {0, 0, 0};
            for (int i = 0; i < 3; i++) in_static(req, i, addr[i], size[i]);
            std::vector<uint8_t> out(MAX_NODES * NODE_INFO_SIZE, 0);
            uint32_t total = addr[0] && size[0] > 0x1C ? mem::read8(addr[0] + 0x1C) : 0;
            for (uint32_t i = 0; i < std::min<uint32_t>(total, MAX_NODES); i++) {
                uint32_t t = i / 8, at = 4 + (i % 8) * 0x1E;
                if (!addr[1 + t] || at + 0x1E > size[1 + t]) break;
                const uint8_t *src = mem::ptr(addr[1 + t] + at);
                memcpy(&out[i * NODE_INFO_SIZE], src, 0x1C);
                memcpy(&out[i * NODE_INFO_SIZE + 0x20], src + 0x1C, 2);
            }
            Request::Response r = req.reply(1, 2);
            req.push_static_buffer(r, 0, &out[0], uint32_t(out.size()));
            break;
        }
        case 0x0010: {  // SetApplicationData(tamanho, buffer estatico): vai no beacon
            log_call(req, "SetApplicationData");
            uint32_t addr = 0, size = 0;
            in_static(req, 0, addr, size);
            size = std::min<uint32_t>(std::min<uint32_t>(req.arg(0), size), 0xC8);
            if (network_info.size() == NETWORK_INFO_SIZE && addr) {
                network_info[0x3F] = uint8_t(size);
                if (size) memcpy(&network_info[0x40], mem::ptr(addr), size);
            }
            req.reply(1, 0);
            break;
        }
        case 0x0011: {  // GetApplicationData(tamanho) -> tamanho, buffer estatico
            uint32_t size = network_info.size() == NETWORK_INFO_SIZE
                                ? std::min<uint32_t>(network_info[0x3F], req.arg(0))
                                : 0;
            Request::Response r = req.reply(2, 2);
            r.push(size);
            req.push_static_buffer(r, 0, size ? &network_info[0x40] : nullptr, size);
            break;
        }
        case 0x0012: {  // Bind(id da ligacao, tamanho do buffer, canal, no da rede) -> evento
            log_call(req, "Bind");
            Binding &b = binds[req.arg(0)];
            b = Binding();
            b.capacity = req.arg(1), b.channel = uint8_t(req.arg(2)), b.from = uint16_t(req.arg(3));
            b.event = std::make_shared<kernel::Event>(kernel::RESET_ONESHOT, "UDS bind");
            Request::Response r = req.reply(1, 2);
            r.push_handle(kernel::add_handle(b.event));
            break;
        }
        case 0x0013: {  // Unbind(id da ligacao)
            log_call(req, "Unbind");
            binds.erase(req.arg(0));
            Request::Response r = req.reply(5, 0);
            r.push(req.arg(0));
            r.push(0), r.push(0), r.push(0);
            break;
        }
        case 0x0014: {  // PullPacket(id da ligacao, max em palavras, max) -> tamanho, no de origem
            std::map<uint32_t, Binding>::iterator it = binds.find(req.arg(0));
            uint32_t room = mem::read32(req.ctx->tls + 0x180) >> 14;  // o buffer de recepcao que ele preparou
            Request::Response r = req.reply(3, 2);
            if (it == binds.end() || it->second.packets.empty()) {
                r.push(0), r.push(0);
                req.push_static_buffer(r, 0, nullptr, 0);
                break;
            }
            Packet p = it->second.packets.front();
            it->second.packets.pop_front();
            it->second.queued -= uint32_t(p.data.size());
            uint32_t n = std::min<uint32_t>(uint32_t(p.data.size()), room);
            r.push(n);
            r.push(p.from);
            req.push_static_buffer(r, 0, n ? &p.data[0] : nullptr, n);
            break;
        }
        case 0x0017: {  // SendTo(?, no de destino, canal, tamanho em palavras, tamanho, flags, dados)
            uint32_t addr = 0, size = 0;
            in_static(req, 0, addr, size);
            size = std::min(size, req.arg(4));
            uint16_t to = uint16_t(req.arg(1));
            uint8_t channel = uint8_t(req.arg(2));
            if (sent++ < 3) LOG("uds: SendTo no %#x, canal %u, %u bytes, flags %#x", to, channel, size, req.arg(5) & 0xFF);
            if (status != NOT_CONNECTED && addr && size <= 1500) {
                std::vector<uint8_t> body;
                put16(body, node_id);
                put16(body, to);
                body.push_back(channel);
                body.push_back(uint8_t(req.arg(5)));
                put(body, mem::ptr(addr), size);
                send(DATA, host, body);
            }
            req.reply(1, 0);
            break;
        }
        case 0x001A: {  // GetChannel
            Request::Response r = req.reply(2, 0);
            r.push(status == NOT_CONNECTED || network_info.size() < 7 ? 0 : network_info[6]);
            break;
        }
        case 0x001D: {  // BeginHostingNetwork(tamanho da senha, info de rede, senha): somos o anfitriao, no 1
            log_call(req, "BeginHostingNetwork");
            uint32_t addr = 0, size = 0;
            network_info.assign(NETWORK_INFO_SIZE, 0);
            if (in_static(req, 0, addr, size) && size >= NETWORK_INFO_SIZE)
                memcpy(&network_info[0], mem::ptr(addr), NETWORK_INFO_SIZE);
            passphrase.clear();
            if (in_static(req, 1, addr, size) && addr)
                passphrase.assign(mem::ptr(addr), mem::ptr(addr) + std::min(size, req.arg(0)));
            memcpy(&network_info[0], &me[0], 6);
            if (!network_info[6]) network_info[6] = 1;  // canal: o jogo deixa para o sistema
            network_info[8] = 1;                        // inicializada
            network_info[0x1C] = 1;                     // nos: so o anfitriao
            clear_nodes();
            nodes[0].here = true, nodes[0].mac = me, nodes[0].info = my_info;
            nodes[0].info[0x20] = 1, nodes[0].info[0x21] = 0;
            host = me;
            LOG("uds: hospedando como %s: canal %u, ate %u jogadores, atributos %#x", mac_text(me).c_str(),
                network_info[6], max_nodes(), attributes());
            changed_nodes = 1;  // o anfitriao e o no 1, e acabou de chegar
            // "estabelecida", como no console: o jogo prepara a rede com isso
            status = CONNECTED_AS_HOST, node_id = 1, reason = CONNECTION_ESTABLISHED;
            session++;
            signal_after_reply();
            send_beacon();
            req.reply(1, 0);
            break;
        }
        case 0x0005: {  // EjectClient(id do no)
            log_call(req, "EjectClient");
            uint16_t id = uint16_t(req.arg(0));
            if (status == CONNECTED_AS_HOST)
                for (uint32_t i = 1; i < MAX_NODES; i++)
                    if (nodes[i].here && (id == BROADCAST || id == i + 1)) remove_node(i);
            req.reply(1, 0);
            break;
        }
        case 0x0007:  // UpdateNetworkAttribute(bits, ligar): liga ou desliga bits de atributo (vao no beacon)
            log_call(req, "UpdateNetworkAttribute");
            if (network_info.size() == NETWORK_INFO_SIZE) {
                uint16_t attr = uint16_t(network_info[0x16] << 8 | network_info[0x17]), bits = uint16_t(req.arg(0));
                attr = (req.arg(1) & 0xFF) ? uint16_t(attr | bits) : uint16_t(attr & ~bits);
                network_info[0x16] = uint8_t(attr >> 8), network_info[0x17] = uint8_t(attr);
            }
            req.reply(1, 0);
            break;
        case 0x0008:  // DestroyNetwork
        case 0x000A:  // DisconnectNetwork
            log_call(req, req.id() == 0x0008 ? "DestroyNetwork" : "DisconnectNetwork");
            if (status != NOT_CONNECTED) send(LEAVE, host);
            leave_network(NO_REASON);
            req.reply(1, 0);
            break;
        case 0x000D: {  // GetNodeInformation(id do no) -> 0x28 bytes
            uint16_t id = uint16_t(req.arg(0));
            NodeInfo info = zero_info();
            if (id >= 1 && id <= MAX_NODES && nodes[id - 1].here) info = nodes[id - 1].info;
            else LOG("uds: GetNodeInformation(%u): no inexistente", id);
            Request::Response r = req.reply(11, 0);
            for (uint32_t i = 0; i < NODE_INFO_SIZE; i += 4) r.push(get32(&info[i]));
            break;
        }
        case 0x001E: {  // ConnectToNetwork(tipo, tamanho da senha, info de rede, senha)
            log_call(req, "ConnectToNetwork");
            uint32_t addr = 0, size = 0;
            std::vector<uint8_t> info(NETWORK_INFO_SIZE, 0);
            if (in_static(req, 0, addr, size) && size >= NETWORK_INFO_SIZE)
                memcpy(&info[0], mem::ptr(addr), NETWORK_INFO_SIZE);
            std::vector<uint8_t> pass;
            if (in_static(req, 1, addr, size) && addr)
                pass.assign(mem::ptr(addr), mem::ptr(addr) + std::min(size, req.arg(1)));
            memcpy(&host[0], &info[0], 6);
            LOG("uds: entrando em %s", mac_text(host).c_str());
            std::vector<uint8_t> ask(my_info.begin(), my_info.end());
            ask.push_back(uint8_t(pass.size()));
            if (!pass.empty()) put(ask, &pass[0], pass.size());
            joining = true, join_answer = 0, got_nodes = false;
            clear_nodes();
            Uds *self = this;
            for (int tries = 0; tries < CONNECT_MS / 500 && join_answer == 0; tries++) {
                send(JOIN, host, ask);
                wait_for(req, 500, [self]() { return self->join_answer != 0; });
            }
            // o anfitriao manda a lista logo depois de deixar entrar: espera ela tambem, para o jogo nunca se ver
            // conectado a uma rede sem nos (ele pergunta na hora)
            if (join_answer > 0) wait_for(req, 1000, [self]() { return self->got_nodes; });
            if (join_answer > 0 && !got_nodes) LOG("uds: entrou, mas a lista do anfitriao nao veio");
            joining = false;
            int answer = join_answer;
            if (answer <= 0) {
                LOG("uds: %s", answer < 0 ? "o anfitriao recusou (cheia, ou outra senha)" : "nenhuma resposta do anfitriao");
                host = zero_mac();
                clear_nodes();
                req.reply(1, 0, ERR_NOT_FOUND);
                break;
            }
            network_info = info;
            network_info[0x1C] = uint8_t(std::max<size_t>(node_list().size(), 2));
            host_seen = last_here = now_ms();
            changed_nodes |= node_bitmask();
            LOG("uds: entrou como no %d", answer);
            // no console a entrada termina em segundo plano: o "conectado" vem depois da chamada
            status = CONNECTED_AS_CLIENT, node_id = uint16_t(answer), reason = CONNECTION_ESTABLISHED;
            session++;
            signal_after_reply();
            req.reply(1, 0);
            break;
        }
        default:  // registra e deixa o jogo seguir
            log_call(req, "comando desconhecido");
            req.reply(1, 0);
        }
    }
};

}  // namespace

void register_uds() { register_service("nwm::UDS", std::make_shared<Uds>()); }

}  // namespace hle
