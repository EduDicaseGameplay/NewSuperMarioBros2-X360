#pragma once
// O "ar" da comunicacao sem fio local (nwm::UDS, hle/uds.cpp): por onde os quadros passam entre dois consoles.
// Interface portada de runtime/src/net/air.h do Clockwork (MIT, (c) 2026 watchmakerers); o transporte e proprio.
// Teste 23 (NSMB2-28): UDP ponto a ponto entre dois aparelhos (o NSMB2 tem no maximo dois jogadores), na mesma rede
// ou pela internet. Configuracao em nsmb2_online.txt na pasta do jogo (veja air.cpp). Cada console roda o seu jogo,
// como dois 3DS: o port so leva os quadros do UDS, e o proprio jogo sincroniza os dois.
#include "../core/base.h"
#include <vector>

namespace net {

// abre a rede (uma vez; as chamadas seguintes so dizem se esta aberta); false se o online esta desligado ou a rede
// nao abriu. Chamada com a trava do kernel, na primeira vez que o jogo inicia o UDS (ao escolher "Dois Jogadores")
bool air_start();
// manda um quadro ao parceiro (sem parceiro ainda, o quadro se perde, como no ar)
void air_send(const void *data, size_t size);
// o proximo quadro do parceiro, sem esperar; false quando nao chegou nenhum. Tambem cuida da procura do parceiro
bool air_recv(std::vector<uint8_t> &frame);
// o jogo esta no modo de 2 jogadores (entre o Initialize e o Shutdown do UDS): so entao o aparelho procura o parceiro
void air_set_active(bool active);

}  // namespace net
